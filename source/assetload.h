#pragma once

#include <cstdint>

// Watches the moment an asset is placed into a store slot.
//
// Milestone one of the file provider planned in docs/ideas.md, and deliberately
// the smallest piece of it: be present when the game turns bytes into an asset,
// and confirm the one asset whose right and wrong states are both known -- the
// sack clip -- is seen arriving. Nothing is substituted and nothing is written.
//
// The place is ClipStore's vtable slot 10, `+0x2BAB380`:
//
//     void ClipStore_slot10(store, slot, resource) {
//         out = 0;
//         FUN_7ff76c593c28(&out, resource, 1);
//     }
//
// Slot 10 is a bare `ret` in the base class and filled in by every store, which
// is what makes it the per-type "place this resource" hook -- and it is where a
// mod loader was measured hooking on 2026-08-29.
//
// The detour itself only copies into a ring. A previous hook in this project
// wrote to the log from inside a detour and took the game with it, and a second
// one truncated a register by declaring an argument too narrow. Both mistakes
// are avoided here on purpose rather than by luck.
//
// Compiles to nothing without RDR2FF_PROBES.
namespace assetload {

void init(std::uintptr_t module_base);

}  // namespace assetload
