module;

#include <common.hxx>
#ifdef ASI_OVERLAY
#include "StoryDebug.hpp"
#endif
#include "FixSettings.hpp"

export module cutscenes;

import common;

// Cutscenes on screens of any shape (MAIN.CutsceneBorders).
//
// The game frames its cutscenes for a 16:9 screen with bars at a wider aspect, usually 2.35:1. On a wider screen it
// renders the scene across the whole screen with the same vertical field of view and then covers it with bars at the
// sides and above and below, so the picture shrinks to the 16:9 width. Here the picture is made as large as the screen
// allows instead: the field of view is narrowed so that the area of the screen the picture fills shows what the
// original 16:9 picture showed, and the bars cover only what's left over.
//
// The same weight that slides the game's bars in and out blends the field of view, so the change follows the bars.
namespace
{
    constexpr float Aspect16x9 = 16.0f / 9.0f;

    enum BorderMode
    {
        BordersOff,
        BordersLetterbox,
        BordersPillarbox,
        BordersBoth,
    };

    // The letterbox state the game updates once a frame, followed by the copy the render thread works from
    namespace Letterbox
    {
        uint8_t* State = nullptr;

        constexpr ptrdiff_t ScriptActive = 0x02;  // uint8_t: a script asked for the bars
        constexpr ptrdiff_t Weight = 0x04;        // float: 0 no bars, 1 bars fully in
        constexpr ptrdiff_t DrawActive = 0x0D;    // uint8_t: the bars are drawn this frame
        constexpr ptrdiff_t TopBar = 0x10;        // float: height of the bar above and below, in screen heights
        constexpr ptrdiff_t SideBar = 0x14;       // float: width of the bar at each side, in screen widths
        constexpr ptrdiff_t SideBarsOn = 0x18;    // uint8_t
        constexpr ptrdiff_t TopBarsOn = 0x19;     // uint8_t
        constexpr ptrdiff_t DrawCopy = 0x20;      // the render thread's copy of the fields above
        constexpr ptrdiff_t SceneAspect = 0x44;   // float: aspect ratio framed by the bars
        constexpr ptrdiff_t ScriptAspect = 0x5C;  // float: the same, while a script asked for the bars

        template<typename T>
        T& Field(uint8_t* base, ptrdiff_t offset)
        {
            return *reinterpret_cast<T*>(base + offset);
        }

        // The aspect ratio the cutscene is framed for, 2.35:1 for most of them
        float FramedAspect()
        {
            float aspect = Field<uint8_t>(State, ScriptActive) ? Field<float>(State, ScriptAspect) : Field<float>(State, SceneAspect);
            return aspect > 0.0f ? aspect : Aspect16x9;
        }
    }

    int32_t* ScreenWidth = nullptr;
    int32_t* ScreenHeight = nullptr;

    float ScreenAspect()
    {
        return float(*ScreenWidth) / float(*ScreenHeight);
    }

    float BarWeight(uint8_t* state)
    {
        return std::clamp(Letterbox::Field<float>(state, Letterbox::Weight), 0.0f, 1.0f);
    }

    // How much the tangent of half the vertical field of view shrinks once the bars are fully in: the picture then fills
    // the largest rectangle of the framed aspect ratio that fits the screen, and shows what the original 16:9 picture
    // showed in it. Neither the bars chosen nor how far they are in changes the framing.
    float FovScale(float screenAspect, float framedAspect)
    {
        return std::min(1.0f, Aspect16x9 / std::min(screenAspect, framedAspect));
    }

    // A screen within 5% of the framed aspect ratio (2.37:1 and 2.39:1 screens for 2.35:1 cutscenes) gets no thin
    // bars: the picture fills it
    bool NearlyFramedAspect(float screenAspect, float framedAspect)
    {
        return std::abs(screenAspect / framedAspect - 1.0f) < 0.05f;
    }

    SafetyHookMid SetPerspectiveHook{};
    SafetyHookInline CopyLetterboxHook{};
    SafetyHookInline DrawMenuBarsHook{};
    SafetyHookInline FitOverlayHook{};

