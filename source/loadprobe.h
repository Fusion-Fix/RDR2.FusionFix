#pragma once

#include <cstdint>

// What does an asset load actually get handed?
//
// The end of a long evening's reasoning, turned into numbers. `+0x2BAB690` is a
// store's load method -- one class's virtual, not a shared function -- and it is
// one of the two Lenny's Mod Loader was measured hooking for its `stream` folder.
// Decompiled it reads:
//
//     load(store, slot, request)
//         desc   = build_from(*request, ...)
//         deserialise(reader, desc)
//         build_asset(store + 0x6C0, ..., &result)
//         register(..., *(int *)(store + 8) + slot, &result)
//
// and `*request` turns out to be a page list rather than a filename: two byte
// counters at `+0x00` and `+0x01`, then records of `0x18` bytes from `+0x10`,
// each holding two pointers and a 56-bit field.
//
// So supplying a file here means writing into buffers the game has already
// allocated, in a layout it has already computed. That is more work than naming
// a file and considerably less than the archive route, which needed a compressor,
// a key id, an extension id and a page-flag qword to all be right at once and
// produced two crashes tonight when they were not.
//
// **The difference is not effort, it is that this one can be read.** Those
// numbers are in the request at runtime. This prints them.
//
// Reads only, and nothing is logged from inside the detour -- the ring and drain
// pattern the rest of this project uses, for the reason deviceprobe found out the
// hard way.
//
// Compiles to nothing without RDR2FF_PROBES.
namespace loadprobe {

void init(std::uintptr_t module_base);

}  // namespace loadprobe
