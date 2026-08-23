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

using ParseFn = char (*)(void*, const char*, int, void*, void*, int);
ParseFn g_original = nullptr;

// It is a generic parser and it runs often. Everything is logged for the first
// stretch, so the shape of the traffic is visible; after that only what matters.
constexpr unsigned long long kFreeLines = 300;
std::atomic<unsigned long long> g_calls{0};

bool interesting(const char* path) {
    static const char* kWords[] = {"countdown", "widget", "timer", "hud"};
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

char parse_detour(void* context, const char* path, int a, void* descriptor, void* out, int b) {
    char buffer[260]{};
    const bool have_path = path != nullptr && copy_path(path, buffer, sizeof(buffer));
    const unsigned long long call = g_calls.fetch_add(1, std::memory_order_relaxed);

    if (have_path && (call < kFreeLines || interesting(buffer))) {
        logger::info("parse: \"{}\"  -> 0x{:016X}  (type 0x{:016X})", buffer,
                     reinterpret_cast<std::uintptr_t>(out),
                     reinterpret_cast<std::uintptr_t>(descriptor));
    }

    return g_original(context, path, a, descriptor, out, b);
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_RESEARCH_TOOLS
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
    logger::info("parse: parser hooked at +0x{:X}, logging the first {} calls and anything about"
                 " widgets or timers",
                 kParse, kFreeLines);
#endif
}

}  // namespace parseprobe
