#pragma once

#include <cstdint>

// Does the game accept an archive we built ourselves?
//
// That is the last question between this project and a file provider, and it is
// one line in a log rather than a week of reading obfuscated code. `ParseHeader`
// returns 1 or 0 and we can watch it do so.
//
// Two runs, one build, and nothing to rebuild in between.
//
// **Run one, and it is free.** Hooks the four file-device entry points that take
// a path -- `OpenBulk`, `GetFileSize`, `GetFileTime`, `GetAttributes` -- and logs
// every distinct path the game asks for, plus every `ParseHeader` call with the
// archive's key id, entry count and verdict. Reads only. That alone is a map of
// what the game opens and in what order, which nothing here has ever recorded.
//
// **Run two, when a marker file says so.** Drop `substitute.txt` next to the log
// with one line naming a path. The plugin writes a one-entry RPF8 of its own
// next to the log and answers that path with it. Then `ParseHeader` says whether
// a hand-built, unsigned, unencrypted archive is accepted:
//
//     fileprobe: ParseHeader("<ours>") key 0x00FF, 1 entry -> 1     accepted
//     fileprobe: ParseHeader("<ours>") key 0x00FF, 1 entry -> 0     refused
//
// Either answer is worth the run. Accepted means the signature is not enforced
// at mount and the format is right; refused means it is enforced, and the whole
// direction is closed before anyone writes a loader against it.
//
// The signatures for the four device functions come from RageOpenRDR2
// (Chiheb-Bacha, GPL-3, the same licence as this). They were checked against
// this build's own image before being used -- each matches exactly once -- and
// they are descriptions of the game's bytes rather than that project's code. The
// finding is credited in docs/research/README.md.
//
// Compiles to nothing without RDR2FF_PROBES.
namespace fileprobe {

void init(std::uintptr_t module_base);

}  // namespace fileprobe
