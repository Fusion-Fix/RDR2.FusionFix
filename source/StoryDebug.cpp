#include <common.hxx>
#ifdef ASI_OVERLAY
#include <Xinput.h>
#include <commctrl.h>
#include <overlay/OverlayD3D12.hpp>
#include <overlay/DebugPage.hpp>
#include <overlay/OverlayVulkan.hpp>
#include "StoryDebug.hpp"
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "comctl32.lib")

import common;

namespace StoryDebug
{
    using Flight = asi_debug::FreeCamera;
    using Vec = asi_debug::Vector;
    asi_overlay::D3D12Overlay overlay;
    asi_overlay::VulkanOverlay vulkan;
    std::atomic<asi_overlay::Overlay*> current{ &overlay };
    HMODULE host{};
    std::atomic<HWND> window{};
    std::atomic<bool> story{}, playing{};
    std::atomic<ULONGLONG> lastFrame{};
    std::atomic<int> cap{ -1 }, configuredCap{};
    std::recursive_mutex renderMutex;
    IDXGISwapChain* selected{};
    IUnknown* selectedQueue{};
    SafetyHookInline create, createHwnd, present, resize;
    thread_local float viewFov{};

    namespace Script { void Reset(); }

    void StartStory() { story = true; }

    void EndStory()
    {
        story = false;
        Script::Reset();
        playing = false;
        Flight::Set(false);
        cap = -1;
        current.load()->SetOpen(false);
    }

    int Limit(int configured)
    {
        configuredCap = configured;
        int value = cap.load();
        return playing && value >= 0 ? value : configured;
    }

    bool Blocked() { return playing && (Flight::BlocksGameInput() || current.load()->BlocksInput()); }

    void Mouse(RAWINPUT& input, bool repeated)
    {
        if (input.header.dwType != RIM_TYPEMOUSE || !playing) return;
        auto& m = input.data.mouse;
        if (!repeated && !current.load()->IsOpen() && Flight::Active() && !(m.usFlags & MOUSE_MOVE_ABSOLUTE))
            Flight::AddMouse(m.lLastX, m.lLastY);
        if (Blocked()) m = {};
    }

    void View(SafetyHookContext& ctx, bool cinematic)
    {
        viewFov = 0;
        if (!playing || !window || cinematic)
        {
            if (Flight::Active()) Flight::Set(false);
            return;
        }
        struct Row { Vec xyz; float w; };
        static_assert(sizeof(Row) == 16);
        auto rows = reinterpret_cast<Row*>(ctx.rdx);
        auto eye = rows[3].xyz;
        auto forward = rows[2].xyz * -1.0f;
        Vec up{ 0, 0, 1 };
        float fov = *reinterpret_cast<float*>(ctx.rdi + 0x60);
        using Clock = std::chrono::steady_clock;
        static thread_local auto previous = Clock::now();
        auto now = Clock::now();
        auto elapsed = std::chrono::duration<float>(now - previous).count();
        previous = now;
        static thread_local bool wasFlying = false;
        bool flying = Flight::Update(current.load()->IsOpen() ? 0.0f : elapsed, eye, forward, up, &fov);
        if (flying)
        {
            rows[0].xyz = forward.Cross(up).Normalized();
            rows[1].xyz = up;
            rows[2].xyz = forward * -1.0f;
            rows[3].xyz = eye;
            viewFov = fov;
        }
        // The game's previous view follows the rider even when the free camera stops.
        if (flying || wasFlying) ctx.r8 = ctx.rdx;
        wasFlying = flying;
    }

    void Perspective(SafetyHookContext& ctx)
    {
        if (viewFov > 0) ctx.xmm1.f32[0] = viewFov;
        viewFov = 0;
    }

    // The window and presentation threads differ. Deliver key pairs together with
    // the frame so a busy renderer cannot drop a release and leave a key repeating.
    struct KeyMessage
    {
        UINT message;
        WPARAM key;
        LPARAM data;
    };
    std::mutex keyMutex;
    std::vector<KeyMessage> queuedKeys;

    void DeliverKeys()
    {
        std::vector<KeyMessage> keys;
        {
            std::lock_guard lock(keyMutex);
            keys.swap(queuedKeys);
        }
        auto renderer = current.load();
        for (auto& key : keys)
        {
            LRESULT result{};
            if (renderer->IsOpen()) renderer->Message(window, key.message, key.key, key.data, result);
        }
    }

    LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR)
    {
        if (msg == WM_NCDESTROY)
        {
            RemoveWindowSubclass(hwnd, Proc, id);
            if (window == hwnd)
            {
                window = nullptr;
                Flight::Set(false);
            }
        }
        // A game that ignores background raw input may never read the report.
        // Our input hook consumes and zeros relative motion while flight owns it.
        if (playing && hwnd == window && msg == WM_INPUT && Flight::BlocksGameInput() && !current.load()->IsOpen())
            Flight::Message(msg, wp, lp);
        if (playing && hwnd == window && msg != WM_INPUT)
        {
            LRESULT result{};
            if (msg == WM_KEYUP || msg == WM_SYSKEYUP) Flight::Message(msg, wp, lp);
            if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST && current.load()->IsOpen())
            {
                {
                    std::lock_guard lock(keyMutex);
                    if (queuedKeys.size() < 512) queuedKeys.push_back({ msg, wp, lp });
                }
                if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && (wp == VK_CONTROL || wp == VK_LCONTROL || wp == VK_RCONTROL))
                    return DefSubclassProc(hwnd, msg, wp, lp);
                return 0;
            }
            if (current.load()->Message(hwnd, msg, wp, lp, result)) return result;
            if (Flight::Message(msg, wp, lp)) return 0;
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    std::atomic<HHOOK> pendingAttach{};

    // Install the subclass on the window's thread.
    LRESULT CALLBACK Attach(int code, WPARAM wp, LPARAM lp)
    {
        if (code >= 0)
        {
            auto hwnd = reinterpret_cast<CWPSTRUCT*>(lp)->hwnd;
            if (hwnd == window && SetWindowSubclass(hwnd, Proc, 1, 0))
                if (auto hook = pendingAttach.exchange(nullptr)) UnhookWindowsHookEx(hook);
        }
        return CallNextHookEx(nullptr, code, wp, lp);
    }

    bool LiveFrame()
    {
        if (playing && GetTickCount64() - lastFrame.load() > 3000)
        {
            playing = false;
            Script::Reset();
            Flight::Set(false);
            current.load()->SetOpen(false);
        }
        DeliverKeys();
        return playing;
    }

    bool IsGameChain(IDXGISwapChain* chain)
    {
        if (chain == selected) return true;
        if (!selectedQueue || !window) return false;
        DXGI_SWAP_CHAIN_DESC desc{};
        if (FAILED(chain->GetDesc(&desc)) || desc.OutputWindow != window) return false;
        ID3D12Device* device{};
        if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))) return false;
        ID3D12Device* owner{};
        ID3D12CommandQueue* queue{};
        if (SUCCEEDED(selectedQueue->QueryInterface(IID_PPV_ARGS(&queue))))
        {
            queue->GetDevice(IID_PPV_ARGS(&owner));
            queue->Release();
        }
        bool match = owner == device;
        if (owner) owner->Release();
        device->Release();
        return match;
    }

    HRESULT WINAPI Present(IDXGISwapChain* chain, UINT sync, UINT flags)
    {
        if (!(flags & DXGI_PRESENT_TEST))
        {
            std::lock_guard lock(renderMutex);
            if (current == &overlay && IsGameChain(chain))
            {
                if (LiveFrame())
                    overlay.Present(chain, host);
                else if (overlay.IsOpen())
                    overlay.SetOpen(false);
            }
        }
        return present.call<HRESULT>(chain, sync, flags);
    }

    HRESULT WINAPI Resize(IDXGISwapChain* chain, UINT count, UINT w, UINT h, DXGI_FORMAT format, UINT flags)
    {
        {
            std::lock_guard lock(renderMutex);
            if (selectedQueue && IsGameChain(chain))
            {
                overlay.ShutdownRenderer();
                overlay.SetQueue(selectedQueue);
            }
        }
        return resize.call<HRESULT>(chain, count, w, h, format, flags);
    }

    void Bind(HWND hwnd, asi_overlay::Overlay* renderer)
    {
        DWORD pid{};
        DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
        if (!thread || pid != GetCurrentProcessId()) return;
        current = renderer;
        window = hwnd;
        Flight::window = hwnd;
        if (auto old = pendingAttach.exchange(nullptr)) UnhookWindowsHookEx(old);
        if (thread == GetCurrentThreadId())
            SetWindowSubclass(hwnd, Proc, 1, 0);
        else if (auto hook = SetWindowsHookExW(WH_CALLWNDPROC, Attach, nullptr, thread))
        {
            // The window thread can still be waiting for renderer creation.
            pendingAttach = hook;
            PostMessageW(hwnd, WM_NULL, 0, 0);
        }
    }

    void Track(IUnknown* device, IDXGISwapChain* chain, HWND hwnd)
    {
        DWORD pid{};
        DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
        if (!thread || pid != GetCurrentProcessId()) return;
        {
            std::lock_guard lock(renderMutex);
            if (!overlay.SetQueue(device)) return;
            auto methods = *reinterpret_cast<void***>(chain);
            if (!present) present = safetyhook::create_inline(methods[8], Present);
            if (!resize) resize = safetyhook::create_inline(methods[13], Resize);
            device->AddRef();
            if (selectedQueue) selectedQueue->Release();
            selectedQueue = device;
            selected = chain;
        }
        Bind(hwnd, &overlay);
    }

    HRESULT WINAPI Create(IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** out)
    {
        auto result = create.call<HRESULT>(factory, device, desc, out);
        if (SUCCEEDED(result)) Track(device, *out, desc->OutputWindow);
        return result;
    }

    HRESULT WINAPI CreateHwnd(IDXGIFactory2* factory, IUnknown* device, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full, IDXGIOutput* output, IDXGISwapChain1** out)
    {
        auto result = createHwnd.call<HRESULT>(factory, device, hwnd, desc, full, output, out);
        if (SUCCEEDED(result)) Track(device, *out, hwnd);
        return result;
    }

    decltype(&GetAsyncKeyState) asyncKey = GetAsyncKeyState;
    decltype(&GetKeyState) key = GetKeyState;
    decltype(&GetKeyboardState) keys = GetKeyboardState;
    decltype(&XInputGetState) pad{};
    SHORT WINAPI AsyncKey(int k) { return Blocked() ? 0 : asyncKey(k); }
    SHORT WINAPI Key(int k) { return Blocked() ? 0 : key(k); }
    BOOL WINAPI Keys(PBYTE data)
    {
        auto result = keys(data);
        if (result && Blocked()) memset(data, 0, 256);
        return result;
    }
    DWORD WINAPI Pad(DWORD index, XINPUT_STATE* state)
    {
        auto result = pad(index, state);
        if (result == ERROR_SUCCESS && state && Blocked()) state->Gamepad = {};
        return result;
    }

}

