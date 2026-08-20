#pragma once

#include <cstdint>

// Reading the boot UI flow at its own addresses.
//
// The memory scans failed because they searched; this does not. Ghidra gave the
// chain: a static global holds the flow manager, its map at +0x10 is keyed by
// the name hash, a flow's state stack comes from vtable[+8], and every state
// node carries its id hash at +0x08. All of that is walked here by address.
//
// Read-only. Nothing is patched and nothing is written into the game. The point
// is to learn where a node keeps its links, which is the one thing still
// missing before the legal screen could be skipped the way the .ymt mods do.
namespace bootflow {

// Resolves the offsets against the module. Does nothing unless enabled.
void init(std::uintptr_t module_base, bool enabled);

// Called from the worker loop. Polls the game's own "is boot_flow on
// legal_screen" predicate and dumps the flow once, the first time it says yes.
void tick();

// Skip the legal screen by redirecting the stinger's to_legal link, which is
// the single edit the .ymt mods make -- done in memory, so no game file is
// touched. Must be set before init().
void set_skip_intro(bool on);

}  // namespace bootflow
