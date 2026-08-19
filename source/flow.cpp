#include "flow.h"

#include <windows.h>

#include <cstdint>
#include <algorithm>
#include <cstring>
#include <string_view>
#include <vector>

#include "log.h"

namespace flow {
namespace {

constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);
constexpr std::size_t kFaulted = static_cast<std::size_t>(-2);

// The scene names, exactly as the flow file spells them.
constexpr std::uint32_t joaat(std::string_view text) {
    std::uint32_t hash = 0;
    for (const char c : text) {
        hash += static_cast<std::uint32_t>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        hash += hash << 10;
        hash ^= hash >> 6;
    }
    hash += hash << 3;
    hash ^= hash >> 11;
    hash += hash << 15;
    return hash;
}

struct Hashed {
    std::string_view name;
    std::uint32_t hash;
};

// The link keys from the flow file. If the node is a structure with hashed
// keys, these are what sit next to the scene name pointer.
constexpr Hashed kKeys[] = {
    {"to_legal", joaat("to_legal")},   {"next", joaat("next")},
    {"legal_screen", joaat("legal_screen")}, {"stinger", joaat("stinger")},
    {"failed", joaat("failed")},
};

constexpr std::string_view kStinger = "legal_splash/stinger";
constexpr std::string_view kLegal = "legal_splash/legal_splash";

// memchr, not a byte loop.
//
// The byte loop was the reason the last two runs never finished: ten needles
// over a 708 MB heap is billions of comparisons, and the scan was still going
// when the game was closed. That looked like a fault and was arithmetic.
//
// The read is still wrapped: between VirtualQuery saying "committed" and this
// running, the game is free to unmap anything.
std::size_t find(const char* data, std::size_t size, const char* needle, std::size_t len,
                 std::size_t from) {
    __try {
        while (from + len <= size) {
            const void* hit = std::memchr(data + from, needle[0], size - from - len + 1);
            if (hit == nullptr) {
                return kNotFound;
            }
            const auto at = static_cast<std::size_t>(static_cast<const char*>(hit) - data);
            if (std::memcmp(data + at, needle, len) == 0) {
                return at;
            }
            from = at + 1;
        }
        return kNotFound;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Every exception, not only access violations. The filter used to let
        // anything else through -- an in-page error on a region the game is
        // paging would have gone unhandled and taken the thread with it, which
        // is one of the two ways the last run could have ended where it did.
        return kFaulted;
    }
}

// Hex, because the surroundings of a node are pointers and hashes, and the
// printable rendering of those is a row of dots. The first pointer hit proved
// the node exists; reading it needs the bytes.
bool hex_line(const char* data, std::size_t size, char* out, std::size_t out_len) {
    static const char kDigits[] = "0123456789ABCDEF";
    __try {
        std::size_t o = 0;
        for (std::size_t i = 0; i < 16 && o + 3 < out_len; ++i) {
            const unsigned char c = i < size ? static_cast<unsigned char>(data[i]) : 0;
            out[o++] = kDigits[c >> 4];
            out[o++] = kDigits[c & 0x0F];
            out[o++] = ' ';
        }
        out[o] = '\0';
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool dump(const char* data, std::size_t size, char* text, std::size_t text_len) {
    __try {
        for (std::size_t i = 0; i < text_len; ++i) {
            const char c = i < size ? data[i] : ' ';
            text[i] = (c >= 32 && c < 127) ? c : '.';
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Area {
    std::uintptr_t base;
    std::size_t size;
    DWORD protect;
};

// Everything committed and readable that is not ours.
//
// Skipping our own memory is not tidiness. The last run reported all five
// hashes at one address, which was our own search buffer on our own stack: the
// scan found itself. Our module goes too, for the same reason -- the needles
// live in its rdata.
std::vector<Area> readable_areas() {
    std::vector<Area> areas;

    MEMORY_BASIC_INFORMATION self{};
    VirtualQuery(reinterpret_cast<LPCVOID>(&readable_areas), &self, sizeof(self));
    const auto self_base = reinterpret_cast<std::uintptr_t>(self.AllocationBase);

    ULONG_PTR stack_low = 0, stack_high = 0;
    GetCurrentThreadStackLimits(&stack_low, &stack_high);

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);

    while (address < limit) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        const auto base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        if (mbi.RegionSize == 0) {
            break;
        }

        const bool readable = mbi.State == MEM_COMMIT &&
                              (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0 &&
                              (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                              PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                              PAGE_EXECUTE_WRITECOPY)) != 0;
        const bool ours = reinterpret_cast<std::uintptr_t>(mbi.AllocationBase) == self_base ||
                          (base + mbi.RegionSize > stack_low && base < stack_high);

        // Writable private data only.
        //
        // The flow is parsed into the heap, so image sections, mapped files and
        // read-only pages cannot hold it. This drops most of the 3.3 GB that the
        // last run spent its whole budget on without reaching anything.
        const bool heap = mbi.Type == MEM_PRIVATE &&
                          (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) != 0;

        if (readable && heap && !ours && mbi.RegionSize >= 4096) {
            areas.push_back({base, mbi.RegionSize, mbi.Protect});
        }
        address = base + mbi.RegionSize;
    }
    // Biggest first.
    //
    // In address order the 708 MB region that held the names in the first run
    // comes late, and the budget was gone long before. The parsed flow lives in
    // a large allocation, so size is the better order to look in.
    std::sort(areas.begin(), areas.end(),
              [](const Area& a, const Area& b) { return a.size > b.size; });
    return areas;
}

}  // namespace

void search() {
    const std::vector<Area> areas = readable_areas();
    std::size_t total = 0;
    for (const auto& a : areas) {
        total += a.size;
    }
    logger::info("flow: {} readable region(s) that are not ours, {:.1f} MB", areas.size(),
                 static_cast<double>(total) / (1024.0 * 1024.0));

    // Step one: where do the scene names live?
    // Progress, and a limit.
    //
    // Three runs have now ended with the log stopping mid-scan and no way to
    // tell whether that was a fault, a slow loop or the game being closed. A
    // diagnostic that cannot say where it got to is not a diagnostic, so this
    // one reports as it goes and gives up on the clock rather than never.
    constexpr ULONGLONG kBudgetMs = 12000;
    const ULONGLONG started = GetTickCount64();
    std::size_t done = 0;
    std::size_t scanned = 0;
    std::size_t faulted = 0;
    bool out_of_time = false;

    std::vector<std::uintptr_t> names;
    for (const auto needle : {kStinger, kLegal}) {
        if (names.size() >= 2) {
            break;
        }
        for (const auto& a : areas) {
            if (GetTickCount64() - started > kBudgetMs) {
                out_of_time = true;
                break;
            }
            if (++done % 400 == 0) {
                logger::info("flow:   {} of {} regions, {:.0f} MB, {} ms", done, areas.size(),
                             static_cast<double>(scanned) / (1024.0 * 1024.0),
                             GetTickCount64() - started);
            }
            // A cap per region, so one allocation cannot spend the whole budget.
            //
            // The last run put 26 of its 40 seconds into the first 400 regions
            // and crossed the remaining 1300 in 30 ms. Depth in one place is
            // worth less than breadth here: the flow is somewhere in the heap,
            // and we do not know which allocation.
            constexpr std::size_t kPerRegion = 48u * 1024 * 1024;
            const std::size_t look = a.size < kPerRegion ? a.size : kPerRegion;
            scanned += look;
            const auto* data = reinterpret_cast<const char*>(a.base);
            std::size_t from = 0;
            while (true) {
                const std::size_t at = find(data, look, needle.data(), needle.size(), from);
                if (at == kFaulted) {
                    ++faulted;
                    break;
                }
                if (at == kNotFound) {
                    break;
                }
                names.push_back(a.base + at);
                logger::info("flow: \"{}\" at 0x{:012X}", needle, a.base + at);
                from = at + 1;
                if (names.size() >= 2) {
                    break;
                }
            }
            if (names.size() >= 2) {
                break;
            }
        }
    }

    logger::info("flow: name pass done -- {} of {} regions, {:.0f} MB, {} ms, {} region(s) faulted{}",
                 done, areas.size(), static_cast<double>(scanned) / (1024.0 * 1024.0),
                 GetTickCount64() - started, faulted, out_of_time ? ", OUT OF TIME" : "");

    if (names.empty()) {
        logger::info("flow: no scene names found -- the flow is not in memory as text here");
        return;
    }

    // Step two, and the point of the exercise: who points at them?
    //
    // A name on its own is a label. The structure that references it is the
    // flow node, and next to that node is the link we would have to redirect.
    int found = 0;
    for (const std::uintptr_t name : names) {
        char needle[sizeof(name)];
        std::memcpy(needle, &name, sizeof(name));
        for (const auto& a : areas) {
            const auto* data = reinterpret_cast<const char*>(a.base);
            const std::size_t at = find(data, a.size, needle, sizeof(needle), 0);
            if (at == kFaulted || at == kNotFound) {
                continue;
            }
            char text[128]{};
            const std::size_t from = at > 48 ? at - 48 : 0;
            const bool ok = dump(data + from, a.size - from, text, sizeof(text) - 1);
            logger::info("flow: pointer to 0x{:012X} found at 0x{:012X} (region 0x{:012X}+{} KB,"
                         " protect 0x{:X})",
                         name, a.base + at, a.base, a.size / 1024, a.protect);
            logger::info("      {}", ok ? text : "<gone before it could be read>");

            // The node, sixteen bytes to a line, from a little before the
            // pointer to a little after.
            const std::uintptr_t node = a.base + at;
            const auto* from_p = reinterpret_cast<const char*>(node - 64);
            for (int line = 0; line < 12; ++line) {
                char hex[64]{};
                if (!hex_line(from_p + line * 16, 16, hex, sizeof(hex))) {
                    logger::info("      0x{:012X}  <unreadable>",
                                 reinterpret_cast<std::uintptr_t>(from_p + line * 16));
                    break;
                }
                logger::info("      0x{:012X}  {}{}",
                             reinterpret_cast<std::uintptr_t>(from_p + line * 16), hex,
                             line == 4 ? "   <- the pointer" : "");
            }

            // And where the link keys sit in this region, if they do.
            for (const auto& key : kKeys) {
                char needle[4] = {static_cast<char>(key.hash & 0xFF),
                                  static_cast<char>((key.hash >> 8) & 0xFF),
                                  static_cast<char>((key.hash >> 16) & 0xFF),
                                  static_cast<char>((key.hash >> 24) & 0xFF)};
                const std::size_t kat = find(data, a.size, needle, 4, 0);
                if (kat != kNotFound && kat != kFaulted) {
                    logger::info("      hash \"{}\" ({:#010X}) at 0x{:012X}, {:+} from the pointer",
                                 key.name, key.hash, a.base + kat,
                                 static_cast<std::ptrdiff_t>(kat) - static_cast<std::ptrdiff_t>(at));
                }
            }

            if (++found >= 4) {
                break;
            }
        }
        if (found >= 12) {
            break;
        }
    }

    logger::info("flow: {} name(s), {} referencing pointer(s) reported", names.size(), found);
}

}  // namespace flow