    // The game's viewport update for the main camera, right before the field of view goes into the projection
    void SetPerspective(SafetyHookContext& ctx)
    {
#ifdef ASI_OVERLAY
        StoryDebug::Perspective(ctx);
#endif
        const float weight = BarWeight(Letterbox::State);
        if (weight <= 0.0f)
            return;

        const float scale = 1.0f + (FovScale(ScreenAspect(), Letterbox::FramedAspect()) - 1.0f) * weight;
        if (scale >= 1.0f)
            return;

        constexpr float ToRadians = 3.14159265358979f / 360.0f;
        const float fov = ctx.xmm1.f32[0];
        ctx.xmm1.f32[0] = std::atan(std::tan(fov * ToRadians) * scale) / ToRadians;
    }

    // The game hands the letterbox state to the render thread once a frame. The bars are drawn from that copy, and the
    // passes that keep the picture inside the bars (the opening's photographic filter, subtitles, credits) take their
    // area from it, so the copy gets only the bars the setting asks for, around the largest rectangle of the framed
    // aspect ratio
    void CopyLetterbox()
    {
        CopyLetterboxHook.call();

        uint8_t* copy = Letterbox::State + Letterbox::DrawCopy;
        if (!Letterbox::Field<uint8_t>(copy, Letterbox::DrawActive))
            return;

        const float screenAspect = ScreenAspect();
        const float framedAspect = Letterbox::FramedAspect();
        const int mode = FixSettings().Int("MAIN.CutsceneBorders");

        float top = 0.0f;
        float side = 0.0f;
        if (screenAspect < framedAspect && !NearlyFramedAspect(screenAspect, framedAspect))
            top = (1.0f - screenAspect / framedAspect) * 0.5f;
        else if (screenAspect > framedAspect && !NearlyFramedAspect(screenAspect, framedAspect))
            side = (1.0f - framedAspect / screenAspect) * 0.5f;

        if (mode != BordersLetterbox && mode != BordersBoth)
            top = 0.0f;
        if (mode != BordersPillarbox && mode != BordersBoth)
            side = 0.0f;

        const float weight = BarWeight(copy);
        top *= weight;
        side *= weight;

        Letterbox::Field<float>(copy, Letterbox::TopBar) = top;
        Letterbox::Field<float>(copy, Letterbox::SideBar) = side;
        Letterbox::Field<uint8_t>(copy, Letterbox::TopBarsOn) = top > 0.0f;
        Letterbox::Field<uint8_t>(copy, Letterbox::SideBarsOn) = side > 0.0f;
    }

    // Black bars the game draws at the sides of a screen wider than 16:9 behind the pause menu, shops and the photo
    // mode, over the picture of the game that the menus show at full width
    void DrawMenuBars(void* target, float alpha)
    {
        if (ScreenAspect() > Aspect16x9 + 0.001f)
            return;

        DrawMenuBarsHook.call(target, alpha);
    }

