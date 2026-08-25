#include "rebind.h"

#include <windows.h>

#include <string>

#include "assetstore.h"
#include "log.h"
#include "mem.h"

namespace rebind {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// What to put back, and why.
//
// Named, not hashed: the hash is derived here so the reason for each entry stays
// readable, and so a wrong name shows up as "not in the map" rather than as a
// number nobody can check.
struct Target {
    const char* dictionary;
    const char* why;
};

constexpr Target kTargets[] = {
    {"amb_wander@code_human_sack_wander@male_a@walk",
     "the sack carry animation an update replaced"},
};

// Everything that has to hold before a single word is written.
//
// The binding is live data in the middle of the streaming engine. Each of these
// is cheap, and any one of them failing means the situation is not the one this
// was measured against.
bool safe_to_write(const assetstore::Store& store, std::uintptr_t table, std::int32_t slot,
                   assetstore::Binding* target) {
    std::uint32_t previous[2]{};
    std::uint32_t current[2]{};
    std::uint32_t next[2]{};
    if (!assetstore::read_stream_entry(table, store.base_index + slot - 1, previous) ||
        !assetstore::read_stream_entry(table, store.base_index + slot, current) ||
        !assetstore::read_stream_entry(table, store.base_index + slot + 1, next)) {
        logger::info("rebind: slot {} -- could not read its neighbourhood", slot);
        return false;
    }

    const assetstore::Binding before = assetstore::unpack(previous[0]);
    const assetstore::Binding now = assetstore::unpack(current[0]);
    const assetstore::Binding after = assetstore::unpack(next[0]);

    // The two neighbours must bracket exactly one missing index of one archive.
    // Anything else -- a block boundary, two adjacent overrides -- and the
    // original binding is not recoverable from here.
    if (before.image != after.image || after.index != before.index + 2) {
        logger::info("rebind: slot {} -- neighbours {:04X}:{:03X} and {:04X}:{:03X} do not bracket"
                     " a single gap, leaving it alone",
                     slot, before.image, before.index, after.image, after.index);
        return false;
    }

    const assetstore::Binding wanted{before.image, before.index + 1};
    if (now.packed() == wanted.packed()) {
        logger::info("rebind: slot {} already reads {:04X}:{:03X} -- nothing overrode it", slot,
                     now.image, now.index);
        return false;
    }

    // Rebinding an asset the streamer is holding would be a different and much
    // worse operation than rebinding one it has not touched.
    if ((current[1] & assetstore::kStateMask) != 0) {
        logger::info("rebind: slot {} is in state {} rather than unloaded -- leaving it alone", slot,
                     current[1] & assetstore::kStateMask);
        return false;
    }

    std::uint8_t bytes[32]{};
    std::uint8_t flag = 0;
    if (!assetstore::read_slot(store, slot, bytes, &flag)) {
        logger::info("rebind: slot {} -- could not be read", slot);
        return false;
    }
    if ((flag & assetstore::kSlotFree) != 0) {
        logger::info("rebind: slot {} is marked free -- leaving it alone", slot);
        return false;
    }
    const auto references = *reinterpret_cast<const std::uint32_t*>(bytes + 8);
    const auto* asset = *reinterpret_cast<void* const*>(bytes);
    if (references != 0 || asset != nullptr) {
        logger::info("rebind: slot {} has {} reference(s) and asset 0x{:016X} -- leaving it alone",
                     slot, references, reinterpret_cast<std::uintptr_t>(asset));
        return false;
    }

    *target = wanted;
    return true;
}

// Rebinds whose target came from an archive's table of contents.
//
// The neighbour rule cannot help here: ClothStore registers in no blocks at all,
// 445 runs across 467 entries, so nothing beside a slot states what it used to
// be. The evidence is elsewhere and it is firmer -- the base archive still holds
// these four names, and the entry index each one has there was read out of the
// packfile's own table.
//
// The same read found all four in the patch archive at exactly the indices the
// streaming table already gave, which is how the layout was checked before any
// of this was believed.
struct Explicit {
    std::uintptr_t store_rva;
    const char* name;
    std::uint32_t from_image;  // refuse unless it currently reads this
    std::uint32_t to_image;
    std::uint32_t to_index;
    const char* why;
};

constexpr std::uintptr_t kClothStore = 0x5A8A810;

constexpr Explicit kExplicit[] = {
    {kClothStore, "cs_micahbell_ms1_coat_000", 0x0C57, 0x0AC5, 0x001, "Micah's coat"},
    {kClothStore, "cs_micahbell_ms1_hair_000", 0x0C57, 0x0AC5, 0x0F4, "Micah's hair"},
    {kClothStore, "cs_micahbell_ms1_hair_001", 0x0C57, 0x0AC5, 0x09C, "Micah's hair"},
    {kClothStore, "cs_micahbell_ms1_hair_002", 0x0C57, 0x0AC5, 0x0D6, "Micah's hair"},
};

bool g_done[sizeof(kExplicit) / sizeof(kExplicit[0])]{};
bool g_first_pass = true;

void apply_explicit(std::uintptr_t module_base, std::uintptr_t table) {
    for (const Explicit& want : kExplicit) {
        if (g_done[&want - kExplicit]) {
            continue;
        }
        assetstore::Store store{};
        if (!assetstore::read_store(module_base + want.store_rva, &store)) {
            continue;
        }
        const std::int32_t slot = assetstore::find_slot(store, assetstore::joaat(want.name));
        if (slot < 0) {
            logger::info("rebind: \"{}\" is not registered", want.name);
            continue;
        }

        std::uint32_t stream[2]{};
        if (!assetstore::read_stream_entry(table, store.base_index + slot, stream)) {
            logger::info("rebind: \"{}\" slot {} could not be read", want.name, slot);
            continue;
        }
        const assetstore::Binding now = assetstore::unpack(stream[0]);

        // Refuse unless the situation is the measured one. If a future patch
        // moves the override to another pack, this stops rather than writing a
        // stale answer over it.
        if (now.image != want.from_image) {
            logger::info("rebind: \"{}\" reads {:04X}:{:03X}, expected archive {:04X} -- leaving it",
                         want.name, now.image, now.index, want.from_image);
            continue;
        }
        if ((stream[1] & assetstore::kStateMask) != 0) {
            if (g_first_pass) {
                logger::info("rebind: \"{}\" is loaded right now -- will try again", want.name);
            }
            continue;
        }

        std::uint8_t bytes[32]{};
        std::uint8_t flag = 0;
        if (!assetstore::read_slot(store, slot, bytes, &flag) ||
            (flag & assetstore::kSlotFree) != 0) {
            continue;
        }
        if (*reinterpret_cast<const std::uint32_t*>(bytes + 8) != 0 ||
            *reinterpret_cast<void* const*>(bytes) != nullptr) {
            if (g_first_pass) {
                logger::info("rebind: \"{}\" is referenced right now -- will try again",
                             want.name);
            }
            continue;
        }

        const assetstore::Binding wanted{want.to_image, want.to_index};
        if (!assetstore::write_stream_binding(table, store.base_index + slot, wanted.packed())) {
            logger::info("rebind: writing \"{}\" failed", want.name);
            continue;
        }
        std::uint32_t after[2]{};
        if (!assetstore::read_stream_entry(table, store.base_index + slot, after) ||
            after[0] != wanted.packed()) {
            logger::info("rebind: \"{}\" did not take the write", want.name);
            continue;
        }
        g_done[&want - kExplicit] = true;
        logger::info("rebind: \"{}\" slot {}, {:04X}:{:03X} -> {:04X}:{:03X}   ({})", want.name,
                     slot, now.image, now.index, wanted.image, wanted.index, want.why);
    }
}

// Ships. The neighbour-rule experiment below does not.
//
// Everything else this plugin does sets an input and lets the game act on it;
// this writes into live engine state, which is why it was argued against for the
// sack. That argument rested on there being a better way, and for Micah's cloth
// there measurably is not: the archive has no base twin for a path rewrite to
// aim at, and ClothStore registers in no blocks for the neighbour rule to read.
// It is this or nothing.
//
// The write is bounded by the same refusals either way -- unloaded, unreferenced,
// not free, and still bound to the archive it was measured against.
void apply(std::uintptr_t module_base) {
    assetstore::Store store{};
    if (!assetstore::read_store(module_base + assetstore::kClipStore, &store)) {
        logger::info("rebind: ClipStore could not be read");
        return;
    }
    std::uintptr_t table = 0;
    if (!assetstore::read_pointer(module_base + assetstore::kStreamTable, &table) || table == 0) {
        logger::info("rebind: the streaming table could not be read");
        return;
    }

    apply_explicit(module_base, table);

#ifdef RDR2FF_PROBES
    for (const Target& entry : kTargets) {
        const std::uint32_t hash = assetstore::joaat(entry.dictionary);
        const std::int32_t slot = assetstore::find_slot(store, hash);
        if (slot < 0) {
            logger::info("rebind: \"{}\" (0x{:08X}) is not in ClipStore", entry.dictionary, hash);
            continue;
        }

        assetstore::Binding wanted{};
        if (!safe_to_write(store, table, slot, &wanted)) {
            continue;
        }

        std::uint32_t before[2]{};
        assetstore::read_stream_entry(table, store.base_index + slot, before);
        if (!assetstore::write_stream_binding(table, store.base_index + slot, wanted.packed())) {
            logger::info("rebind: writing slot {} failed", slot);
            continue;
        }

        // Read it back rather than trusting the write. This is the one place
        // that changes the game's state, so it is the one place worth checking.
        std::uint32_t after[2]{};
        if (!assetstore::read_stream_entry(table, store.base_index + slot, after) ||
            after[0] != wanted.packed()) {
            logger::info("rebind: slot {} did not take the write -- it reads 0x{:08X}", slot,
                         after[0]);
            continue;
        }

        const assetstore::Binding was = assetstore::unpack(before[0]);
        logger::info("rebind: \"{}\"", entry.dictionary);
        logger::info("rebind:   slot {}, {:04X}:{:03X} -> {:04X}:{:03X}   ({})", slot, was.image,
                     was.index, wanted.image, wanted.index, entry.why);
    }
#endif
}

DWORD WINAPI run(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);

