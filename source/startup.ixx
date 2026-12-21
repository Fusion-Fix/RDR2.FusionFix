module;

#include <common.hxx>
#ifdef ASI_OVERLAY
#include "StoryDebug.hpp"
#endif
#include "FixSettings.hpp"

export module startup;

import common;

// MAIN.SkipIntro and MAIN.SkipMenu. The startup screens are steps of the game's boot flow, linked to each other by
// paths such as "^.legal_screen" that the flow resolves when it goes on. A different path sends it elsewhere.
namespace
{
    SafetyHookInline ParsePathHook{};

    // Where the logo movie and the legal screen would lead: the profile check right after them
    constexpr const char* AfterLegalScreen = "^.^.^.profile_flow_activity_sentinel.wait_for_profile";

    // The main menu's link into its Story Mode page, and the page's own link that starts Story Mode. A plain name is
    // a child of the step the flow stands on.
    constexpr const char* StoryMenu = "sp_menu";
    constexpr const char* StartStory = "sp_menu.launch_sp";

    // The resolved link the main menu follows: pointed at Story Mode for the first visit only, and back at the menu once
    // Story Mode runs, so that leaving Story Mode leads to the main menu
    void* MenuLink = nullptr;
    bool MenuSkipped = false;

    void ParsePath(void* out, const char* path)
    {
        if (path)
        {
#ifdef ASI_OVERLAY
            if (!std::strcmp(path, StartStory)) StoryDebug::StartStory();
            if (!std::strcmp(path, StoryMenu)) StoryDebug::EndStory();
#endif
            if (FixSettings().Bool("MAIN.SkipIntro") &&
                (!std::strcmp(path, "^.^.legal_screen_activity_sentinel.stinger") || !std::strcmp(path, "^.legal_screen")))
                return ParsePathHook.unsafe_call(out, AfterLegalScreen);

            if (FixSettings().Bool("MAIN.SkipMenu") && !MenuSkipped && !std::strcmp(path, StoryMenu))
            {
#ifdef ASI_OVERLAY
                StoryDebug::StartStory();
#endif
                MenuSkipped = true;
                MenuLink = out;
                return ParsePathHook.unsafe_call(out, StartStory);
            }
        }

        ParsePathHook.unsafe_call(out, path);
    }
}

class Startup
{
public:
    Startup()
    {
        FusionFix::onInitEvent() += []()
        {
#ifndef ASI_OVERLAY
            if (!FixSettings().Bool("MAIN.SkipIntro") && !FixSettings().Bool("MAIN.SkipMenu"))
                return;
#endif

            // The boot flow's path parser: splits a path at its dots and hashes every part
            auto pattern = hook::pattern("48 8B C4 48 89 58 08 48 89 68 18 48 89 70 20 57 41 56 41 57 48 83 EC 60 48 8B EA C6 40 A8 00 4C 8B F9 4C 8B F2 48 83 CB FF");
            ParsePathHook = safetyhook::create_inline(pattern.get_first(), ParsePath);
        };

        FusionFix::onGameProcessEvent() += []()
        {
            if (MenuLink)
            {
                // The flow resolves a link once, when it's first followed, and keeps the parts and their count: a
                // count of zero has it resolve the link again, from its own text
                *reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(MenuLink) + 8) = 0;
                MenuLink = nullptr;
            }
        };
    }
} Startup;
