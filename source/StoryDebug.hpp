#pragma once
#ifdef ASI_OVERLAY
namespace StoryDebug
{
    void StartStory();
    void EndStory();
    void Mouse(RAWINPUT& input, bool repeated = false);
    void View(SafetyHookContext& ctx, bool cinematic);
    void Perspective(SafetyHookContext& ctx);
    int Limit(int configured);
}
#endif
