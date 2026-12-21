module;

#include <common.hxx>
#ifdef ASI_OVERLAY
#include "StoryDebug.hpp"
#endif
#include <optional>

export module input;

import common;

// The game installs a system-wide low-level keyboard hook and keeps it until it exits. Windows then waits for the game
// to answer every key press in every program, so typing lags everywhere, the more the busier the game is. The game reads
// its keys without it; the hook is declined and the game is given a handle that it can unhook as usual.
namespace
{
    const HHOOK DeclinedHook = reinterpret_cast<HHOOK>(static_cast<uintptr_t>(0xF05105));

    SafetyHookInline SetWindowsHookExAHook{};
    SafetyHookInline SetWindowsHookExWHook{};
    SafetyHookInline UnhookWindowsHookExHook{};

    HHOOK WINAPI SetWindowsHookExAProxy(int idHook, HOOKPROC lpfn, HINSTANCE hmod, DWORD dwThreadId)
    {
        if (idHook == WH_KEYBOARD_LL && dwThreadId == 0)
            return DeclinedHook;
        return SetWindowsHookExAHook.stdcall<HHOOK>(idHook, lpfn, hmod, dwThreadId);
    }

    HHOOK WINAPI SetWindowsHookExWProxy(int idHook, HOOKPROC lpfn, HINSTANCE hmod, DWORD dwThreadId)
    {
        if (idHook == WH_KEYBOARD_LL && dwThreadId == 0)
            return DeclinedHook;
        return SetWindowsHookExWHook.stdcall<HHOOK>(idHook, lpfn, hmod, dwThreadId);
    }

    BOOL WINAPI UnhookWindowsHookExProxy(HHOOK hhk)
    {
        if (hhk == DeclinedHook)
            return TRUE;
        return UnhookWindowsHookExHook.stdcall<BOOL>(hhk);
    }

    // A mouse with a high polling rate sends up to 8000 raw input messages a second. The game's window thread takes each
    // one on its own while it holds a lock the game's frame waits for, and it can't keep up: frames stall for seconds.
    // When the game reads a mouse movement, the movement queued behind it is read at once and added to it, so the window
    // thread gets one message where there were many. Nothing is lost: reports that aren't plain movement (buttons, the
    // wheel, other devices) and the movement after them come back to the window in their order.
    SafetyHookInline GetRawInputDataHook{};

    struct Pending
    {
        RAWINPUT input;
        std::atomic<bool> used;
    };
    Pending PendingInputs[64]{};
    HWND InputWindow = nullptr;

    bool IsPlainMove(const RAWINPUT& input)
    {
        return input.header.dwType == RIM_TYPEMOUSE && !(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) && !input.data.mouse.usButtonFlags;
    }

    Pending* FindPending(HRAWINPUT handle)
    {
        auto pending = reinterpret_cast<Pending*>(handle);
        if (pending >= std::begin(PendingInputs) && pending < std::end(PendingInputs) && pending->used)
            return pending;
        return nullptr;
    }

    // Hands a report back to the window as a message of its own
    void Repost(const RAWINPUT& input)
    {
        for (auto& pending : PendingInputs)
        {
            bool expected = false;
            if (pending.used.compare_exchange_strong(expected, true))
            {
                pending.input = input;
                if (!PostMessageW(InputWindow, WM_INPUT, RIM_INPUT, reinterpret_cast<LPARAM>(&pending)))
                    pending.used = false;
                return;
            }
        }
    }

