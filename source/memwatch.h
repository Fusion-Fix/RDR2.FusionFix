#pragma once

// Watches the process's memory for the drop that is said to cause town stutter.
//
// The claim doing the rounds: the game periodically dumps 3 to 5 GB of texture
// data and reloads it, costing a second at around 30 fps, worst in Saint Denis.
// The fix that works for people raises one gameconfig value,
// `aiTextureMaxMem_3_Base`, from 2500 to 90000 -- its author tested the tweaks
// one at a time and found the rest redundant, which is better evidence than most
// of what circulates about this game.
//
// What nobody has shown is the drop itself. That part needs no reverse
// engineering at all: sample the working set and say when it falls off a cliff.
// Either the graph has the described shape or it does not.
namespace memwatch {

void init();

}  // namespace memwatch
