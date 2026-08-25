#pragma once

#include <cstdint>

// Reads a mounted archive's table of contents by asking the archive.
//
// This is the first thing in the plugin that *calls* the engine. Everything else
// either reads memory or hooks a function and lets the game call itself, and the
// difference is worth stating plainly: a hook runs on the game's own thread with
// the game's own arguments, while this runs on ours with arguments we invented.
//
// What it needs is one number. `cs_micahbell_ms1_hair_000` belongs to
// `dlc_patchPack001` today; before that patch pack it came from a base archive,
// and a rebind would have to name the entry index it had there. That index is a
// position in the archive's table of contents, and `+0x2A0` on a packfile turns
// a position into a name. There is no way to read it without asking.
//
// The safeguards, in the order they run:
//
//   the game version is the one these offsets were measured on
//   the image array and the object in it are readable
//   the object's vtable pointer lands inside RDR2.exe
//   `+0x1D8` returns the image id we looked the object up under
//
// That last one is the real gate. It calls the cheapest virtual first and checks
// the answer against something already known, so a wrong object or a wrong
// calling convention shows up as a mismatched integer instead of as a crash
// inside a loop of thousands of calls.
//
// Compiles to nothing without RDR2FF_PROBES. Names only -- nothing is written.
namespace toc {

void init(std::uintptr_t module_base);

}  // namespace toc
