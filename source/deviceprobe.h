#pragma once

#include <cstdint>

// Watches RAGE's path-to-device resolution.
//
// `fiDevice::GetDevice` at module +0x25ADDD4 decides where a file comes from.
// A redirect would hook exactly here, so before anything is built this answers
// the three questions that decide whether it can be:
//
//   how hot is the path -- how many calls, and how fast
//   does `data/ui/widgets` come through it at all
//   is the path buffer writable, and how long is the path
//
// The last one matters because `GetDevice` takes `char*`, not `const char*`. If
// the callers hand it writable storage, a hook can rewrite the path to a real
// file and let the game resolve it with its own local device -- and then none
// of the 43-slot interface has to be implemented.
//
// Compiles to nothing without RDR2FF_RESEARCH_TOOLS. Watches only.
namespace deviceprobe {

void init(std::uintptr_t module_base);

}  // namespace deviceprobe
