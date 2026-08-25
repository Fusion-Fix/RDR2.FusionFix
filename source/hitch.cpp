#include "hitch.h"

#include <windows.h>

#include <atomic>
#include <cstddef>

#include "log.h"

namespace hitch {
namespace {

// Relative, not absolute.
//
// The first version counted frames over 33 and 50 ms, thresholds that belong to
// a 60 Hz world. On a 120 Hz screen with FreeSync the normal frame is 11 ms, and
// what the player calls stutter is a frame of 20 -- which the old thresholds
// waved straight through. A run he described as "rougher in town" logged zero
// slow frames while its worst frames doubled from 13 to 24 ms.
//
// So a frame counts as a spike when it takes twice the recent average, with a
// floor so that idling at 300 fps does not report every hiccup of 4 ms.
constexpr double kSpikeFactor = 2.0;
constexpr double kSpikeFloorMs = 8.0;
constexpr DWORD kSummaryMs = 10000;

// Enough frames to see the shape of a ten second window at 120 fps.
constexpr std::size_t kWindow = 2048;
double g_window[kWindow]{};
std::size_t g_window_count = 0;

// The average of the last few frames, which is what a spike is measured against.
constexpr std::size_t kRecent = 60;
double g_recent[kRecent]{};
std::size_t g_recent_next = 0;
std::size_t g_recent_count = 0;

double recent_average() {
    if (g_recent_count == 0) {
        return 0.0;
    }
    double total = 0.0;
    for (std::size_t i = 0; i < g_recent_count; ++i) {
        total += g_recent[i];
    }
    return total / static_cast<double>(g_recent_count);
}

// The slowest one percent, which is the number that matches what people feel.
double one_percent_low_ms() {
    if (g_window_count == 0) {
        return 0.0;
    }
    const std::size_t take = g_window_count / 100 + 1;
    double worst[64]{};
    std::size_t held = 0;
    for (std::size_t i = 0; i < g_window_count; ++i) {
        if (held < take && held < 64) {
            worst[held++] = g_window[i];
            continue;
        }
        std::size_t smallest = 0;
        for (std::size_t j = 1; j < held; ++j) {
            if (worst[j] < worst[smallest]) {
                smallest = j;
            }
        }
        if (g_window[i] > worst[smallest]) {
            worst[smallest] = g_window[i];
        }
    }
    double total = 0.0;
    for (std::size_t i = 0; i < held; ++i) {
        total += worst[i];
    }
    return held != 0 ? total / static_cast<double>(held) : 0.0;
}

LARGE_INTEGER g_frequency{};
LARGE_INTEGER g_previous{};
bool g_running = false;

unsigned long long g_frames = 0;
unsigned long long g_spikes = 0;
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

    const double average = recent_average();
    ++g_frames;
    g_total_ms += ms;
    if (ms > g_worst_ms) {
        g_worst_ms = ms;
    }
    if (g_window_count < kWindow) {
        g_window[g_window_count++] = ms;
    }
    if (average > 0.0 && ms >= kSpikeFloorMs && ms >= average * kSpikeFactor) {
        ++g_spikes;
        logger::info("hitch: {:.1f} ms frame, {:.1f}x the recent {:.1f} ms", ms, ms / average,
                     average);
    }
    g_recent[g_recent_next] = ms;
    g_recent_next = (g_recent_next + 1) % kRecent;
    if (g_recent_count < kRecent) {
        ++g_recent_count;
    }

    const DWORD tick_now = GetTickCount();
    if (tick_now - g_last_summary >= kSummaryMs) {
        g_last_summary = tick_now;
        if (g_frames > 0) {
            const double mean = g_total_ms / static_cast<double>(g_frames);
            const double low = one_percent_low_ms();
            logger::info("hitch: {} frames, {:.1f} ms avg ({:.0f} fps), 1% low {:.1f} ms"
                         " ({:.0f} fps), {} spike(s), worst {:.1f} ms",
                         g_frames, mean, 1000.0 / mean, low, low > 0.0 ? 1000.0 / low : 0.0,
                         g_spikes, g_worst_ms);
        }
        g_frames = 0;
        g_spikes = 0;
        g_total_ms = 0.0;
        g_worst_ms = 0.0;
        g_window_count = 0;
    }
#endif
}

void init() {
#ifdef RDR2FF_RESEARCH_TOOLS
    QueryPerformanceFrequency(&g_frequency);
    logger::info("hitch: timing frames, reporting any at {:.0f}x the recent average",
                 kSpikeFactor);
#endif
}

}  // namespace hitch
