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
//
// 400 was too few to see the archives this now cares about. One run logged 146
// distinct .rpf paths and stopped before a single DLC pack was mounted:
// dlc_content_extra appeared five times and patchPack002 not at all, while
// earlier runs that were allowed to keep going saw 655. The cutscene archives
// that carry Micah's cloth mount later still.
constexpr unsigned long long kFreeLines = 2000;

// The packfile device behind widgets.rpf, and its Open.
//
// GetDevice only ever sees archives, never the files inside them: 655 .rpf paths
// and not one under widgets/. So the individual widget files are read through
// the mounted archive's own device -- the pointer GetDevice hands back for
// "update:/x64/data/ui/widgets.rpf". Its vtable carries Open at +0x48, and that
// is where a file-level redirect would sit.
//
// The vtable belongs to the packfile class, so hooking it catches every archive,
// not just this one. Hence the filter and the ring: it is a hot function.
constexpr std::size_t kOpenSlot = 0x48 / sizeof(void*);

using OpenFn = std::intptr_t (*)(void*, const char*);
OpenFn g_open_original = nullptr;
std::atomic<void*> g_packfile{nullptr};
std::atomic<bool> g_open_hooked{false};
std::atomic<unsigned long long> g_opens{0};

bool worth_keeping(const char* path) {
    static const char* kWords[] = {"widget", "countdown", "ui/", "ui\\",
                                   "cloth", "cutscene", "micah", ".yld"};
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
            if (std::strstr(buffer, "widgets.rpf") != nullptr && device != nullptr) {
                g_packfile.store(device, std::memory_order_relaxed);
            }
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

// The first bytes of a packfile object, read from the drain thread.
//
// Every asset binding the stores hand out carries an image id -- 0x0C57, 0x0E47,
// 0x0047 -- and nothing so far can turn one into an archive name. If a packfile
// carries its own id as a field, this is where it is, and one known pair pins
// the offset: widgets.rpf is 0x0047, because archive 0x0047 holds 457 entries
// and that is update_4.rpf's widget count against the base game's 401.
//
// Read here rather than in the detour: the detour copies a string and counts,
// and dereferencing a freshly returned pointer is not that.
constexpr std::size_t kDeviceBytes = 0x80;
constexpr unsigned long long kMaxDevicesDumped = 64;
std::atomic<unsigned long long> g_dumped{0};

bool copy_guarded(std::uintptr_t from, std::uint8_t* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string hex(const std::uint8_t* bytes, std::size_t count) {
    static const char* kDigits = "0123456789ABCDEF";
    std::string out;
    out.reserve(count * 3);
    for (std::size_t i = 0; i < count; ++i) {
        if (i != 0 && i % 16 == 0) {
            out.push_back(' ');
        }
        out.push_back(kDigits[bytes[i] >> 4]);
        out.push_back(kDigits[bytes[i] & 0xF]);
    }
    return out;
}

void dump_device(const char* path, std::uintptr_t device) {
    if (device == 0 || std::strstr(path, ".rpf") == nullptr) {
        return;
    }
    if (g_dumped.fetch_add(1, std::memory_order_relaxed) >= kMaxDevicesDumped) {
        return;
    }
    std::uint8_t bytes[kDeviceBytes]{};
    if (!copy_guarded(device, bytes, sizeof(bytes))) {
        return;
    }
    logger::info("packfile: \"{}\"", path);
    logger::info("packfile:   0x{:016X}  {}", device, hex(bytes, sizeof(bytes)));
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

std::intptr_t open_detour(void* device, const char* path) {
    if (path != nullptr) {
        char buffer[kPathLength]{};
        if (copy_path(path, buffer, sizeof(buffer))) {
            const unsigned long long call = g_opens.fetch_add(1, std::memory_order_relaxed);
            if (call < kFreeLines || worth_keeping(buffer)) {
                const unsigned long long index =
                    g_written.fetch_add(1, std::memory_order_relaxed) % kRing;
                std::memcpy(g_ring[index].path, buffer, sizeof(buffer));
                g_ring[index].buffer = 0;  // marks an Open rather than a GetDevice
                g_ring[index].device = reinterpret_cast<std::uintptr_t>(device);
            }
        }
    }
    return g_open_original(device, path);
}

// Installed from the drain thread, never from inside a detour.
void hook_open_once() {
    if (g_open_hooked.load(std::memory_order_relaxed)) {
        return;
    }
    void* device = g_packfile.load(std::memory_order_relaxed);
    if (device == nullptr) {
        return;
    }
    void* target = nullptr;
    __try {
        auto* vtable = *reinterpret_cast<void***>(device);
        target = vtable[kOpenSlot];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_open_hooked.store(true, std::memory_order_relaxed);
        logger::info("device: could not read the packfile vtable");
        return;
    }
    g_open_hooked.store(true, std::memory_order_relaxed);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&open_detour),
                      reinterpret_cast<void**>(&g_open_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("device: hooking the packfile Open at 0x{:016X} failed",
                     reinterpret_cast<std::uintptr_t>(target));
        return;
    }
    logger::info("device: packfile Open hooked at 0x{:016X} (device 0x{:016X})",
                 reinterpret_cast<std::uintptr_t>(target),
                 reinterpret_cast<std::uintptr_t>(device));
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
            if (slot.buffer == 0) {
                logger::info("open: \"{}\"  from device 0x{:016X}", slot.path, slot.device);
            } else {
                logger::info("device: \"{}\"  len {}  {}  -> 0x{:016X}", slot.path,
                             std::strlen(slot.path), storage(slot.buffer), slot.device);
                dump_device(slot.path, slot.device);
            }
        }
        g_read.store(read, std::memory_order_relaxed);
        hook_open_once();

        // How hot is this really?
        const unsigned long long calls = g_calls.load(std::memory_order_relaxed);
        const DWORD now = GetTickCount();
        if (now - last_time >= 10000) {
            logger::info("device: {} GetDevice, {} Open ({} new) in the last {} s", calls,
                         g_opens.load(std::memory_order_relaxed), calls - last_reported,
                         (now - last_time) / 1000);
            last_reported = calls;
            last_time = now;
        }
        Sleep(500);
    }
    return 0;
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_PROBES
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