#include "StoryVulkan.hpp"
#include "StoryScript.hpp"

namespace StoryDebug
{
    void Init()
    {
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&Init), &host);
        Flight::UseOwnMouse();
        Script::Init();
        vk::install();
        asi_overlay::Overlay::AddPage("Debug", "Debug menu", [](asi_overlay::OverlayUI& ui)
        {
            Script::Draw(ui);
            if (ui.Section("Frame pacing"))
            {
                int value = cap.load();
                if (value < 0) value = configuredCap.load();
                float fps = value > 0 ? float(value) : 60.0f;
                std::string shown = value < 0 ? "Display refresh rate" : value == 0 ? "Off" : std::to_string(value) + " FPS";
                if (ui.Slider("FPS limit", fps, 30, 1000, 1, shown)) cap = int(fps);
                if (ui.Button("Frame limit", nullptr, "Disable")) cap = 0;
                if (ui.Button("Configured limit", nullptr, "Restore")) cap = -1;
            }
        }, -100);
        IDXGIFactory2* factory{};
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        {
            auto methods = *reinterpret_cast<void***>(factory);
            create = safetyhook::create_inline(methods[10], Create);
            createHwnd = safetyhook::create_inline(methods[15], CreateHwnd);
            factory->Release();
        }
        auto game = GetModuleHandleW(nullptr);
        auto user = IATHook::Replace(game, "user32.dll", std::forward_as_tuple("GetAsyncKeyState", AsyncKey),
            std::forward_as_tuple("GetKeyState", Key), std::forward_as_tuple("GetKeyboardState", Keys));
        if (user.contains("GetAsyncKeyState")) asyncKey = reinterpret_cast<decltype(asyncKey)>(user.at("GetAsyncKeyState").get());
        if (user.contains("GetKeyState")) key = reinterpret_cast<decltype(key)>(user.at("GetKeyState").get());
        if (user.contains("GetKeyboardState")) keys = reinterpret_cast<decltype(keys)>(user.at("GetKeyboardState").get());
        for (auto dll : { "xinput1_3.dll", "xinput1_4.dll", "xinput9_1_0.dll" })
        {
            auto input = IATHook::Replace(game, dll, std::forward_as_tuple("XInputGetState", Pad));
            if (input.contains("XInputGetState"))
            {
                pad = reinterpret_cast<decltype(pad)>(input.at("XInputGetState").get());
                break;
            }
        }
    }

    struct Adapter
    {
        Adapter()
        {
            FusionFix::onInitEvent() += Init;
            FusionFix::onGameProcessEvent() += []
            {
                auto now = GetTickCount64();
                if (now - lastFrame.exchange(now) > 3000)
                {
                    Script::Reset();
                    Flight::Set(false);
                }
                playing = story.load() && window.load() && !Script::NetworkIsGameInProgress();
                Script::gameThread = GetCurrentThreadId();
                Script::due = playing.load();
            };
            FusionFix::onShutdownEvent() += []
            {
                std::lock_guard lock(renderMutex);
                if (auto hook = pendingAttach.exchange(nullptr)) UnhookWindowsHookEx(hook);
                vulkan.ShutdownRenderer();
                overlay.ShutdownRenderer();
                if (selectedQueue) selectedQueue->Release();
                selectedQueue = nullptr;
                selected = nullptr;
            };
        }
    } adapter;
}
#endif
