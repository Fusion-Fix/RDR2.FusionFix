#include "parseprobe.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstring>
#include <string>

#include "log.h"
#include "mem.h"

namespace parseprobe {
namespace {

// The parser, at module +0x25DD50C.
//
// Hard offset and version-gated, like the boot flow hook and for the same
// reason. Taken from the decompiled call in the setup2.xml path, where its
// arguments are legible.
constexpr std::uintptr_t kParse = 0x25DD50C;
constexpr const char* kKnownVersion = "1.0.1491.50";

// Every argument is a full machine word.
//
// The first version declared the third as `int`, which truncates R8 to 32 bits.
// The call site the signature was read from passes 0 there, so the first parse
// went through and the game died on the next one. Ghidra gives the arity as six
// and the return as a single byte, which the rest of this matches.
using ParseFn = char (*)(void*, const char*, std::uintptr_t, void*, void*, std::uintptr_t);
ParseFn g_original = nullptr;

// Nothing is written to disk from inside the detour.
//
// The parser sets a global while it works and is called during loading; blocking
// it on file I/O is asking for the crash we got. Paths go into a ring here and a
// separate thread empties it.
constexpr std::size_t kRing = 256;
constexpr std::size_t kPathLength = 200;

struct Slot {
    char path[kPathLength];
    std::uintptr_t out;
};

Slot g_ring[kRing]{};
std::atomic<unsigned long long> g_written{0};
std::atomic<unsigned long long> g_read{0};
std::atomic<unsigned long long> g_calls{0};
std::atomic<bool> g_draining{false};

constexpr unsigned long long kFreeLines = 300;

bool interesting(const char* path) {
    static const char* kWords[] = {"gameconfig", "config", "countdown", "widget", "timer", "hud"};
    for (const char* word : kWords) {
        if (std::strstr(path, word) != nullptr) {
            return true;
        }
    }
    return false;
}

// Copies the path out before anything else touches it.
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

char parse_detour(void* context, const char* path, std::uintptr_t a, void* descriptor, void* out,
                  std::uintptr_t b) {
    if (path != nullptr) {
        char buffer[kPathLength]{};
        if (copy_path(path, buffer, sizeof(buffer))) {
            const unsigned long long call = g_calls.fetch_add(1, std::memory_order_relaxed);
            if (call < kFreeLines || interesting(buffer)) {
                const unsigned long long index =
                    g_written.fetch_add(1, std::memory_order_relaxed) % kRing;
                std::memcpy(g_ring[index].path, buffer, sizeof(buffer));
                g_ring[index].out = reinterpret_cast<std::uintptr_t>(out);
            }
        }
    }

    return g_original(context, path, a, descriptor, out, b);
}

// Empties the ring onto disk, away from the parser.
DWORD WINAPI drain(LPVOID) {
    while (g_draining.load(std::memory_order_relaxed)) {
        unsigned long long read = g_read.load(std::memory_order_relaxed);
        const unsigned long long written = g_written.load(std::memory_order_relaxed);
        // Only report what has not been overwritten while we slept.
        if (written > read + kRing) {
            logger::info("parse: {} line(s) lost -- the ring filled faster than it drained",
                         written - read - kRing);
            read = written - kRing;
        }
        for (; read < written; ++read) {
            const Slot& slot = g_ring[read % kRing];
            logger::info("parse: \"{}\"  -> 0x{:016X}", slot.path, slot.out);
        }
        g_read.store(read, std::memory_order_relaxed);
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
        logger::info("parse: RDR2.exe is {} and the parser's address is only known for {}"
                     " -- not hooking",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }

    auto* target = reinterpret_cast<void*>(module_base + kParse);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&parse_detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("parse: hooking the parser failed");
        return;
    }
    g_draining.store(true, std::memory_order_relaxed);
    if (HANDLE handle = CreateThread(nullptr, 0, drain, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("parse: parser hooked at +0x{:X}, logging the first {} calls and anything about"
                 " widgets or timers",
                 kParse, kFreeLines);
#endif
}

}  // namespace parseprobe
