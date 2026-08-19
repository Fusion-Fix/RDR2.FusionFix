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

// Hooking Bink's exports, but at the only moment it is safe to.
//
// Attempt one patched the exports from the worker loop and crashed: the DLL is
// loaded late rather than imported, so by the time the loop noticed it the game
// was already executing inside it, and patching running code is a crash with a
// delay fuse.
//
// Attempt two handed out our own function pointers from a GetProcAddress hook
// and never fired at all -- the game resolves Bink's functions by some other
// route, which is what an Arxan-protected binary tends to do.
//
// What is left is the first approach at the right time. Either bink2w64.dll is
// already loaded when the plugin starts, and then nothing has played a video
// yet, or it is not, and then the instant it appears is the one moment when it
// is mapped and provably unused. LoadLibraryExW gives us that instant: the real
// call runs first, so the loader lock is already released when the hooks go in.
std::atomic<bool> g_bink_hooked{false};

void install(HMODULE bink) {
    if (bink == nullptr || g_bink_hooked.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    g_goto = reinterpret_cast<BinkGotoFn>(GetProcAddress(bink, "BinkGoto"));
    auto* open = GetProcAddress(bink, "BinkOpen");
    auto* open_opt = GetProcAddress(bink, "BinkOpenWithOptions");

    int hooked = 0;
    if (open != nullptr &&
        MH_CreateHook(reinterpret_cast<void*>(open), reinterpret_cast<void*>(&open_detour),
                      reinterpret_cast<void**>(&g_open_original)) == MH_OK &&
        MH_EnableHook(reinterpret_cast<void*>(open)) == MH_OK) {
        ++hooked;
    }
    if (open_opt != nullptr &&
        MH_CreateHook(reinterpret_cast<void*>(open_opt), reinterpret_cast<void*>(&open_opt_detour),
                      reinterpret_cast<void**>(&g_open_opt_original)) == MH_OK &&
        MH_EnableHook(reinterpret_cast<void*>(open_opt)) == MH_OK) {
        ++hooked;
    }

    logger::info("intro: bink2w64.dll hooked ({} of 2 entry points, BinkGoto {})", hooked,
                 g_goto != nullptr ? "found" : "MISSING -- nothing will be skipped");
}

using LoadLibraryExWFn = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);
LoadLibraryExWFn g_loadlib_original = nullptr;

bool is_bink(LPCWSTR path) {
    if (path == nullptr) {
        return false;
    }
    const wchar_t* leaf = path;
    for (const wchar_t* p = path; *p != L'\0'; ++p) {
        if (*p == L'\\' || *p == L'/') {
            leaf = p + 1;
        }
    }
    return _wcsicmp(leaf, L"bink2w64.dll") == 0;
}

HMODULE WINAPI loadlib_detour(LPCWSTR path, HANDLE file, DWORD flags) {
    HMODULE module = g_loadlib_original(path, file, flags);

    // Only for a real load: the flags below map the file for inspection rather
    // than for running it, and there is nothing to hook in that.
    constexpr DWORD kNotExecutable =
        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE;
    if (module != nullptr && (flags & kNotExecutable) == 0 && is_bink(path)) {
        install(module);
    }
    return module;
}

}  // namespace

bool init(bool enabled) {
    if (g_ready.exchange(true, std::memory_order_acq_rel)) {
        return false;  // once only
    }
    if (!enabled) {
        return false;  // off means this plugin is never near the video path
    }
    g_skip.store(true, std::memory_order_relaxed);

    if (HMODULE bink = GetModuleHandleW(L"bink2w64.dll"); bink != nullptr) {
        install(bink);
        return true;
    }

    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    auto* target = kernel != nullptr ? GetProcAddress(kernel, "LoadLibraryExW") : nullptr;
    if (target == nullptr) {
        logger::info("intro: LoadLibraryExW not found -- SkipIntro not installed");
        return false;
    }
    if (MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&loadlib_detour),
                      reinterpret_cast<void**>(&g_loadlib_original)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(target)) != MH_OK) {
        logger::info("intro: hooking LoadLibraryExW failed -- SkipIntro not installed");
        return false;
    }
    logger::info("intro: bink2w64.dll not loaded yet -- waiting for it");
    return true;
}

bool ready() { return g_ready.load(std::memory_order_acquire); }

void set_skip(bool on) { g_skip.store(on, std::memory_order_relaxed); }

}  // namespace intro
