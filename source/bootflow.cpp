#include "bootflow.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstring>
#include <string>

#include "log.h"
#include "mem.h"

namespace bootflow {
namespace {

// The path parser, at module +0x2C7F9A8.
//
// It takes a target path as a string, splits it on '.', hashes each segment and
// writes the hashes into the caller's array. Everything the flow does with a
// link goes through here, which makes it the one place where a destination can
// be changed without touching data.
//
// A hard offset, which this project otherwise avoids for good reason: RDR2 gets
// updates and the code is Arxan-packed, so an address is a promise about one
// build. The version is checked below and the hook stays out if it does not
// match. A signature would be better and needs the bytes from a second build
// before it can be written honestly.
constexpr std::uintptr_t kParsePath = 0x2C7F9A8;
constexpr const char* kKnownVersion = "1.0.1491.50";

using ParsePathFn = void (*)(void*, const char*);
ParsePathFn g_original = nullptr;

std::atomic<bool> g_log_paths{false};
std::atomic<bool> g_skip{false};

// What the boot is told instead of what the file says.
//
// Three steps up, not two. The running flow has a sign_in_flow_activity_sentinel
// that boot_launcher_flow.ymt does not, so a path counted from the file lands
// one level short and resolves to nothing -- which shows as a black screen with
// a cursor rather than as an error.
//
// The first entry is the account picker's link to the stinger and it does the
// work: catching it skips the logo video and the legal screen together, landing
// where the legal screen would have gone anyway. The second is the stinger's
// own to_legal, kept for a boot that reaches the video another way.
struct Substitution {
    const char* from;
    const char* to;
};

constexpr Substitution kSubstitutions[] = {
    {"^.^.legal_screen_activity_sentinel.stinger",
     "^.^.^.profile_flow_activity_sentinel.wait_for_profile"},
    {"^.legal_screen", "^.^.^.profile_flow_activity_sentinel.wait_for_profile"},
};

void parse_detour(void* out, const char* path) {
    if (path != nullptr) {
        __try {
            if (g_skip.load(std::memory_order_relaxed)) {
                for (const auto& s : kSubstitutions) {
                    if (std::strcmp(path, s.from) != 0) {
                        continue;
                    }
                    logger::info("intro: \"{}\" -> \"{}\"", s.from, s.to);
                    g_original(out, s.to);
                    return;
                }
            }
            if (g_log_paths.load(std::memory_order_relaxed)) {
                logger::info("intro:   parse \"{}\"", path);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_original(out, path);
}

}  // namespace

void init(std::uintptr_t module_base, bool skip_intro, bool log_paths) {
    g_skip.store(skip_intro, std::memory_order_relaxed);
    g_log_paths.store(log_paths, std::memory_order_relaxed);
    if (!skip_intro && !log_paths) {
        return;
    }

    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("intro: RDR2.exe is {} and the path parser's address is only known for {}"
                     " -- not hooking",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }

    auto* target = reinterpret_cast<void*>(module_base + kParsePath);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&parse_detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("intro: hooking the path parser failed");
        return;
    }
    logger::info("intro: path parser hooked, {}",
                 skip_intro ? "skipping the startup screens" : "logging paths only");
}

}  // namespace bootflow
