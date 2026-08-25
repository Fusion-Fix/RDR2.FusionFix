#include "comprobe.h"

#include <windows.h>
#include <objbase.h>
#include <unknwn.h>

#include <MinHook.h>

#include <atomic>
#include <cstdio>

#include "log.h"

namespace comprobe {
namespace {

// {DCB00C01-570F-4A9B-8D69-199FDBA5723B}
constexpr GUID kNetworkListManager = {
    0xDCB00C01, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};

// INetworkListManager: IUnknown (3) + IDispatch (4) + GetNetworks, GetNetwork,
// GetNetworkConnections, GetNetworkConnection, IsConnectedToInternet,
// IsConnected, then GetConnectivity.
constexpr std::size_t kGetConnectivitySlot = 13;

using CoCreateFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
using GetConnectivityFn = HRESULT(WINAPI*)(void*, void*);

CoCreateFn g_cocreate = nullptr;
GetConnectivityFn g_get_connectivity = nullptr;

std::atomic<bool> g_timed{false};
std::atomic<unsigned long long> g_calls{0};
std::atomic<unsigned long long> g_total_us{0};
std::atomic<unsigned long long> g_worst_us{0};

std::string guid_text(REFGUID guid) {
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                  static_cast<unsigned long>(guid.Data1), guid.Data2, guid.Data3, guid.Data4[0],
                  guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5],
                  guid.Data4[6], guid.Data4[7]);
    return buffer;
}

LARGE_INTEGER g_frequency{};

HRESULT WINAPI get_connectivity_detour(void* self, void* out) {
    LARGE_INTEGER start{};
    QueryPerformanceCounter(&start);
    const HRESULT result = g_get_connectivity(self, out);
    LARGE_INTEGER end{};
    QueryPerformanceCounter(&end);

    const unsigned long long us =
        g_frequency.QuadPart != 0
            ? static_cast<unsigned long long>((end.QuadPart - start.QuadPart) * 1000000 /
                                              g_frequency.QuadPart)
            : 0;
    g_calls.fetch_add(1, std::memory_order_relaxed);
    g_total_us.fetch_add(us, std::memory_order_relaxed);
    unsigned long long worst = g_worst_us.load(std::memory_order_relaxed);
    while (us > worst && !g_worst_us.compare_exchange_weak(worst, us)) {
    }
    return result;
}

void time_the_interface(void* instance) {
    if (g_timed.exchange(true)) {
        return;
    }
    void* target = nullptr;
    __try {
        auto* vtable = *reinterpret_cast<void***>(instance);
        target = vtable[kGetConnectivitySlot];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logger::info("com: could not read the interface vtable");
        return;
    }
    if (MH_CreateHook(target, reinterpret_cast<void*>(&get_connectivity_detour),
                      reinterpret_cast<void**>(&g_get_connectivity)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("com: hooking GetConnectivity at 0x{:016X} failed",
                     reinterpret_cast<std::uintptr_t>(target));
        return;
    }
    logger::info("com: timing GetConnectivity at 0x{:016X}",
                 reinterpret_cast<std::uintptr_t>(target));
}

HRESULT WINAPI cocreate_detour(REFCLSID clsid, LPUNKNOWN outer, DWORD context, REFIID iid,
                               LPVOID* out) {
    const HRESULT result = g_cocreate(clsid, outer, context, iid, out);
    const bool interesting = IsEqualCLSID(clsid, kNetworkListManager);
    if (interesting) {
        logger::info("com: CoCreateInstance {} -> 0x{:08X}", guid_text(clsid),
                     static_cast<unsigned>(result));
        if (SUCCEEDED(result) && out != nullptr && *out != nullptr) {
            time_the_interface(*out);
        }
    }
    return result;
}

DWORD WINAPI report(LPVOID) {
    while (true) {
        Sleep(10000);
        const unsigned long long calls = g_calls.load(std::memory_order_relaxed);
        if (calls == 0) {
            continue;
        }
        logger::info("com: GetConnectivity {} call(s), {} us average, {} us worst", calls,
                     g_total_us.load(std::memory_order_relaxed) / calls,
                     g_worst_us.load(std::memory_order_relaxed));
    }
}

}  // namespace

void init() {
#ifndef RDR2FF_RESEARCH_TOOLS
    (void)0;
#else
    QueryPerformanceFrequency(&g_frequency);
    HMODULE ole32 = LoadLibraryW(L"ole32.dll");
    if (ole32 == nullptr) {
        return;
    }
    auto* target = GetProcAddress(ole32, "CoCreateInstance");
    if (target == nullptr ||
        MH_CreateHook(target, reinterpret_cast<void*>(&cocreate_detour),
                      reinterpret_cast<void**>(&g_cocreate)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("com: hooking CoCreateInstance failed");
        return;
    }
    if (HANDLE handle = CreateThread(nullptr, 0, report, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("com: watching for CLSID_NetworkListManager");
#endif
}

}  // namespace comprobe