    // Maps a full-screen 16:9 picture (the photo mode filters, screen effects) to the screen as a texture scale and
    // offset, and tells whether the game draws its black side bars over the screen. On a wider screen the game puts the
    // picture in the middle at 16:9, where those bars or the cutscene's bars hide its edges. Where the bars are gone, it
    // keeps its proportions and covers the area between the cutscene's side bars, or the whole screen without them.
    // Anything else, such as the opening's titles, stays at 16:9 as in the original.
    bool FitOverlay(float* scale, float* offset)
    {
        float fittedScale[2] = { scale[0], scale[1] };
        float fittedOffset[2] = { offset[0], offset[1] };
        const bool menuBars = FitOverlayHook.call<bool>(fittedScale, fittedOffset);

        uint8_t* copy = Letterbox::State + Letterbox::DrawCopy;
        const bool cutsceneBars = Letterbox::Field<uint8_t>(copy, Letterbox::DrawActive);
        const float screenAspect = ScreenAspect();
        if (screenAspect <= Aspect16x9 + 0.001f || (!menuBars && !cutsceneBars))
        {
            scale[0] = fittedScale[0];
            scale[1] = fittedScale[1];
            offset[0] = fittedOffset[0];
            offset[1] = fittedOffset[1];
            return menuBars;
        }

        // The side bars the copy for the render thread got in CopyLetterbox
        float side = 0.0f;
        if (cutsceneBars && Letterbox::Field<uint8_t>(copy, Letterbox::SideBarsOn))
            side = Letterbox::Field<float>(copy, Letterbox::SideBar);
        const float pictureAspect = screenAspect * (1.0f - 2.0f * side);

        const float horizontal = screenAspect / pictureAspect;
        const float vertical = Aspect16x9 / pictureAspect;
        scale[0] *= horizontal;
        offset[0] = offset[0] * horizontal + (1.0f - horizontal) * 0.5f;
        scale[1] *= vertical;
        offset[1] = offset[1] * vertical + (1.0f - vertical) * 0.5f;
        return menuBars;
    }
}

class Cutscenes
{
public:
    Cutscenes()
    {
        FusionFix::onInitEvent() += []()
        {
            // The letterbox update: mov byte ptr [state + 0Ch], 0FFh
            auto pattern = hook::pattern("C6 05 ? ? ? ? FF 0F 28 74 24 60");
            auto marker = pattern.get_first<uint8_t>(0);
            Letterbox::State = marker + 7 + *reinterpret_cast<int32_t*>(marker + 2) - 0x0C;

            // The 16:9 fit of full-screen pictures; it reads the screen size first
            pattern = hook::pattern("48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 66 0F 6E 1D ? ? ? ? 41 B0 01 66 0F 6E 05");
            auto fitOverlay = pattern.get_first<uint8_t>(0);
            ScreenWidth = injector::ReadRelativeOffset(fitOverlay + 0x15 + 4).get<int32_t>();
            ScreenHeight = injector::ReadRelativeOffset(fitOverlay + 0x20 + 4).get<int32_t>();

            // The main camera's viewport update: movss xmm1, [frame + 60h] (field of view); call SetPerspective
            pattern = hook::pattern("F3 0F 10 4F 60 F3 0F 11 44 24 ? E8");
            auto setPerspective = pattern.get_first(11);

            // The copy for the render thread: movups xmm0, [state]; ... mov byte ptr [state + 2], 0; ret
            pattern = hook::pattern("0F 10 05 ? ? ? ? 8B 05 ? ? ? ? F2 0F 10 0D ? ? ? ? 0F 11 05 ? ? ? ? 89 05 ? ? ? ? F2 0F 11 0D ? ? ? ? C6 05 ? ? ? ? 00 C3");
            auto copyLetterbox = pattern.get_first();

            pattern = hook::pattern("48 8B C4 48 89 58 08 56 57 41 56 48 81 EC C0 00 00 00 0F 29 70 D8");
            auto drawMenuBars = pattern.get_first();

#ifdef ASI_OVERLAY
            auto matrix = hook::pattern("49 8B CE 4C 8D 44 24 50 4C 0F 45 C6 48 8D 54 24 50 E8 ? ? ? ? E8 ? ? ? ? 48 8D 4D 40");
            static auto view = safetyhook::create_mid(matrix.get_first(17), [](SafetyHookContext& ctx)
            {
                StoryDebug::View(ctx, BarWeight(Letterbox::State) > 0.0f);
            });
#endif
            SetPerspectiveHook = safetyhook::create_mid(setPerspective, SetPerspective);
            CopyLetterboxHook = safetyhook::create_inline(copyLetterbox, CopyLetterbox);
            DrawMenuBarsHook = safetyhook::create_inline(drawMenuBars, DrawMenuBars);
            FitOverlayHook = safetyhook::create_inline(fitOverlay, FitOverlay);
        };
    }
} Cutscenes;
