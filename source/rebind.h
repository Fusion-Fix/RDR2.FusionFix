#pragma once

#include <cstdint>

// Puts an overridden asset back on the archive its neighbours came from.
//
// An archive registers a contiguous block of slots, its file index climbing in
// step with the slot number. When a later archive replaces one asset, it rewrites
// that slot's binding in place, leaving a gap in the run:
//
//     slot 9583   083D:0DB
//     slot 9584   0E47:000   <- the patch archive, at its own index zero
//     slot 9585   083D:0DD
//
// The original binding is not stored anywhere, but the two neighbours state it
// exactly: `083D:0DC`. Writing that one `u32` back undoes the override without
// touching a path, a pack list, or a mount.
//
// This is the same outcome the data-file rewrite in `datafiles.cpp` achieves at
// mount time, reached from the other end. It exists to be compared against that,
// not yet to replace it: the shipped fix is proven and this is not.
//
// Compiles to nothing without RDR2FF_PROBES.
namespace rebind {

void init(std::uintptr_t module_base);

}  // namespace rebind
