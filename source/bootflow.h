#pragma once

#include <cstdint>

// Skipping the startup logos and the legal screen.
//
// Both are states in a rage__fwuiFlowBlock, the UI state machine the game boots
// through. The mods that skip them replace boot_launcher_flow.ymt on disk,
// which puts files in the game folder and, by their own description, disables
// Red Dead Online. This does the same edit at runtime and touches nothing.
//
// The lever is the function that turns a link's target path into a
// destination. It takes the path as a string argument -- "^.legal_screen" and
// friends -- so a hook can simply hand it a different one. No file, no bytes
// patched into anyone's data, no length limit, and no race: the path is parsed
// when the link is followed, long after the hook is in place.
//
// How that function was found, and the dozen approaches that failed first, are
// in docs/research/README.md. The short version: Ghidra would not give it up,
// and a read watchpoint on the path string named it in one run.
namespace bootflow {

// Installs the hook. Does nothing unless skipping is on.
//
// `log_paths` additionally records every path the flow resolves, which is the
// only way to see the boot's real structure -- the .ymt in the game files
// describes a boot with one level fewer than the one that runs.
void init(std::uintptr_t module_base, bool skip_intro, bool skip_main_menu, bool log_paths);

}  // namespace bootflow
