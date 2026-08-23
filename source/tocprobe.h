#pragma once

#include <cstdint>

// Looks for a mounted archive's name table in memory.
//
// RDR2's archives are RPF8 -- magic `8FPR` -- and their table of contents is
// encrypted on disk, so it exists in readable form only once the archive has
// been mounted. If one entry of that table could be hidden, a lookup would fall
// through to the copy in the archive below, which is the whole question behind
// the timer bug: `update_4.rpf` overrides one widget definition out of many, and
// only that one wants undoing.
//
// This finds the table and reports what sits around it. It changes nothing.
//
// The first attempt at a memory hunt in this project scanned every committed
// region for four strings and never finished a round. This one looks for one
// short name, skips anything that cannot be a heap allocation, and says how far
// it got -- so a failure is a measurement rather than a silence.
namespace tocprobe {

void run(unsigned int delay_ms);

}  // namespace tocprobe
