#pragma once

#include <cstdint>

// Finds who decides that a DLC data file gets enabled.
//
// The corn sack animation is overridden by dlc_content_extra. Its content.xml
// declares every item `disabled=true` and a change set switches them on again:
//
//   setup2.xml   group INIT_LEVEL_WITH_MAP_UNLOADED
//                  -> change set DLC_CONTENT_EXTRA_ANIM
//   content.xml  DLC_CONTENT_EXTRA_ANIM / filesToEnable
//                  -> dlc_content_extra:/%PLATFORM%/anim/ingame/clip_amb_wander.rpf
//
// So the thing to intercept is one entry of one filesToEnable list, which leaves
// that file in the state the pack's own data declares by default. This module
// does not intercept anything yet -- it finds the code that would have to be.
//
// The method is the one that worked for the letterbox and the boot flow: take
// something the game must read, watch the actual read with a debug register,
// and let the CPU name the reader. No static references to follow, no guessing.
namespace datafiles {

// Looks in the module -- not the heap -- for the literals the content pack code
// compares against, and resolves the `lea` instructions that reach them.
//
// The first version of this scanned every committed region of the process for
// the filename. That was hours of work for the CPU: the game commits gigabytes,
// and two minutes in it had not finished a single round. The module is 85 MB and
// contains the one thing that cannot be hashed away -- the literals the parser
// itself needs.
//
// Runs in rounds on its own thread, because Arxan decrypts as the game goes and
// a literal absent now can be there a minute later.
void hunt(std::uintptr_t module_base, unsigned int duration_ms);

}  // namespace datafiles
