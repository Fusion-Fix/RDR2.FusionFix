#pragma once

#include <cstdint>

// How big is the game's main heap, and when can we still change it?
//
// Reads only. Nothing here writes anything, and the reason is timing rather
// than caution: the game reads this size once at startup, so a patch that lands
// after that has no effect at all, and this plugin's worker waits up to two
// minutes for Arxan to decrypt before it can find anything. `HeapAdjusterRDR2`
// patches from DllMain and reportedly works, which implies the bytes are
// readable that early -- implied, never measured here.
//
// So this measures it, in the only way that settles it: scan at the earliest
// moment we exist, scan again once the rest of the plugin is up, and print both.
//
//   found early, right value   -- the patch is fifteen lines and belongs at that
//                                 moment
//   found late only            -- Arxan has it encrypted at load and the whole
//                                 idea needs a different foothold, which is
//                                 worth knowing before writing the fifteen lines
//                                 rather than after
//
// The immediate doubles as a check on the signature: 692 MiB is the reported
// vanilla figure for 1.0.1491.50. Anything else means the match is not this
// instruction, and then no number from it means anything.
namespace heappool {

// From InitializeASI, before the worker thread exists and before the log is
// open. Records what it finds; says nothing.
void probe_early();

// From the worker, once the log is open: prints what probe_early recorded.
void report_early();

// From the worker, after the scan loop has found the letterbox anchor -- which
// is this plugin's proof that Arxan has decrypted. Scans again and prints the
// comparison.
void probe_late();

}  // namespace heappool
