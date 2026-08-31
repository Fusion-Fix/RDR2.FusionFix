#pragma once

#include <cstdint>
#include <vector>

// The countdown timer's placeholder, delivered as a file.
//
// Entry 8 in docs/ideas.md, and the first fix in this project that supplies data
// rather than pointing at data the game already has. That is a deliberate change
// of character, decided rather than arrived at.
//
// **Why a file is necessary here**, when the sack and Micah's cloth each needed
// only one line:
//
//   - The device layer never sees the asset. Across a full session the four file
//     entry points saw `.rpf`, `.xml`, `.meta`, `.bin`, `.fxdb` and one `.PNG`,
//     and not a single `.ymt`. A path redirect cannot reach it.
//   - There is no base copy to point back at. Both `widgets.rpf` are parsed, but
//     only the update's takes an image id, so the sack's mechanism has no target.
//   - The text is not in the parsed widget. Following the asset's own pointers
//     found `timerMessageString` and `isTimerMessageLow` but neither
//     `TXT_Message` nor the placeholder: binding paths survive parsing because
//     they are looked up by name, literal text does not.
//
// **What is supplied.** The game's own `core/countdown_timer.ymt` with one text
// value shortened. The file is RBF0, a sequential binary XML with interned name
// indices, no offsets and no total length in its header, so the edit is exactly:
//
//     FD FF 08 00 00 00 "Message\0"   ->   FD FF 01 00 00 00 "\0"
//
// The element and both its bindings stay, so a Blood Money mission that does
// supply a message still gets its label. Only the design-time placeholder goes.
//
// **Nothing is shipped in this repository.** The file is read from `update\`
// beside the plugin. Whether it is ever distributed is a separate decision from
// whether the mechanism works.
namespace timerfix {

// The bytes to put in the archive, and the name to file them under. False when
// the file is not there, which is the normal state for anyone who has not put
// one in `update\`.
bool payload(std::vector<unsigned char>* bytes, std::uint32_t* name_hash);

// Once the archive carrying that payload has an image id: point MetaDataStore
// slot 423 at it.
//
// The same refusals rebind ships with, and for the same reason -- a stale answer
// written over a moved target is worse than no answer. Refuses unless the slot
// still reads the archive it was measured against, is unloaded, unreferenced and
// not free, and reads the write back before believing it.
void rebind(std::uintptr_t module_base, std::uint32_t image);

}  // namespace timerfix
