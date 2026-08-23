#include "tocprobe.h"

#include <windows.h>

#include <cstring>
#include <string>

#include "log.h"

namespace tocprobe {
namespace {

// Short, distinctive, and certain to be in the table if the table is there.
constexpr const char* kNeedle = "countdown_timer";

// A name table is a small heap allocation. The game's streaming heaps are
// hundreds of megabytes and reading them costs minutes for nothing.
constexpr SIZE_T kMaxRegion = 64u * 1024u * 1024u;

bool readable(const MEMORY_BASIC_INFORMATION& info) {
    if (info.State != MEM_COMMIT || info.Type != MEM_PRIVATE) {
        return false;
    }
    if ((info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
    return (info.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY)) != 0;
}

// Prints what surrounds a hit, printable runs only.
//
// A name table looks unmistakable: neighbouring widget names, one after another,
// separated by terminators. Anything else means this is a different string that
// happens to contain the name.
// Copies a window of memory out. No C++ objects live here on purpose: MSVC will
// not compile __try in a function that needs unwinding, and the guard is the
// point -- this address came from a scan, not from a structure we understand.
bool copy_window(std::uintptr_t start, char* out, std::size_t bytes) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(start), bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void neighbourhood(std::uintptr_t hit) {
    constexpr std::size_t kBefore = 160;
    constexpr std::size_t kAfter = 320;
    char window[kBefore + kAfter]{};
    if (!copy_window(hit - kBefore, window, sizeof(window))) {
        logger::info("tocprobe:     (unreadable around the hit)");
        return;
    }
    std::string run;
    int printed = 0;
    for (char c : window) {
        if (c >= 0x20 && c < 0x7f) {
            run.push_back(c);
            continue;
        }
        if (run.size() >= 4 && printed < 12) {
            logger::info("tocprobe:     \"{}\"", run);
            ++printed;
        }
        run.clear();
    }
}

bool scan_region(std::uintptr_t base, SIZE_T size, const char* needle, std::size_t len,
                 std::uintptr_t& hit) {
    __try {
        const char* first = reinterpret_cast<const char*>(base);
        const char* last = first + (size - len);
        for (const char* p = first; p <= last; ++p) {
            if (*p == needle[0] && std::memcmp(p, needle, len) == 0) {
                hit = reinterpret_cast<std::uintptr_t>(p);
                return true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

DWORD WINAPI thread(LPVOID parameter) {
    const auto delay_ms = static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(parameter));
    Sleep(delay_ms);

    logger::info("=== tocprobe: looking for \"{}\" ===", kNeedle);
    const std::size_t len = std::strlen(kNeedle);

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);

    const DWORD started = GetTickCount();
    std::size_t looked_at = 0;
    unsigned long long bytes = 0;
    std::size_t hits = 0;

    while (address < limit) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == 0) {
            break;
        }
        const auto region = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const SIZE_T size = info.RegionSize;
        if (size == 0) {
            break;
        }

        if (readable(info) && size >= len && size <= kMaxRegion) {
            ++looked_at;
            bytes += size;
            std::uintptr_t hit = 0;
            if (scan_region(region, size, kNeedle, len, hit)) {
                ++hits;
                logger::info("tocprobe: hit at 0x{:016X}  (region 0x{:016X}, {} KB, protect 0x{:X})",
                             hit, region, size / 1024, info.Protect);
                neighbourhood(hit);
            }
        }
        address = region + size;
    }

    logger::info("tocprobe: {} hit(s); {} regions, {:.1f} MB, {:.1f} s", hits, looked_at,
                 static_cast<double>(bytes) / (1024.0 * 1024.0),
                 static_cast<double>(GetTickCount() - started) / 1000.0);
    if (hits == 0) {
        logger::info("tocprobe: nothing. Either the archive is not mounted yet, or its names are"
                     " not kept as text once the table is built.");
    }
    return 0;
}

}  // namespace

void run(unsigned int delay_ms) {
    if (HANDLE handle = CreateThread(nullptr, 0, thread,
                                     reinterpret_cast<LPVOID>(
                                         static_cast<std::uintptr_t>(delay_ms)),
                                     0, nullptr)) {
        CloseHandle(handle);
    }
}

}  // namespace tocprobe
