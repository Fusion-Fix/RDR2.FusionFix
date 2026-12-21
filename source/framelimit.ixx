module;

#include <common.hxx>
#ifdef ASI_OVERLAY
#include "StoryDebug.hpp"
#endif
#include "FixSettings.hpp"

export module framelimit;

import common;

// Frame rate limit (MAIN.FPSLimit): 0 = unlimited, -1 = the refresh rate of the display the game is on, else 30 to 1000
// frames per second. The wait comes on the game thread at the start of its frame, which keeps the frames evenly
// spaced. Each frame gets its time slot after the one before, so the pace doesn't drift; a late frame starts the count
// anew instead of rushing the next ones. The main menu and loading screens keep the game's own pace.
namespace
{
    LONGLONG Frequency()
    {
        static const LONGLONG frequency = []
        {
            LARGE_INTEGER value{};
            QueryPerformanceFrequency(&value);
            return value.QuadPart;
        }();
        return frequency;
    }

    LONGLONG Now()
    {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        return now.QuadPart;
    }

    BOOL CALLBACK FindGameWindow(HWND hwnd, LPARAM lParam)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == nullptr)
        {
            *reinterpret_cast<HWND*>(lParam) = hwnd;
            return FALSE;
        }
        return TRUE;
    }

    uint32_t RefreshRate()
    {
        HWND window = nullptr;
        EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&window));
        MONITORINFOEXW monitor{};
        monitor.cbSize = sizeof(monitor);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &monitor) &&
            EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency >= 30)
            return mode.dmDisplayFrequency;
        return 60;
    }

    // Sleeps on a high resolution timer until shortly before the target, then spins the rest
    void WaitUntil(LONGLONG target)
    {
        static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        constexpr double SpinTime = 0.0015;
        const double seconds = double(target - Now()) / double(Frequency());
        if (seconds > SpinTime)
        {
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>((seconds - SpinTime) * 10000000.0);
            if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
                WaitForSingleObject(timer, INFINITE);
            else
                Sleep(static_cast<DWORD>((seconds - SpinTime) * 1000.0));
        }
        while (Now() < target)
            YieldProcessor();
    }

    void Wait()
    {
        static LONGLONG next = 0;
#ifdef ASI_OVERLAY
        const int32_t limit = StoryDebug::Limit(FixSettings().Int("MAIN.FPSLimit"));
        static int previous = 0;
        if (previous != limit) next = 0;
        previous = limit;
#else
        const int32_t limit = FixSettings().Int("MAIN.FPSLimit");
#endif
        if (limit == 0)
        {
            next = 0;
            return;
        }

        // The refresh rate is looked up again now and then beside the game (it takes long enough to stall a frame): the
        // window can move to another display
        static std::atomic<uint32_t> refreshRate{ 0 };
        static std::atomic<bool> reading{};
        static ULONGLONG refreshRateTime = 0;
        if (limit < 0 && (!refreshRate || GetTickCount64() - refreshRateTime > 2000) && !reading.exchange(true))
        {
            refreshRateTime = GetTickCount64();
            std::thread([] { refreshRate = RefreshRate(); reading = false; }).detach();
        }

        const int32_t fps = limit < 0 ? int32_t(refreshRate ? refreshRate.load() : 60) : std::clamp(limit, 30, 1000);
        const LONGLONG period = Frequency() / fps;
        const LONGLONG now = Now();
        if (next == 0 || now > next + period)
        {
            next = now + period;
            return;
        }
        WaitUntil(next);
        next += period;
    }
}

class FrameLimit
{
public:
    FrameLimit()
    {
        FusionFix::onGameProcessEvent() += []()
        {
            Wait();
        };
    }
} FrameLimit;
