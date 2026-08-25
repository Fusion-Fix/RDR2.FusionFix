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
// This changes nothing. It records which hooks are installed, of what type, and
// from where, so that refusing one can be a decision rather than a guess.
//
// No game addresses are involved: this hooks a Windows API, so it holds on any
// build of the game.
namespace inputprobe {

void init();

}  // namespace inputprobe
