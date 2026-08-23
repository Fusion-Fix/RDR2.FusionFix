#include "datafiles.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mem.h"
#include "watchpoint.h"

namespace datafiles {
namespace {

// What to look for, most specific first.
//
// The runtime substitutes %PLATFORM% with x64, so the resolved form is the one
// most likely to exist as a string. The unresolved form is searched too, because
// the entry may be kept as authored and expanded only on use, and the change set
// name because it is what setup2.xml names.
constexpr const char* kNeedles[] = {
    "dlc_content_extra:/x64/anim/ingame/clip_amb_wander.rpf",
    "dlc_content_extra:/%PLATFORM%/anim/ingame/clip_amb_wander.rpf",
    "anim/ingame/clip_amb_wander.rpf",
    "DLC_CONTENT_EXTRA_ANIM",
};

// Four hardware breakpoints exist, and one is enough to answer the question.
// Arming more than a couple only splits the evidence.
constexpr std::size_t kMaxWatched = 2;

std::uintptr_t g_module_base = 0;

struct Hit {
    std::uintptr_t address = 0;
    const char* needle = nullptr;
};

bool readable(const MEMORY_BASIC_INFORMATION& info) {
    if (info.State != MEM_COMMIT) {
        return false;
    }
    if ((info.Protect & PAGE_GUARD) != 0 || (info.Protect & PAGE_NOACCESS) != 0) {
        return false;
    }
    constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                PAGE_EXECUTE_WRITECOPY;
    return (info.Protect & kReadable) != 0;
}

// Every occurrence of `needle` in one committed region.
//
// Reads through a __try because a region can be freed under us between the query
// and the scan; the game is loading while this runs.
void scan_region(std::uintptr_t base, std::size_t size, const char* needle,
                 std::vector<Hit>& out) {
    const std::size_t len = std::strlen(needle);
    if (size < len) {
        return;
    }
    __try {
        const char* first = reinterpret_cast<const char*>(base);
        const char* last = first + (size - len);
        for (const char* p = first; p <= last; ++p) {
            if (*p == needle[0] && std::memcmp(p, needle, len) == 0) {
                out.push_back({reinterpret_cast<std::uintptr_t>(p), needle});
                p += len - 1;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

std::vector<Hit> scan_process() {
    std::vector<Hit> hits;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);

    auto address = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);
    std::size_t regions = 0;
    std::size_t bytes = 0;

    while (address < limit) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == 0) {
            break;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const std::size_t region_size = info.RegionSize;

        if (readable(info)) {
            ++regions;
            bytes += region_size;
            for (const char* needle : kNeedles) {
                scan_region(region_base, region_size, needle, hits);
            }
        }
        if (region_size == 0) {
            break;
        }
        address = region_base + region_size;
    }

    logger::info("datafiles: scanned {} regions, {:.1f} MB", regions,
                 static_cast<double>(bytes) / (1024.0 * 1024.0));
    return hits;
}

DWORD WINAPI thread(LPVOID parameter) {
    const auto duration_ms = static_cast<unsigned int>(reinterpret_cast<std::uintptr_t>(parameter));

    logger::info("=== datafiles hunt ===");
    logger::info("datafiles: looking for the DLC's clip_amb_wander entry");

    // Rounds, because the pack is read while the game boots and the string may
    // not exist yet. The boot flow work learned this the expensive way: a single
    // early scan finds nothing and says nothing about why.
    constexpr int kRounds = 30;
    constexpr DWORD kRoundDelayMs = 4000;

    std::vector<Hit> hits;
    for (int round = 1; round <= kRounds && hits.empty(); ++round) {
        hits = scan_process();
        if (hits.empty()) {
            logger::info("datafiles: round {} -- nothing yet", round);
            Sleep(kRoundDelayMs);
        }
    }

    if (hits.empty()) {
        logger::info("datafiles: no hit in {} rounds. Either the name never exists as text,"
                     " or it is stored hashed. 0xE782EC27 is the joaat of the resolved path.",
                     kRounds);
        return 0;
    }

    logger::info("datafiles: {} hit(s)", hits.size());
    for (const Hit& hit : hits) {
        logger::info("datafiles:   0x{:016X}  \"{}\"", hit.address, hit.needle);
    }

    // Watch the most specific hits. A read is what we are after: whoever reads
    // the filename in order to enable the file is the function to intercept.
    const std::size_t watched = std::min(hits.size(), kMaxWatched);
    for (std::size_t i = 0; i < watched; ++i) {
        logger::info("datafiles: watching 0x{:016X} for {} s", hits[i].address, duration_ms / 1000);
        watchpoint::find_writers(hits[i].address, g_module_base, duration_ms,
                                 watchpoint::Trap::ReadsAndWrites);
    }

    logger::info("=== datafiles hunt done ===");
    return 0;
}

}  // namespace

void hunt(std::uintptr_t module_base, unsigned int duration_ms) {
    g_module_base = module_base;
    if (HANDLE handle = CreateThread(nullptr, 0, thread,
                                     reinterpret_cast<LPVOID>(
                                         static_cast<std::uintptr_t>(duration_ms)),
                                     0, nullptr)) {
        CloseHandle(handle);
    }
}

}  // namespace datafiles
