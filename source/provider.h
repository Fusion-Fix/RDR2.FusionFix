#pragma once

#include <cstdint>
#include <vector>

// Files this plugin supplies to the game, from a folder called `update`.
//
// The general form of what the countdown timer proved on 2026-08-31: an archive
// this plugin writes, which the game mounts and gives an image id, with store
// slots pointed at its entries. One entry was the special case; a folder is the
// shape.
//
// **How a file finds its slot.** The name comes from the path under `update`:
// `core\countdown_timer.ymt` becomes `core/countdown_timer`, which is joaat'd
// and looked up across the four asset stores this project knows. That is exactly
// how `core/countdown_timer` was found in MetaDataStore in the first place, and
// it means adding a fix is putting a file in a folder rather than a day of
// probing.
//
// **What it refuses.** A slot that is loaded, referenced, free, or already
// pointing at us. It cannot do what the timer's own rebind did and insist the
// slot still reads one particular archive, because in the general case nobody
// has measured what it should read -- so the guard is weaker here, and the log
// says what each slot pointed at before, so a surprise is visible rather than
// silent.
//
// **What it is not.** A mod loader. It serves this plugin's own fixes, in one
// folder, with no ordering rules, no conflict resolution and no support for
// anything a user drops in expecting LML behaviour.
namespace provider {

// Reads the folder and builds the archive. False when the folder is empty or
// absent, which is the normal state.
bool prepare();

// The archive bytes, valid after prepare() returned true.
[[nodiscard]] const std::vector<unsigned char>& archive();

// Once the archive has an image id: point every file's slot at its entry.
void bind(std::uintptr_t module_base, std::uint32_t image);

}  // namespace provider
