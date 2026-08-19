#include "intro.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "log.h"

namespace intro {
namespace {

// The public head of Bink 2's BINK struct, and only the part we need.
//
// Not trusted blindly -- see plausible() below. If the first fields do not read
// like a video, the layout is wrong and nothing is skipped.
struct BinkHead {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t frames;
    std::uint32_t frame_num;
};

using BinkOpenFn = void*(__stdcall*)(const char*, std::uint32_t);
using BinkOpenOptFn = void*(__stdcall*)(const char*, void*);
using BinkGotoFn = void(__stdcall*)(void*, std::uint32_t, std::int32_t);

BinkOpenFn g_open_original = nullptr;
BinkOpenOptFn g_open_opt_original = nullptr;
BinkGotoFn g_goto = nullptr;

std::atomic<bool> g_skip{false};
std::atomic<bool> g_ready{false};

// One line per video, not per frame. A logo is a few hundred frames and this
// runs before anything else exists to read the log.
std::atomic<int> g_opened{0};
std::atomic<int> g_waits_suppressed{0};

// The first argument is not a file name: RDR2 opens from memory, so it points
// at the video itself and starts with the Bink 2 signature (KB2j and friends).
// Logging it as a string produced four readable bytes and then noise.
std::string magic(const char* p) {
    if (p == nullptr) {
        return "<null>";
    }
    std::string out;
    for (int i = 0; i < 4; ++i) {
        const char c = p[i];
        out += (c >= 32 && c < 127) ? c : '?';
    }
    return out;
}

bool plausible(const BinkHead& head) {
    return head.width >= 16 && head.width <= 16384 && head.height >= 16 &&
           head.height <= 16384 && head.frames > 0 && head.frames <= 1000000;
}

// Shared by both entry points, because the game turned out to use the other
// one: the first run hooked BinkOpen, saw BinkWait fire and BinkOpen never,
// which means playback comes in through BinkOpenWithOptions.
void report(const char* what, const char* name, void* bink) {
    const int n = g_opened.fetch_add(1, std::memory_order_relaxed) + 1;
    if (bink == nullptr || n > 16) {
        return;
    }
    const auto* head = static_cast<const BinkHead*>(bink);
    if (plausible(*head)) {
        // The frame count is what makes this safe to do.
        //
        // Suppressing BinkWait did nothing: the two clips took 5.84 s for 301
        // frames, about 51 a second, so playback is paced by the game's frame
        // rate and not by Bink. Jumping is the only lever that reaches it.
        //
        // Not to the very last frame but two short of it, so the loop still
        // gets frames to fetch and cannot sit waiting for one that will never
        // arrive. That is the failure that would cost a hang before the menu.
        // Only the logos, and only the ones that look like logos.
        //
        // The first run skipped everything Bink opened, and the second video
        // is not an intro at all: 1920x440 is a strip in the menu background.
        // Jumping a looping background to its end moments after it opens is
        // exactly the kind of thing that leaves a menu half-built, and that
        // run ended with the game closing itself on a black screen.
        //
        // A logo fills the frame, so the test is the shape: within a tenth of
        // 16:9. The strip is 4.36:1 and fails it by a mile. The count is a
        // second fence -- whatever the intro consists of, it is over long
        // before the fifth video of a session.
        const double aspect = static_cast<double>(head->width) / head->height;
        const bool full_frame = aspect > 1.6 && aspect < 1.96;
        const bool early = n <= 4;
        if (g_skip.load(std::memory_order_relaxed) && g_goto != nullptr && head->frames > 4 &&
            full_frame && early) {
            const std::uint32_t target = head->frames - 2;
            g_goto(bink, target, 0);
            logger::info("intro: skipped to frame {} of {}", target, head->frames);
        } else if (g_skip.load(std::memory_order_relaxed)) {
            logger::info("intro: left alone ({}, {} of the first four)",
                         full_frame ? "fills the frame" : "not a full frame",
                         early ? "one" : "not one");
        }
        logger::info("intro: {} #{} [{}] -> {}x{}, {} frames", what, n, magic(name),
                     head->width, head->height, head->frames);
    } else {
        logger::info("intro: {} #{} \"{}\" -> struct does not read like a video"
                     " ({:#010X} {:#010X} {:#010X})",
                     what, n, name != nullptr ? name : "<null>", head->width, head->height,
                     head->frames);
    }
}

void* __stdcall open_opt_detour(const char* name, void* options) {
    void* bink = g_open_opt_original(name, options);
    report("BinkOpenWithOptions", name, bink);
    return bink;
}

void* __stdcall open_detour(const char* name, std::uint32_t flags) {
    void* bink = g_open_original(name, flags);
    (void)flags;
    report("BinkOpen", name, bink);
    return bink;
}
}  // namespace

bool init(bool enabled) {
    if (g_ready.load(std::memory_order_acquire)) {
        return true;
    }

    // Off means not present.
    //
    // The hooks used to go in regardless and only the behaviour was gated,
    // which is the wrong shape: with the feature off there is no reason to be
    // inside Bink's code at all, and after a startup that ended in the game
    // closing itself, "off" has to mean a plugin that Bink never sees.
    if (!enabled) {
        g_ready.store(true, std::memory_order_release);
        return false;
    }

    HMODULE bink = GetModuleHandleW(L"bink2w64.dll");
    if (bink == nullptr) {
        return false;  // not loaded yet; the worker loop asks again
    }

    auto* open = GetProcAddress(bink, "BinkOpen");
    auto* open_opt = GetProcAddress(bink, "BinkOpenWithOptions");
    g_goto = reinterpret_cast<BinkGotoFn>(GetProcAddress(bink, "BinkGoto"));
    if (open == nullptr && open_opt == nullptr) {
        logger::info("intro: bink2w64.dll is loaded but no BinkOpen entry point exists");
        g_ready.store(true, std::memory_order_release);  // do not ask again
        return false;
    }

    if (MH_CreateHook(reinterpret_cast<void*>(open), reinterpret_cast<void*>(&open_detour),
                      reinterpret_cast<void**>(&g_open_original)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(open)) != MH_OK) {
        logger::info("intro: hooking BinkOpen failed");
        g_ready.store(true, std::memory_order_release);
        return false;
    }

    // Reporting only, so a failure here is worth a line and nothing more.
    if (open_opt != nullptr) {
        if (MH_CreateHook(reinterpret_cast<void*>(open_opt),
                          reinterpret_cast<void*>(&open_opt_detour),
                          reinterpret_cast<void**>(&g_open_opt_original)) != MH_OK ||
            MH_EnableHook(reinterpret_cast<void*>(open_opt)) != MH_OK) {
            logger::info("intro: hooking BinkOpenWithOptions failed");
        }
    }

    logger::info("intro: Bink hooked, skipping the startup logos");
    g_ready.store(true, std::memory_order_release);
    return true;
}

bool ready() { return g_ready.load(std::memory_order_acquire); }

void set_skip(bool on) {
    if (g_skip.exchange(on, std::memory_order_relaxed) != on) {
        logger::info("intro: SkipIntro {}", on ? "on" : "off");
    }
}

}  // namespace intro
