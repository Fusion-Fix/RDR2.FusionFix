#include "deviceprobe.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstring>
#include <string>

#include "log.h"
#include "mem.h"

namespace deviceprobe {
namespace {

constexpr std::uintptr_t kGetDevice = 0x25ADDD4;
constexpr const char* kKnownVersion = "1.0.1491.50";

// Four arguments, every one a full machine word.
//
// The parser hook died on exactly this: a byte-sized argument declared as `int`
// truncated a register and the second call took the game with it. Ghidra shows
// three trailing byte parameters here; widening them costs nothing and cannot
// truncate anything.
using GetDeviceFn = void* (*)(char*, std::uintptr_t, std::uintptr_t, std::uintptr_t);
GetDeviceFn g_original = nullptr;

// Nothing touches the log from inside the detour.
constexpr std::size_t kRing = 512;
constexpr std::size_t kPathLength = 160;

struct Slot {
    char path[kPathLength];
    std::uintptr_t buffer;  // where the path lived, for a writability check later
    std::uintptr_t device;
};

Slot g_ring[kRing]{};
std::atomic<unsigned long long> g_written{0};
std::atomic<unsigned long long> g_read{0};
std::atomic<unsigned long long> g_calls{0};
std::atomic<bool> g_draining{false};

// Everything early, then only what could matter.
constexpr unsigned long long kFreeLines = 400;

bool worth_keeping(const char* path) {
    static const char* kWords[] = {"widget", "countdown", "ui/", "ui\\"};
    for (const char* word : kWords) {
        if (std::strstr(path, word) != nullptr) {
            return true;
        }
    }
    return false;
}

bool copy_path(const char* path, char* out, std::size_t capacity) {
    __try {
        std::size_t i = 0;
        for (; i + 1 < capacity && path[i] != 0; ++i) {
            out[i] = path[i];
        }
        out[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* get_device_detour(char* path, std::uintptr_t a, std::uintptr_t b, std::uintptr_t c) {
    void* device = g_original(path, a, b, c);

    if (path != nullptr) {
        char buffer[kPathLength]{};
        if (copy_path(path, buffer, sizeof(buffer))) {
            const unsigned long long call = g_calls.fetch_add(1, std::memory_order_relaxed);
            if (call < kFreeLines || worth_keeping(buffer)) {
                const unsigned long long index =
                    g_written.fetch_add(1, std::memory_order_relaxed) % kRing;
                std::memcpy(g_ring[index].path, buffer, sizeof(buffer));
                g_ring[index].buffer = reinterpret_cast<std::uintptr_t>(path);
                g_ring[index].device = reinterpret_cast<std::uintptr_t>(device);
            }
        }
    }
    return device;
}

// Is the buffer the path lived in writable?
//
// Asked here rather than in the detour: VirtualQuery is a syscall and the whole
// point is that the detour does nothing but copy and count.
const char* storage(std::uintptr_t address) {
    MEMORY_BASIC_INFORMATION info{};
    if (address == 0 || VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == 0) {
        return "?";
    }
    if ((info.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE)) != 0) {
        return info.Type == MEM_PRIVATE ? "writable" : "writable(mapped)";
    }
    return "read-only";
}

DWORD WINAPI drain(LPVOID) {
    unsigned long long last_reported = 0;
    DWORD last_time = GetTickCount();
    while (g_draining.load(std::memory_order_relaxed)) {
        unsigned long long read = g_read.load(std::memory_order_relaxed);
        const unsigned long long written = g_written.load(std::memory_order_relaxed);
        if (written > read + kRing) {
            logger::info("device: {} line(s) lost -- the ring drained too slowly",
                         written - read - kRing);
            read = written - kRing;
        }
        for (; read < written; ++read) {
            const Slot& slot = g_ring[read % kRing];
            logger::info("device: \"{}\"  len {}  {}  -> 0x{:016X}", slot.path,
                         std::strlen(slot.path), storage(slot.buffer), slot.device);
        }
        g_read.store(read, std::memory_order_relaxed);

        // How hot is this really?
        const unsigned long long calls = g_calls.load(std::memory_order_relaxed);
        const DWORD now = GetTickCount();
        if (now - last_time >= 10000) {
            logger::info("device: {} calls so far, {} in the last {} s", calls,
                         calls - last_reported, (now - last_time) / 1000);
            last_reported = calls;
            last_time = now;
        }
        Sleep(500);
    }
    return 0;
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_RESEARCH_TOOLS
    (void)module_base;
#else
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("device: RDR2.exe is {} and GetDevice's address is only known for {}"
                     " -- not hooking",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }

    auto* target = reinterpret_cast<void*>(module_base + kGetDevice);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&get_device_detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("device: hooking GetDevice failed");
        return;
    }
    g_draining.store(true, std::memory_order_relaxed);
    if (HANDLE handle = CreateThread(nullptr, 0, drain, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("device: GetDevice hooked at +0x{:X}", kGetDevice);
#endif
}

}  // namespace deviceprobe
