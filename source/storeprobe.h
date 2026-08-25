#pragma once

#include <cstdint>

// Reads ClipStore's name table without calling into the game.
//
// The store answers one question -- joaat hash to slot index -- through a
// chained hash map at `+0x78`/`+0x80`/`+0x88`, and vtable slot 5 at `+0x14A6EC`
// is the only implementation of it, shared by every asset store. That makes it
// the choke point a closed redirect would hook. Before hooking anything, two
// things have to be true, and this answers both:
//
//   does a clip dictionary's name hash the way we think it does
//   does a DLC archive get its own slot, or does it overwrite the base game's
//
// The second one decides everything. Two slots for one name means the redirect
// is a returned integer. One slot means the archives already collided before
// the lookup ever runs, and the work moves down to the streaming table entry
// that carries the file binding.
//
// Walks the map itself rather than calling the game's lookup: a read of four
// pointers cannot re-enter, and the answer needs the whole chain anyway, not
// just its winner.
//
// Compiles to nothing without RDR2FF_PROBES. Reads only.
namespace storeprobe {

void init(std::uintptr_t module_base, bool redirects_active);

}  // namespace storeprobe
