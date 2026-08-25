#include "memwatch.h"

#include <windows.h>

#include <psapi.h>
#include <dxgi1_4.h>

#include <cstdint>

#include "log.h"

namespace memwatch {
namespace {

constexpr DWORD kSampleMs = 100;
constexpr DWORD kSummaryMs = 30000;

// Big enough that ordinary allocation churn is not reported, small enough to
// catch a drop an order of magnitude below the one described.
constexpr SIZE_T kInterestingDrop = 256ull * 1024 * 1024;

double mb(std::uint64_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

// The GPU side, which the first version of this ignored entirely.
//
// The description behind the stutter mods talks about RAM, and RAM does not
// budge here. But the setting is called aiTextureMaxMem, and nothing says which
// side of the bus it governs -- so measuring only the process working set
// answered half the question and I presented it as the whole one.
//
// This asks DXGI directly, through its own adapter rather than the game's, so
// no game address is involved and nothing about the renderer is disturbed.
struct Video {
    std::uint64_t budget = 0;
    std::uint64_t used = 0;
    bool valid = false;
};

IDXGIAdapter3* g_adapter = nullptr;

void open_adapter() {
    HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    if (dxgi == nullptr) {
        return;
    }
    using FactoryFn = HRESULT(WINAPI*)(REFIID, void**);
    auto* create = reinterpret_cast<FactoryFn>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
    if (create == nullptr) {
        return;
    }
    IDXGIFactory1* factory = nullptr;
    if (FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) ||
        factory == nullptr) {
        return;
    }
    IDXGIAdapter1* adapter = nullptr;
    if (SUCCEEDED(factory->EnumAdapters1(0, &adapter)) && adapter != nullptr) {
        adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&g_adapter));
        adapter->Release();
    }
    factory->Release();
}

Video video() {
    Video out;
    if (g_adapter == nullptr) {
        return out;
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (SUCCEEDED(g_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
        out.budget = info.Budget;
        out.used = info.CurrentUsage;
        out.valid = true;
    }
    return out;
}

DWORD WINAPI thread(LPVOID) {
    open_adapter();
    PROCESS_MEMORY_COUNTERS_EX previous{};
    previous.cb = sizeof(previous);
    DWORD last_summary = GetTickCount();
    SIZE_T worst_drop = 0;
    std::uint64_t previous_video = 0;
    std::uint64_t worst_video_drop = 0;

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
            const Video gpu = video();
            if (gpu.valid) {
                if (previous_video > gpu.used) {
                    const std::uint64_t drop = previous_video - gpu.used;
                    if (drop >= kInterestingDrop) {
                        if (drop > worst_video_drop) {
                            worst_video_drop = drop;
                        }
                        logger::info("mem: VRAM dropped {:.0f} MB in {} ms -- {:.0f} -> {:.0f} MB"
                                     " of {:.0f} MB budget",
                                     mb(drop), kSampleMs, mb(previous_video), mb(gpu.used),
                                     mb(gpu.budget));
                    }
                }
                previous_video = gpu.used;
            }

            const DWORD tick = GetTickCount();
            if (tick - last_summary >= kSummaryMs) {
                last_summary = tick;
                logger::info("mem: RAM {:.0f} MB working / {:.0f} MB private, worst drop {:.0f} MB"
                             " | VRAM {:.0f} of {:.0f} MB, worst drop {:.0f} MB",
                             mb(now.WorkingSetSize), mb(now.PrivateUsage), mb(worst_drop),
                             mb(gpu.used), mb(gpu.budget), mb(worst_video_drop));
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
