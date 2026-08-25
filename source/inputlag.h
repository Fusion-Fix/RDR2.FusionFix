#pragma once

// Watches who installs Windows keyboard hooks, and of which kind.
//
// Tabbing out of RDR2 makes typing lag everywhere, not just in the game. That
// is the signature of a low-level keyboard hook: Windows runs `WH_KEYBOARD_LL`
// synchronously in the installing process, so if that process is slow to answer
// -- and a backgrounded game is throttled by design -- every keystroke in every
// application waits for it, up to `LowLevelHooksTimeout`.
//
// RDR2.exe imports SetWindowsHookExA, UnhookWindowsHookEx and CallNextHookEx
// while doing its actual input through RawInput, so the hook is there for
// something else. The community workaround -- run the benchmark once and the lag
// goes away for the session -- fits: once the world has loaded, the message pump
// answers in time.
//
// Measured on 2026-08-23: RDR2.exe installs it a second into startup with
// thread 0 -- global -- and never removes it. The circulating workaround of
// running the benchmark unhooks nothing, which is why it does not help.
//
// So the hook is declined, and the game handed a handle that looks fine.
// Tested: the lag is gone and menus, text entry, alt-tab and the overlay all
// behave. Not a setting -- system-wide input lag is a defect.
//
// No game addresses are involved: this hooks a Windows API, so unlike the rest
// of this plugin it is not tied to one build of the game.
namespace inputlag {

void init();

}  // namespace inputlag
