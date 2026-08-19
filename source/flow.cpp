#include "flow.h"

#include <windows.h>

#include <cstring>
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
    logger::info("flow: searching memory for the boot flow's names");

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);

    std::size_t regions = 0;
    std::size_t bytes = 0;
    int reported = 0;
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
                if (size < needle.size()) {
                    continue;
                }
                const char* hit = static_cast<const char*>(
                    std::memchr(data, needle.front(), size - needle.size()));
                while (hit != nullptr) {
                    if (std::memcmp(hit, needle.data(), needle.size()) == 0) {
                        if (reported < kMaxReports) {
                            const auto offset = static_cast<std::size_t>(hit - data);
                            const std::size_t from = offset > 24 ? offset - 24 : 0;
                            const std::size_t len =
                                (offset + 72 < size) ? (offset - from + 72) : (size - from);
                            logger::info("flow: \"{}\" at 0x{:012X} (region 0x{:012X}+{} KB,"
                                         " protect 0x{:X})",
                                         needle, reinterpret_cast<std::uintptr_t>(hit), base,
                                         size / 1024, mbi.Protect);
                            logger::info("      {}", printable(data + from, len));
                            ++reported;
                        }
                        break;  // one hit per needle per region is enough
                    }
                    const std::size_t used = static_cast<std::size_t>(hit - data) + 1;
                    if (used >= size - needle.size()) {
                        break;
                    }
                    hit = static_cast<const char*>(
                        std::memchr(hit + 1, needle.front(), size - needle.size() - used));
                }
            }
        }

        if (size == 0) {
            break;
        }
        address = base + size;
    }

    logger::info("flow: {} readable region(s), {:.1f} MB scanned, {} hit(s) reported", regions,
                 static_cast<double>(bytes) / (1024.0 * 1024.0), reported);
}

}  // namespace flow
