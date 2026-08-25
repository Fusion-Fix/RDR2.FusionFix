#pragma once

#include <cstdint>

// Declines a data file that a DLC pack would otherwise switch on.
//
// A pack ships every file in its content.xml as `disabled=true` and a change set
// enables them again through `filesToEnable`. Taking one name off that list is
// therefore not denying the game a resource -- it leaves that file in the state
// the pack's own data declares by default, and the base game's copy stays
// authoritative because nothing overlays it.
//
// The hook sits at the one place every filename passes through: the function
// that resolves `%PLATFORM%` in a freshly parsed content.xml, after parsing and
// before anything acts on it. See docs/research/README.md.
//
// First use is the sack carry animation, which dlc_content_extra replaces with a
// version that behaves badly while a sack is being carried.
namespace datafiles {

// No setting guards this. A carry animation that misbehaves is a defect, not a
// preference, and the fix restores what the base game already ships.
void init(std::uintptr_t module_base, bool enabled);

}  // namespace datafiles
