#include "flow.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

#include "log.h"

namespace flow {
namespace {

constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);
constexpr std::size_t kFaulted = static_cast<std::size_t>(-2);

// The scene names, exactly as the flow file spells them.
constexpr std::string_view kStinger = "boot_flow/legal_splash/stinger";
constexpr std::string_view kLegal = "boot_flow/legal_splash/legal_splash";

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
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                                : EXCEPTION_CONTINUE_SEARCH) {
        return kFaulted;
    }
}

bool dump(const char* data, std::size_t size, char* text, std::size_t text_len) {
    __try {
        for (std::size_t i = 0; i < text_len; ++i) {
            const char c = i < size ? data[i] : ' ';
            text[i] = (c >= 32 && c < 127) ? c : '.';
        }
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                                : EXCEPTION_CONTINUE_SEARCH) {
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

        if (readable && !ours && mbi.RegionSize >= 16) {
            areas.push_back({base, mbi.RegionSize, mbi.Protect});
        }
        address = base + mbi.RegionSize;
    }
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
    std::vector<std::uintptr_t> names;
    for (const auto needle : {kStinger, kLegal}) {
        for (const auto& a : areas) {
            const auto* data = reinterpret_cast<const char*>(a.base);
            std::size_t from = 0;
            while (true) {
                const std::size_t at = find(data, a.size, needle.data(), needle.size(), from);
                if (at == kFaulted || at == kNotFound) {
                    break;
                }
                names.push_back(a.base + at);
                logger::info("flow: \"{}\" at 0x{:012X}", needle, a.base + at);
                from = at + 1;
                if (names.size() >= 8) {
                    break;
                }
            }
            if (names.size() >= 8) {
                break;
            }
        }
    }

    if (names.empty()) {
        logger::info("flow: no scene names found -- the flow is not in memory as text");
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
            if (++found >= 12) {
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
