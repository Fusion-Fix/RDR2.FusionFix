#include <common.hxx>
#include "FixSettings.hpp"

import common;

// The settings description for FusionFixHub and fusionfix.io
ASI_SETTINGS_EXPORT(FixSettings())

void Init()
{
    FusionFix::onInitEvent().executeAll();

    // The game thread's letterbox update runs once a frame while the game is played, in cutscenes and the pause menu
    // too, but not in the main menu or on loading screens
    static auto GameFrameHook = safetyhook::create_mid(hook::pattern("48 8B C4 48 89 58 08 57 48 83 EC 70 0F 29 70 E8 33 FF 40 38").get_first(), [](SafetyHookContext&)
    {
        FusionFix::onGameProcessEvent().executeAll();
    });
}

extern "C"
{
    void __declspec(dllexport) InitializeASI()
    {
        std::call_once(CallbackHandler::flag, []()
        {
            FixSettings();
            asi_settings::LiveLink::Start();
            // The code is unpacked after start: the letterbox update
            CallbackHandler::RegisterCallbackAtGetSystemTimeAsFileTime(Init, hook::pattern("C6 05 ? ? ? ? FF 0F 28 74 24 60"));
        });
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        if (!IsUALPresent()) { InitializeASI(); }
    }
    else if (reason == DLL_PROCESS_DETACH && !lpReserved)
    {
        FusionFix::onShutdownEvent().executeAll();
    }
    return TRUE;
}
