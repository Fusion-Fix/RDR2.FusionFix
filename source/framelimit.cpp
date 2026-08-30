#include "framelimit.h"

#include <windows.h>

#include <atomic>

#include "log.h"

namespace framelimit {
namespace {

// Below 20 the game is not being limited, it is being broken; above 1000 the
// period is shorter than the scheduler can resolve and the cap is a spin loop.
constexpr int kMinimumFps = 20;
constexpr int kMaximumFps = 1000;

// Sleep for the coarse part, spin for the last fraction.
//
// A pure sleep overshoots by however much the scheduler feels like, which at a
// 16.7 ms period is the difference between 60 and 55 fps. A pure spin is exact
// and burns a core. The margin is how much is left to the spin, and it depends
// on how good the sleeping is: a high-resolution waitable timer lands within a
// few tenths of a millisecond, a plain Sleep does not.
constexpr double kSpinMarginHighResMs = 0.4;
constexpr double kSpinMarginPlainMs = 2.0;

// Deliberately not timeBeginPeriod.
//
// Raising the system timer resolution would make plain Sleep accurate enough,
// and it is what most limiters do -- but it is a global side effect on a
// machine, it raises power draw, and since Windows 10 2004 its behaviour
// depends on which process asked. The high-resolution waitable timer gets the
// same accuracy for this process alone and asks nobody else to pay for it.
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

std::atomic<int> g_target_fps{0};

LARGE_INTEGER g_frequency{};
long long g_period_ticks = 0;
double g_spin_margin_ms = kSpinMarginPlainMs;
HANDLE g_timer = nullptr;

// When the next frame is allowed to begin. Advanced by exactly one period each
// time, so a frame that runs a little long is paid back by the next one rather
// than added to the total -- which is what keeps a 60 cap at 60.000 instead of
// drifting to 59.4.
long long g_next = 0;

// The summary, which is the whole verification.
constexpr double kSummarySeconds = 30.0;
long long g_summary_started = 0;
unsigned long long g_frames = 0;
unsigned long long g_paced = 0;

double ms_between(long long from, long long to) {
    return static_cast<double>(to - from) * 1000.0 / static_cast<double>(g_frequency.QuadPart);
}

void sleep_ms(double ms) {
    if (g_timer != nullptr) {
        LARGE_INTEGER due{};
        // Negative means relative, in 100 ns units.
        due.QuadPart = -static_cast<LONGLONG>(ms * 10000.0);
        if (due.QuadPart >= 0) {
            return;
        }
        if (SetWaitableTimerEx(g_timer, &due, 0, nullptr, nullptr, nullptr, 0) != 0) {
            WaitForSingleObject(g_timer, INFINITE);
            return;
        }
    }
    Sleep(static_cast<DWORD>(ms));
}

void wait_until(long long deadline) {
    for (;;) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (now.QuadPart >= deadline) {
            return;
        }
        const double remaining = ms_between(now.QuadPart, deadline);
        if (remaining > g_spin_margin_ms) {
            sleep_ms(remaining - g_spin_margin_ms);
        } else {
            YieldProcessor();
        }
    }
}

void report(long long now) {
    const double elapsed = ms_between(g_summary_started, now) / 1000.0;
    if (elapsed <= 0.0 || g_frames == 0) {
        return;
    }
    const double achieved = static_cast<double>(g_frames) / elapsed;
    const double share = 100.0 * static_cast<double>(g_paced) / static_cast<double>(g_frames);
    logger::info("framelimit: {:.0f} s, {} frames, {:.1f} fps against a cap of {}, paced {:.0f}%"
                 " of them",
                 elapsed, g_frames, achieved, g_target_fps.load(std::memory_order_relaxed), share);
    g_summary_started = now;
    g_frames = 0;
    g_paced = 0;
}

}  // namespace

void init(int fps) {
    if (fps == 0) {
        return;
    }
    if (fps < kMinimumFps || fps > kMaximumFps) {
        logger::info("framelimit: {} is outside {}..{} -- ignored, the frame rate is not capped",
                     fps, kMinimumFps, kMaximumFps);
        return;
    }
    if (QueryPerformanceFrequency(&g_frequency) == 0 || g_frequency.QuadPart == 0) {
        logger::info("framelimit: no performance counter -- the frame rate is not capped");
        return;
    }

    g_period_ticks = g_frequency.QuadPart / fps;
    g_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                     TIMER_ALL_ACCESS);
    if (g_timer == nullptr) {
        // Windows before 1803, or the flag refused. Plain sleeping still works,
        // it just needs a wider spin margin to stay accurate.
        g_timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        g_spin_margin_ms = kSpinMarginPlainMs;
        logger::info("framelimit: no high-resolution timer, falling back to a {:.1f} ms spin",
                     g_spin_margin_ms);
    } else {
        g_spin_margin_ms = kSpinMarginHighResMs;
    }

    g_target_fps.store(fps, std::memory_order_relaxed);
    logger::info("framelimit: capping at {} fps ({:.2f} ms per frame)", fps,
                 1000.0 / static_cast<double>(fps));
}

void tick() {
    const int target = g_target_fps.load(std::memory_order_relaxed);
    if (target <= 0) {
        return;
    }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);

    if (g_next == 0) {
        g_next = now.QuadPart + g_period_ticks;
        g_summary_started = now.QuadPart;
        return;
    }

    ++g_frames;
    const Schedule slot = schedule(now.QuadPart, g_next, g_period_ticks);
    if (slot.deadline > now.QuadPart) {
        wait_until(slot.deadline);
        ++g_paced;
    }
    g_next = slot.next;

    if (ms_between(g_summary_started, now.QuadPart) >= kSummarySeconds * 1000.0) {
        report(now.QuadPart);
    }
}

bool active() { return g_target_fps.load(std::memory_order_relaxed) > 0; }

}  // namespace framelimit
