#include "memwatch.h"

#include <windows.h>

#include <psapi.h>

#include "log.h"

namespace memwatch {
namespace {

constexpr DWORD kSampleMs = 100;
constexpr DWORD kSummaryMs = 30000;

// Big enough that ordinary allocation churn is not reported, small enough to
// catch a drop an order of magnitude below the one described.
constexpr SIZE_T kInterestingDrop = 256ull * 1024 * 1024;

double mb(SIZE_T bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

DWORD WINAPI thread(LPVOID) {
    PROCESS_MEMORY_COUNTERS_EX previous{};
    previous.cb = sizeof(previous);
    DWORD last_summary = GetTickCount();
    SIZE_T worst_drop = 0;

    while (true) {
        PROCESS_MEMORY_COUNTERS_EX now{};
        now.cb = sizeof(now);
        if (GetProcessMemoryInfo(GetCurrentProcess(),
                                 reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&now),
                                 sizeof(now)) != 0) {
            if (previous.WorkingSetSize > now.WorkingSetSize) {
                const SIZE_T drop = previous.WorkingSetSize - now.WorkingSetSize;
                if (drop >= kInterestingDrop) {
                    if (drop > worst_drop) {
                        worst_drop = drop;
                    }
                    logger::info("mem: dropped {:.0f} MB in {} ms -- {:.0f} -> {:.0f} MB working"
                                 " set, private {:.0f} MB",
                                 mb(drop), kSampleMs, mb(previous.WorkingSetSize),
                                 mb(now.WorkingSetSize), mb(now.PrivateUsage));
                }
            }
            const DWORD tick = GetTickCount();
            if (tick - last_summary >= kSummaryMs) {
                last_summary = tick;
                logger::info("mem: working set {:.0f} MB, private {:.0f} MB, peak {:.0f} MB,"
                             " worst drop so far {:.0f} MB",
                             mb(now.WorkingSetSize), mb(now.PrivateUsage),
                             mb(now.PeakWorkingSetSize), mb(worst_drop));
            }
            previous = now;
        }
        Sleep(kSampleMs);
    }
}

}  // namespace

void init() {
#ifndef RDR2FF_RESEARCH_TOOLS
    (void)0;
#else
    if (HANDLE handle = CreateThread(nullptr, 0, thread, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("mem: sampling the working set every {} ms, reporting drops over {:.0f} MB",
                 kSampleMs, mb(kInterestingDrop));
#endif
}

}  // namespace memwatch
