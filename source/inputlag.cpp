#include "inputlag.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <string>

#include "log.h"

namespace inputlag {
namespace {

using SetHookAFn = HHOOK(WINAPI*)(int, HOOKPROC, HINSTANCE, DWORD);
using SetHookWFn = HHOOK(WINAPI*)(int, HOOKPROC, HINSTANCE, DWORD);
using UnhookFn = BOOL(WINAPI*)(HHOOK);

SetHookAFn g_set_a = nullptr;
SetHookWFn g_set_w = nullptr;
UnhookFn g_unhook = nullptr;

const char* hook_name(int id) {
    switch (id) {
        case WH_KEYBOARD: return "WH_KEYBOARD";
        case WH_KEYBOARD_LL: return "WH_KEYBOARD_LL";
        case WH_MOUSE: return "WH_MOUSE";
        case WH_MOUSE_LL: return "WH_MOUSE_LL";
        case WH_GETMESSAGE: return "WH_GETMESSAGE";
        case WH_CALLWNDPROC: return "WH_CALLWNDPROC";
        case WH_CBT: return "WH_CBT";
        case WH_SHELL: return "WH_SHELL";
        case WH_FOREGROUNDIDLE: return "WH_FOREGROUNDIDLE";
        default: return "other";
    }
}

// Which module a callback belongs to, which is the useful half of the answer:
// the game itself, the Social Club overlay, or something else entirely.
std::string module_of(HOOKPROC proc) {
    HMODULE owner = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(proc), &owner) == 0 ||
        owner == nullptr) {
        return "<unknown>";
    }
    wchar_t wide[MAX_PATH]{};
    if (GetModuleFileNameW(owner, wide, MAX_PATH) == 0) {
        return "<unknown>";
    }
    const wchar_t* leaf = wcsrchr(wide, static_cast<wchar_t>(92));  // backslash
    const wchar_t* name = leaf != nullptr ? leaf + 1 : wide;
    std::string out;
    for (const wchar_t* p = name; *p != 0; ++p) {
        out.push_back(*p < 0x80 ? static_cast<char>(*p) : '?');
    }
    return out;
}

void describe(const char* what, int id, HOOKPROC proc, DWORD thread, HHOOK result) {
    logger::info("input: {} {} ({}) from {} thread {} -> {}", what, id, hook_name(id),
                 module_of(proc), thread, result != nullptr ? "installed" : "failed");
}

// The one hook worth refusing.
//
// The log settled it: RDR2.exe installs WH_KEYBOARD_LL with thread 0 -- global,
// every process on the machine -- at startup, and never removes it. The
// community workaround of running the benchmark does not unhook anything, which
// is why it did not help here.
//
// A global low-level keyboard hook is answered synchronously by the installing
// process. A backgrounded game is throttled by design, so every keystroke
// everywhere waits on it. Declining to install it is the whole fix, if nothing
// depends on it -- which is what this build is for.
//
// A handle is still returned, and a non-null one, because a caller that checks
// for failure should see success. Whatever it later passes to
// UnhookWindowsHookEx simply fails, which is harmless.
constexpr int kRefusedHook = WH_KEYBOARD_LL;
// On everywhere.
//
// This was briefly off in research builds, so that the COM probe could see
// keystrokes reach the callback it was timing. That reason applied to one build
// and the carve-out applied to all of them, which left the fix silently absent
// from every diagnostic build afterwards. If a measurement needs the hook back,
// it can say so deliberately.
std::atomic<bool> g_refuse{true};
HHOOK g_pretend = reinterpret_cast<HHOOK>(static_cast<std::uintptr_t>(0xF05105));

HHOOK WINAPI set_a_detour(int id, HOOKPROC proc, HINSTANCE instance, DWORD thread) {
    if (g_refuse.load(std::memory_order_relaxed) && id == kRefusedHook && thread == 0) {
        logger::info("input: refused a global {} from {} -- returning a handle anyway",
                     hook_name(id), module_of(proc));
        return g_pretend;
    }
    const HHOOK result = g_set_a(id, proc, instance, thread);
    describe("SetWindowsHookExA", id, proc, thread, result);
    return result;
}

HHOOK WINAPI set_w_detour(int id, HOOKPROC proc, HINSTANCE instance, DWORD thread) {
    if (g_refuse.load(std::memory_order_relaxed) && id == kRefusedHook && thread == 0) {
        logger::info("input: refused a global {} from {} -- returning a handle anyway",
                     hook_name(id), module_of(proc));
        return g_pretend;
    }
    const HHOOK result = g_set_w(id, proc, instance, thread);
    describe("SetWindowsHookExW", id, proc, thread, result);
    return result;
}

BOOL WINAPI unhook_detour(HHOOK hook) {
    if (hook == g_pretend) {
        logger::info("input: the game unhooked the one we never installed");
        return TRUE;
    }
    const BOOL result = g_unhook(hook);
    logger::info("input: UnhookWindowsHookEx 0x{:016X} -> {}",
                 reinterpret_cast<std::uintptr_t>(hook), result != 0 ? "ok" : "failed");
    return result;
}

}  // namespace

void init() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
        logger::info("input: no user32");
        return;
    }
    auto* set_a = GetProcAddress(user32, "SetWindowsHookExA");
    auto* set_w = GetProcAddress(user32, "SetWindowsHookExW");
    auto* unhook = GetProcAddress(user32, "UnhookWindowsHookEx");

    int installed = 0;
    if (set_a != nullptr &&
        MH_CreateHook(set_a, reinterpret_cast<void*>(&set_a_detour),
                      reinterpret_cast<void**>(&g_set_a)) == MH_OK &&
        MH_EnableHook(set_a) == MH_OK) {
        ++installed;
    }
    if (set_w != nullptr &&
        MH_CreateHook(set_w, reinterpret_cast<void*>(&set_w_detour),
                      reinterpret_cast<void**>(&g_set_w)) == MH_OK &&
        MH_EnableHook(set_w) == MH_OK) {
        ++installed;
    }
    if (unhook != nullptr &&
        MH_CreateHook(unhook, reinterpret_cast<void*>(&unhook_detour),
                      reinterpret_cast<void**>(&g_unhook)) == MH_OK &&
        MH_EnableHook(unhook) == MH_OK) {
        ++installed;
    }
    logger::info("input: watching {} of 3 hook APIs, global {} {}", installed,
                 hook_name(kRefusedHook),
                 g_refuse.load(std::memory_order_relaxed) ? "will be refused"
                                                          : "LEFT IN PLACE (research build)");
}

}  // namespace inputlag
