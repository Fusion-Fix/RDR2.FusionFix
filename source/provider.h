#pragma once

#include <cstdint>
#include <filesystem>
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

// A file already named after its hash.
//
// Tools that build mods for LML write assets whose original name they do not
// know as `0xA5804433.ytd`. Hashing that would hash the hash. So a last path
// component of exactly `0x` and eight hex digits is taken as the value itself,
// and anything else goes through joaat as before.
//
// Out of line and testable because the two failure modes are asymmetric. A name
// wrongly hashed is loud -- the asset turns up in no store and the log says so.
// A name wrongly *accepted* as a hash points a slot somewhere real and wrong,
// and nothing announces that at all.
inline bool parse_hash_name(const char* name, std::uint32_t* out) {
    if (name == nullptr || name[0] != '0' || (name[1] != 'x' && name[1] != 'X')) {
        return false;
    }
    std::uint32_t value = 0;
    int digits = 0;
    for (const char* c = name + 2; *c != '\0'; ++c, ++digits) {
        if (digits >= 8) {
            return false;
        }
        std::uint32_t nibble = 0;
        if (*c >= '0' && *c <= '9') {
            nibble = static_cast<std::uint32_t>(*c - '0');
        } else if (*c >= 'a' && *c <= 'f') {
            nibble = static_cast<std::uint32_t>(*c - 'a') + 10;
        } else if (*c >= 'A' && *c <= 'F') {
            nibble = static_cast<std::uint32_t>(*c - 'A') + 10;
        } else {
            return false;
        }
        value = (value << 4) | nibble;
    }
    if (digits != 8) {
        return false;
    }
    *out = value;
    return true;
}

// The three places this project looks for its own files, so anything else that
// needs one can look in the same order rather than inventing a fourth.
[[nodiscard]] std::vector<std::filesystem::path> folders();

// Where a name lives: the store that knows it and its streaming index.
//
// The same lookup binding uses -- joaat, then find_slot across the stores this
// project has addresses for -- exposed because a probe wanting to work on one
// named asset should not reimplement it and drift.
//
// Returns the store's short name, or nullptr when no store knows it.
[[nodiscard]] const char* locate(std::uintptr_t module_base, const char* name,
                                 std::uint32_t* streaming_index);

// The same, for a hash somebody already has -- a file named `0x…`, or a value
// out of one of the store maps.
[[nodiscard]] const char* locate_hash(std::uintptr_t module_base, std::uint32_t hash,
                                      std::uint32_t* streaming_index);

// Reads the folder and builds the archive. False when the folder is empty or
// absent, which is the normal state.
bool prepare();

// How many entries the archive has.
//
// Asked rather than assumed. fileprobe identifies our archive among the game's
// own by "key 0x00FF and this many entries", and that number was written into it
// as a literal 1 when the archive only ever held one file. The first run with
// two silently failed to recognise its own work and reported it as not mounted.
[[nodiscard]] std::size_t entry_count();

// The archive bytes, valid after prepare() returned true.
[[nodiscard]] const std::vector<unsigned char>& archive();

// Once the archive has an image id: point every file's slot at its entry.
// True once every file is in place, so the caller can stop asking.
//
// Called repeatedly: a slot can only be repointed while its asset is unloaded,
// and an asset the game is using right now will refuse until it is not. Each
// refusal is reported once per file rather than once per attempt.
bool bind(std::uintptr_t module_base, std::uint32_t image);

}  // namespace provider
