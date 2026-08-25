#include "hitch.h"

#include <windows.h>

#include <atomic>

#include "log.h"

namespace hitch {
namespace {

// A frame over 50 ms is visible; over 33 ms is below 30 fps and worth counting.
constexpr double kSlowMs = 33.0;
constexpr double kHitchMs = 50.0;
constexpr DWORD kSummaryMs = 10000;

LARGE_INTEGER g_frequency{};
LARGE_INTEGER g_previous{};
bool g_running = false;

unsigned long long g_frames = 0;
unsigned long long g_slow = 0;
unsigned long long g_hitches = 0;
double g_total_ms = 0.0;
double g_worst_ms = 0.0;
DWORD g_last_summary = 0;

}  // namespace

void tick() {
#ifdef RDR2FF_RESEARCH_TOOLS
    if (g_frequency.QuadPart == 0) {
        return;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (!g_running) {
        g_running = true;
        g_previous = now;
        g_last_summary = GetTickCount();
        return;
    }

    const double ms = static_cast<double>(now.QuadPart - g_previous.QuadPart) * 1000.0 /
                      static_cast<double>(g_frequency.QuadPart);
    g_previous = now;
    if (ms <= 0.0 || ms > 5000.0) {
        return;  // a load screen or a breakpoint, not a frame
    }

    ++g_frames;
    g_total_ms += ms;
    if (ms > g_worst_ms) {
        g_worst_ms = ms;
    }
    if (ms >= kSlowMs) {
        ++g_slow;
    }
    if (ms >= kHitchMs) {
        ++g_hitches;
        logger::info("hitch: {:.1f} ms frame", ms);
    }

    const DWORD tick_now = GetTickCount();
    if (tick_now - g_last_summary >= kSummaryMs) {
        g_last_summary = tick_now;
        if (g_frames > 0) {
            logger::info("hitch: {} frames, {:.1f} ms average ({:.0f} fps), {} over {:.0f} ms,"
                         " {} over {:.0f} ms, worst {:.1f} ms",
                         g_frames, g_total_ms / static_cast<double>(g_frames),
                         1000.0 / (g_total_ms / static_cast<double>(g_frames)), g_slow, kSlowMs,
                         g_hitches, kHitchMs, g_worst_ms);
        }
        g_frames = 0;
        g_slow = 0;
        g_hitches = 0;
        g_total_ms = 0.0;
        g_worst_ms = 0.0;
    }
#endif
}

void init() {
#ifdef RDR2FF_RESEARCH_TOOLS
    QueryPerformanceFrequency(&g_frequency);
    logger::info("hitch: timing frames, reporting any over {:.0f} ms", kHitchMs);
#endif
}

}  // namespace hitch
