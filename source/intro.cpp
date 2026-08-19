#include "intro.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#include "log.h"

namespace intro {
namespace {

// The public head of Bink 2's BINK struct, and only the part we need.
//
// Confirmed in the game rather than assumed: the two clips of a session
// reported 3840x2160 with 301 frames and 1920x440 with 481, which is what a
// video looks like.
struct BinkHead {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t frames;
    std::uint32_t frame_num;
};

using BinkOpenFn = void*(__stdcall*)(const char*, std::uint32_t);
using BinkOpenOptFn = void*(__stdcall*)(const char*, void*);
using BinkGotoFn = void(__stdcall*)(void*, std::uint32_t, std::int32_t);
using GetProcAddressFn = FARPROC(WINAPI*)(HMODULE, LPCSTR);

GetProcAddressFn g_getproc_original = nullptr;
BinkOpenFn g_open_original = nullptr;
BinkOpenOptFn g_open_opt_original = nullptr;
BinkGotoFn g_goto = nullptr;

std::atomic<bool> g_skip{false};
std::atomic<bool> g_ready{false};
std::atomic<int> g_opened{0};

bool plausible(const BinkHead& head) {
    return head.width >= 16 && head.width <= 16384 && head.height >= 16 &&
           head.height <= 16384 && head.frames > 0 && head.frames <= 1000000;
}

// The first argument is not a file name: RDR2 opens from memory, so it points
// at the video itself and starts with the Bink 2 signature. Logging it as a
// string gave four readable bytes and then noise.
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

void report(const char* what, const char* name, void* bink) {
    const int n = g_opened.fetch_add(1, std::memory_order_relaxed) + 1;
    if (bink == nullptr || n > 16) {
        return;
    }
    const auto* head = static_cast<const BinkHead*>(bink);
    if (!plausible(*head)) {
        logger::info("intro: {} #{} -> struct does not read like a video"
                     " ({:#010X} {:#010X} {:#010X}) -- not touching it",
                     what, n, head->width, head->height, head->frames);
        return;
    }

    // The first video of the session, and nothing else.
    //
    // "One of the first four" was my fence and it was too loose: the second
    // clip is already the strip in the menu background, and a rule that can
    // reach a video nobody asked it to reach is a rule waiting to break
    // something. The intro is the first thing that plays, so first is the
    // whole of it.
    //
    // The shape test stays as a second condition rather than a replacement:
    // being first is what makes it the intro, filling the frame is what makes
    // it a logo, and needing both costs nothing.
    const double aspect = static_cast<double>(head->width) / head->height;
    const bool full_frame = aspect > 1.6 && aspect < 1.96;
    const bool first = n == 1;

    if (g_skip.load(std::memory_order_relaxed) && g_goto != nullptr && head->frames > 4 &&
        full_frame && first) {
        const std::uint32_t target = head->frames - 2;
        g_goto(bink, target, 0);
        logger::info("intro: {} #{} [{}] {}x{}, {} frames -- skipped to {}", what, n, magic(name),
                     head->width, head->height, head->frames, target);
    } else {
        logger::info("intro: {} #{} [{}] {}x{}, {} frames -- left alone", what, n, magic(name),
                     head->width, head->height, head->frames);
    }
}

void* __stdcall open_detour(const char* name, std::uint32_t flags) {
    void* bink = g_open_original(name, flags);
    report("BinkOpen", name, bink);
    return bink;
}

void* __stdcall open_opt_detour(const char* name, void* options) {
    void* bink = g_open_opt_original(name, options);
    report("BinkOpenWithOptions", name, bink);
    return bink;
}

// Hand the game our wrapper instead of Bink's function.
//
// This exists because the direct way did not survive contact. Detouring the
// exports means patching bink2w64.dll's code; the DLL is loaded late rather
// than imported, so by the time the retry loop noticed it the game was already
// executing inside it. Patching code that is running is a crash with a delay
// fuse -- it worked twice and then closed the game on a black screen.
//
// Nothing of Bink's is patched here. The game asks for an address and gets
// ours. The single hook is on GetProcAddress and goes in while the plugin
// loads, before the game has started the threads that would race with it.
FARPROC WINAPI getproc_detour(HMODULE module, LPCSTR name) {
    FARPROC real = g_getproc_original(module, name);

    // Ordinals carry no name to compare, and the prefix test keeps this cheap:
    // GetProcAddress is called constantly and almost never for us.
    if (real == nullptr || IS_INTRESOURCE(name) || std::strncmp(name, "Bink", 4) != 0) {
        return real;
    }

    if (std::strcmp(name, "BinkGoto") == 0) {
        g_goto = reinterpret_cast<BinkGotoFn>(real);
        return real;
    }
    if (std::strcmp(name, "BinkOpenWithOptions") == 0) {
        g_open_opt_original = reinterpret_cast<BinkOpenOptFn>(real);
        logger::info("intro: handing out our BinkOpenWithOptions");
        return reinterpret_cast<FARPROC>(&open_opt_detour);
    }
    if (std::strcmp(name, "BinkOpen") == 0) {
        g_open_original = reinterpret_cast<BinkOpenFn>(real);
        logger::info("intro: handing out our BinkOpen");
        return reinterpret_cast<FARPROC>(&open_detour);
    }
    return real;
}

}  // namespace

bool init(bool enabled) {
    if (g_ready.exchange(true, std::memory_order_acq_rel)) {
        return false;  // once only
    }

    // Off means not present: with the feature off this plugin has no business
    // anywhere near the video path.
    if (!enabled) {
        return false;
    }

    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    if (kernel == nullptr) {
        logger::info("intro: no kernel32 handle -- SkipIntro not installed");
        return false;
    }
    auto* target = GetProcAddress(kernel, "GetProcAddress");
    if (target == nullptr) {
        logger::info("intro: GetProcAddress not found -- SkipIntro not installed");
        return false;
    }

    if (MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&getproc_detour),
                      reinterpret_cast<void**>(&g_getproc_original)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(target)) != MH_OK) {
        logger::info("intro: hooking GetProcAddress failed -- SkipIntro not installed");
        return false;
    }

    g_skip.store(true, std::memory_order_relaxed);
    logger::info("intro: SkipIntro armed -- waiting for the game to ask Bink for its functions");
    return true;
}

bool ready() { return g_ready.load(std::memory_order_acquire); }

void set_skip(bool on) { g_skip.store(on, std::memory_order_relaxed); }

}  // namespace intro
