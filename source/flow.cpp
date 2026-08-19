#include "flow.h"

#include <windows.h>

#include <cstring>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "log.h"

namespace flow {
namespace {

// Names taken from the mod's boot_launcher_flow.ymt. The scene names are the
// most specific: "legal_splash" appears twice there and nowhere else obvious.
constexpr std::string_view kNeedles[] = {
    "legal_splash", "to_legal", "boot_launcher_flow", "boot_flow", "stinger",
};

constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);
constexpr std::size_t kFaulted = static_cast<std::size_t>(-2);

// The raw read, behind a fault handler.
//
// The first version checked VirtualQuery and read on that basis, and it faulted
// and took the worker thread with it -- the log stops mid-scan with no summary
// line and the plugin went quiet for the rest of the session. Between the query
// and the read the game is free to unmap or reprotect anything, and in a heap
// of 708 MB it does.
//
// So the check stays, and the read is wrapped as well. No C++ objects live in
// this function: __try cannot coexist with anything that needs unwinding.
std::size_t find_in_region(const char* data, std::size_t size, const char* needle,
                           std::size_t needle_len, std::size_t from) {
    __try {
        if (size <= needle_len || from >= size - needle_len) {
            return kNotFound;
        }
        for (std::size_t i = from; i <= size - needle_len; ++i) {
            if (data[i] == needle[0] && std::memcmp(data + i, needle, needle_len) == 0) {
                return i;
            }
        }
        return kNotFound;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                                : EXCEPTION_CONTINUE_SEARCH) {
        return kFaulted;
    }
}

// Same treatment for the snippet: it reads around a hit that may already be gone.
bool copy_snippet(const char* data, std::size_t size, char* out, std::size_t out_len) {
    __try {
        for (std::size_t i = 0; i < out_len; ++i) {
            const char c = i < size ? data[i] : ' ';
            out[i] = (c >= 32 && c < 127) ? c : '.';
        }
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                                : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}


// RAGE hashes its identifiers with joaat, so a name that appears nowhere as text
// may still be there as four bytes. "to_legal" produced no string hit in the
// first run while the scene names did, which is exactly the pattern for keys
// being hashed and scene paths being kept as text.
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

constexpr Hashed kHashes[] = {
    {"to_legal", joaat("to_legal")},
    {"legal_screen", joaat("legal_screen")},
    {"stinger", joaat("stinger")},
    {"boot_flow", joaat("boot_flow")},
    {"next", joaat("next")},
};

std::string printable(const char* p, std::size_t n) {
    std::string out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const char c = p[i];
        out += (c >= 32 && c < 127) ? c : '.';
    }
    return out;
}

}  // namespace

void search() {
    logger::info("flow: searching memory for the boot flow's names and hashes");
    for (const auto& h : kHashes) {
        logger::info("      joaat(\"{}\") = {:#010X}", h.name, h.hash);
    }

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);

    std::size_t regions = 0;
    std::size_t bytes = 0;
    int reported = 0;
    std::size_t faulted = 0;
    int hashes_reported = 0;
    constexpr int kMaxReports = 40;

    while (address < limit) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        const auto base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const std::size_t size = mbi.RegionSize;

        // Committed, readable, and not a guard page. Anything else is either not
        // there or would raise on touch, and a diagnostic that faults is worse
        // than no diagnostic.
        const bool readable = mbi.State == MEM_COMMIT &&
                              (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0 &&
                              (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                              PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                              PAGE_EXECUTE_WRITECOPY)) != 0;

        if (readable && size >= 16) {
            ++regions;
            bytes += size;
            const char* data = reinterpret_cast<const char*>(base);
            for (const auto needle : kNeedles) {
                const std::size_t at = find_in_region(data, size, needle.data(), needle.size(), 0);
                if (at == kFaulted) {
                    ++faulted;
                    break;  // this region is not ours to read; leave it alone
                }
                if (at == kNotFound || reported >= kMaxReports) {
                    continue;
                }

                char snippet[96]{};
                const std::size_t from = at > 24 ? at - 24 : 0;
                const bool ok =
                    copy_snippet(data + from, size - from, snippet, sizeof(snippet) - 1);
                logger::info("flow: \"{}\" at 0x{:012X} (region 0x{:012X}+{} KB, protect 0x{:X})",
                             needle, base + at, base, size / 1024, mbi.Protect);
                logger::info("      {}", ok ? snippet : "<gone before it could be read>");
                ++reported;
            }

            // And the same regions for the hashes.
            for (const auto& h : kHashes) {
                char bytes4[4] = {static_cast<char>(h.hash & 0xFF),
                                  static_cast<char>((h.hash >> 8) & 0xFF),
                                  static_cast<char>((h.hash >> 16) & 0xFF),
                                  static_cast<char>((h.hash >> 24) & 0xFF)};
                const std::size_t at = find_in_region(data, size, bytes4, 4, 0);
                if (at == kFaulted) {
                    ++faulted;
                    break;
                }
                if (at == kNotFound || hashes_reported >= kMaxReports) {
                    continue;
                }
                logger::info("flow: hash of \"{}\" ({:#010X}) at 0x{:012X} (region 0x{:012X}+{} KB)",
                             h.name, h.hash, base + at, base, size / 1024);
                ++hashes_reported;
            }
        }

        if (size == 0) {
            break;
        }
        address = base + size;
    }

    logger::info("flow: {} readable region(s), {:.1f} MB scanned, {} hit(s), {} region(s)"
                 " vanished mid-read",
                 regions, static_cast<double>(bytes) / (1024.0 * 1024.0), reported, faulted);
}

}  // namespace flow
