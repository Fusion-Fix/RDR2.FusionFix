#pragma once

#include <windows.h>

// Refuses to run twice in one process.
//
// An ASI loader scans more than one folder -- the game root and `plugins\` --
// and loads whatever .asi it finds in each. Put a copy in both and the whole
// plugin runs twice: two sets of hooks on the same functions, two sets of
// statics, and each instance treating the other's output as a value that still
// needs correcting.
//
// Measured on 2026-08-30, from a log with a copy in each folder. The
// field-of-view correction compounded --
//
//     CUT  w 0.0812  slot 59  in 48.1901 -> 89.1888  ->  104.7532
//
// -- and the two instances filed separate reports for the same cutscene, two
// milliseconds apart, with different counts. From the player's side that is
// jumps at every camera cut and a depth of field that swims, because the focal
// length is derived from the value the two are fighting over.
//
// Nothing in the log said "you have two of these installed". It said the plugin
// was broken. That is the failure this exists to prevent.
namespace instance {

// True if we are the first copy in this process, false if another one got here
// first and this one should do nothing at all.
//
// Race-free: the claim is a mutex named after the process, so two copies
// loading at once still produce exactly one winner. If the claim cannot be made
// at all -- a handle failure, something unforeseen -- the answer is true. A
// guard that switches the plugin off on an unrelated failure would be worse
// than the bug it guards against.
//
// Call before anything else. The loser must not even open the log: it truncates
// on open, so a second copy opening it destroys the first one's record, which is
// exactly what made this take a session to find.
[[nodiscard]] bool claim();

// Names every loaded copy, once, if there is more than one.
//
// Separate from the claim because of when each can know. The winner is loaded
// first and cannot see a copy that has not been loaded yet, so this belongs in
// the worker loop a few seconds in, not at startup. It also works if the claim
// ever fails to hold: the report is by module, not by mutex.
void report_duplicates(HMODULE self);

}  // namespace instance
