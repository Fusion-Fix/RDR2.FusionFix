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

// Raise the game's main heap to `megabytes`, or leave it alone at 0.
//
// Measured on 2026-08-30: the instruction is readable at load, so this can be
// done from the moment the plugin exists. It runs from the worker all the same,
// immediately after the ini is read -- about ten milliseconds later, which is
// still during process initialisation and long before the game's own startup
// reaches an allocation. Moving the ini read into DllMain to save those ten
// milliseconds would put file I/O under the loader lock for anyone not using
// Ultimate ASI Loader, which is a worse trade than it looks.
//
// Refuses unless everything matches: exactly one hit, the immediate still the
// vanilla 692 MiB, the request inside 692..4096. An immediate that is not 692
// means either another mod got there first or this is not the build the
// signature was made for, and in both cases the right move is to write nothing
// and say why.
//
// Reads back after writing. Arxan tolerates our detours elsewhere, but nothing
// here has patched an immediate in place before, so the verification is not
// ceremony.
void apply(int megabytes);

// From the worker, once the log is open: what apply() did, and why.
void report();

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