    // Wait for the map, not for the clock. ClipStore is empty in the main menu.
    constexpr int kPollSeconds = 5;
    constexpr int kGiveUpSeconds = 30 * 60;
    int waited = 0;
    while (!assetstore::populated(module_base)) {
        Sleep(kPollSeconds * 1000);
        waited += kPollSeconds;
        if (waited >= kGiveUpSeconds) {
            logger::info("rebind: gave up after {} s with an empty ClipStore", waited);
            return 0;
        }
    }

    // The map exists before the load has finished filling it in.
    Sleep(10 * 1000);

    // Keep looking rather than trying once.
    //
    // A slot can only be rebound while nothing holds it, so a single attempt
    // loses the whole session to bad timing -- load a save inside the cutscene
    // that needs Micah's cloth and it is already resident. Checking every
    // fifteen seconds costs a handful of reads and catches it the moment it is
    // unloaded again, which is well before the next cutscene needs it.
    for (int pass = 0; pass < 240; ++pass) {
        apply(module_base);
        g_first_pass = false;
        bool remaining = false;
        for (bool done : g_done) {
            remaining = remaining || !done;
        }
        if (!remaining) {
            return 0;
        }
        Sleep(15 * 1000);
    }
    return 0;
}

}  // namespace

void init(std::uintptr_t module_base) {
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("rebind: RDR2.exe is {} and these addresses are only known for {}"
                     " -- not rebinding",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }
    if (HANDLE handle =
            CreateThread(nullptr, 0, run, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("rebind: watching for {} override(s) to put back", 
                 sizeof(kExplicit) / sizeof(kExplicit[0]));
}

}  // namespace rebind