    // Reads the raw input queued on this thread: movement up to the first other report goes into the one the game reads
    void TakeQueuedMovement(RAWINPUT& target)
    {
        alignas(8) static thread_local uint8_t buffer[0x8000];
        std::optional<RAWINPUT> later;
        for (;;)
        {
            UINT size = sizeof(buffer);
            const UINT count = GetRawInputBuffer(reinterpret_cast<RAWINPUT*>(buffer), &size, sizeof(RAWINPUTHEADER));
            if (count == 0 || count == UINT(-1))
                break;

            auto input = reinterpret_cast<RAWINPUT*>(buffer);
            for (UINT i = 0; i < count; ++i, input = reinterpret_cast<RAWINPUT*>(reinterpret_cast<uint8_t*>(input) + ((input->header.dwSize + 7) & ~7u)))
            {
                const bool move = IsPlainMove(*input) && input->header.hDevice == target.header.hDevice;
                if (!later && move)
                {
                    target.data.mouse.lLastX += input->data.mouse.lLastX;
                    target.data.mouse.lLastY += input->data.mouse.lLastY;
                }
                else if (later && move && IsPlainMove(*later) && later->header.hDevice == input->header.hDevice)
                {
                    later->data.mouse.lLastX += input->data.mouse.lLastX;
                    later->data.mouse.lLastY += input->data.mouse.lLastY;
                }
                else
                {
                    if (later)
                        Repost(*later);
                    later = *input;
                }
            }
        }
        if (later)
            Repost(*later);
    }

    BOOL CALLBACK FindInputWindow(HWND hwnd, LPARAM)
    {
        if (GetWindow(hwnd, GW_OWNER) != nullptr || !IsWindowVisible(hwnd))
            return TRUE;
        InputWindow = hwnd;
        return FALSE;
    }

    UINT WINAPI GetRawInputDataProxy(HRAWINPUT hRawInput, UINT uiCommand, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader)
    {
        if (auto pending = FindPending(hRawInput))
        {
            const UINT size = uiCommand == RID_HEADER ? sizeof(RAWINPUTHEADER) : pending->input.header.dwSize;
            if (!pData)
            {
                *pcbSize = size;
                return 0;
            }
            if (*pcbSize < size)
                return UINT(-1);
            std::memcpy(pData, &pending->input, size);
            if (uiCommand == RID_INPUT)
            {
#ifdef ASI_OVERLAY
                StoryDebug::Mouse(*static_cast<RAWINPUT*>(pData));
#endif
                pending->used = false;
            }
            return size;
        }

        const UINT result = GetRawInputDataHook.stdcall<UINT>(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
        if (uiCommand != RID_INPUT || !pData || result == UINT(-1) || result < sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE))
            return result;

        // A message read twice (an overlay reading it before the game) gives the same movement both times
        static thread_local HRAWINPUT lastHandle = nullptr;
        static thread_local RAWINPUT lastInput{};
        auto& input = *static_cast<RAWINPUT*>(pData);
        if (hRawInput == lastHandle && IsPlainMove(input))
        {
            input.data.mouse.lLastX = lastInput.data.mouse.lLastX;
            input.data.mouse.lLastY = lastInput.data.mouse.lLastY;
#ifdef ASI_OVERLAY
            StoryDebug::Mouse(input, true);
#endif
            return result;
        }

        if (!InputWindow)
            EnumThreadWindows(GetCurrentThreadId(), FindInputWindow, 0);
        if (InputWindow && IsPlainMove(input))
        {
            TakeQueuedMovement(input);
            lastHandle = hRawInput;
            lastInput = input;
        }
#ifdef ASI_OVERLAY
        StoryDebug::Mouse(input);
#endif
        return result;
    }
}

class Input
{
public:
    Input()
    {
        FusionFix::onInitEvent() += []()
        {
            auto user32 = GetModuleHandleW(L"user32.dll");
            SetWindowsHookExAHook = safetyhook::create_inline(GetProcAddress(user32, "SetWindowsHookExA"), SetWindowsHookExAProxy);
            SetWindowsHookExWHook = safetyhook::create_inline(GetProcAddress(user32, "SetWindowsHookExW"), SetWindowsHookExWProxy);
            UnhookWindowsHookExHook = safetyhook::create_inline(GetProcAddress(user32, "UnhookWindowsHookEx"), UnhookWindowsHookExProxy);
            GetRawInputDataHook = safetyhook::create_inline(GetProcAddress(user32, "GetRawInputData"), GetRawInputDataProxy);
        };
    }
} Input;
