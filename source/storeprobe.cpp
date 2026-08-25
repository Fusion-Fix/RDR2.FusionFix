#include "storeprobe.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "assetstore.h"
#include "log.h"
#include "mem.h"

namespace storeprobe {
namespace {

using assetstore::Binding;
using assetstore::Entry;
using assetstore::Store;

constexpr const char* kKnownVersion = "1.0.1491.50";

// The stores whose global instance has been located, and what to ask each of
// them. Both were found the same way: xref the name string to the constructor,
// xref the constructor to its one call site, read the pointer it is called on.
//
// Their strides differ -- 0x20 for ClipStore, 0x18 for MetaDataStore -- which is
// why nothing here assumes one. `assetstore` reads it out of the store.
struct Subject {
    const char* label;
    std::uintptr_t rva;
    const char* dump_file;
    const char* const* names;
    std::size_t name_count;
};

// The first seven were guesses off the archive name and all seven missed, which
// killed the assumption that a clip dictionary is named after its .rpf. The rest
// come from .ycd filenames pulled out of those archives, and one of them hit.
const char* const kClipNames[] = {
    "clip_amb_wander",
    "amb_wander",
    "anim/ingame/clip_amb_wander",
    "clip_amb_wander.rpf",
    "amb_wander@code_human_sack_wander@male_a@walk",
    "amb_wander@code_human_sack_wander@male_a@walk.ycd",
    "amb_wander@code_human_wander@male@generic",
};

// The timer widget, on the chance that it is registered here.
//
// The file is `core/countdown_timer.ymt` inside `data/ui/widgets.rpf`, which
// arrives inside a patch archive with no content.xml entry naming it -- so the
// data-file rewrite cannot reach it and this is the remaining way in. Which part
// of the path a store hashes is exactly what is unknown, so all of them are here.
const char* const kMetaNames[] = {
    "countdown_timer",
    "core/countdown_timer",
    "countdown_timer.ymt",
    "core/countdown_timer.ymt",
    "data/ui/widgets/core/countdown_timer",
    "widgets/core/countdown_timer",
    "timer",
    "core/timer",
};

const Subject kSubjects[] = {
    {"clip", assetstore::kClipStore, "clipstore-map.txt", kClipNames,
     sizeof(kClipNames) / sizeof(kClipNames[0])},
    {"meta", 0x59B3E00, "metadatastore-map.txt", kMetaNames,
     sizeof(kMetaNames) / sizeof(kMetaNames[0])},
};

std::atomic<bool> g_redirects_active{true};
bool g_dumped[sizeof(kSubjects) / sizeof(kSubjects[0])]{};

std::string hex(const std::uint8_t* bytes, std::size_t count) {
    static const char* kDigits = "0123456789ABCDEF";
    std::string out;
    out.reserve(count * 3);
    for (std::size_t i = 0; i < count; ++i) {
        if (i != 0 && i % 8 == 0) {
            out.push_back(' ');
        }
        out.push_back(kDigits[bytes[i] >> 4]);
        out.push_back(kDigits[bytes[i] & 0xF]);
    }
    return out;
}

// Every pair, once, to a file of its own.
//
// A hash cannot be turned back into a name, so a miss in the candidate list
// teaches nothing and costs a whole play session. With the table written out,
// any name list that turns up later can be matched offline instead of guessing
// again in front of the game.
void dump_map(std::size_t subject, const std::vector<Entry>& all, const Store& store,
              std::uintptr_t table) {
    if (g_dumped[subject]) {
        return;
    }
    g_dumped[subject] = true;

    const char* local = std::getenv("LOCALAPPDATA");
    if (local == nullptr) {
        return;
    }
    const std::string path =
        std::string(local) + "\\RDR2.FusionFix\\" + kSubjects[subject].dump_file;

    FILE* file = nullptr;
    if (fopen_s(&file, path.c_str(), "w") != 0 || file == nullptr) {
        logger::info("store: could not write {}", path);
        return;
    }
    std::fprintf(file, "# %s, base index %u, stride 0x%X\n", kSubjects[subject].label,
                 store.base_index, store.stride);
    std::fprintf(file, "# hash\tslot\tflag\tstream0\tstream1\n");
    for (const Entry& entry : all) {
        std::uint8_t bytes[32]{};
        std::uint8_t flag = 0xFF;
        assetstore::read_slot(store, entry.slot, bytes, &flag);
        std::uint32_t stream[2]{};
        const bool have = table != 0 && assetstore::read_stream_entry(
                                            table, store.base_index + entry.slot, stream);
        std::fprintf(file, "%08X\t%d\t%02X\t%08X\t%08X\n", entry.hash, entry.slot, flag,
                     have ? stream[0] : 0, have ? stream[1] : 0);
    }
    std::fclose(file);
    logger::info("store: wrote {} entries to {}", all.size(), path);
}

// The neighbourhood of one asset, slot by slot.
//
// A block belongs to one archive and its file index climbs in step with the slot
// number, so an override shows up as a break in the run -- a foreign archive at
// its own low index, and a gap where the block's index should have been.
void report_block(const Store& store, std::uintptr_t table, const char* name, std::int32_t centre) {
    if (table == 0 || centre < 0) {
        return;
    }
    logger::info("store: block around \"{}\", slot {} (redirects {})", name, centre,
                 g_redirects_active.load(std::memory_order_relaxed) ? "ON" : "OFF");

    const std::int32_t first = centre - 24 < 0 ? 0 : centre - 24;
    const std::int32_t last = centre + 24;
    bool have_previous = false;
    Binding previous{};
    for (std::int32_t slot = first; slot <= last; ++slot) {
        std::uint32_t stream[2]{};
        if (!assetstore::read_stream_entry(table, store.base_index + slot, stream)) {
            continue;
        }
        const Binding binding = assetstore::unpack(stream[0]);
        const bool breaks_run = have_previous && !binding.follows(previous);
        logger::info("store:   {} slot {:5}  {:04X}:{:03X}{}", slot == centre ? "->" : "  ", slot,
                     binding.image, binding.index, breaks_run ? "   <-- out of run" : "");
        previous = binding;
        have_previous = true;
    }
}

void report(std::uintptr_t module_base, std::size_t subject, const char* when) {
    const Subject& what = kSubjects[subject];

    Store store{};
    if (!assetstore::read_store(module_base + what.rva, &store)) {
        logger::info("store: {} at +0x{:X} could not be read", what.label, what.rva);
        return;
    }
    if (store.entries == nullptr || store.buckets == nullptr || store.modulus == 0) {
        logger::info("store [{} {}]: the map is still empty", what.label, when);
        return;
    }

    logger::info("store [{} {}]: base index {}, stride 0x{:X}, {} bucket(s)", what.label, when,
                 store.base_index, store.stride, store.modulus);

    // Walk every chain. This is the only way to count entries -- the store keeps
    // no total, and the free list is not distinguishable from outside.
    std::vector<Entry> all;
    std::size_t longest = 0;
    for (std::uint32_t bucket = 0; bucket < store.modulus; ++bucket) {
        std::uint32_t index = 0;
        if (!assetstore::read_bucket(store, bucket, &index)) {
            logger::info("store: {} bucket {} could not be read -- stopping the walk", what.label,
                         bucket);
            break;
        }
        std::size_t length = 0;
        while (index != assetstore::kNoEntry) {
            Entry entry{};
            if (!assetstore::read_entry(store, index, &entry)) {
                break;
            }
            all.push_back(entry);
            if (++length > 64) {
                break;
            }
            index = entry.next;
        }
        longest = length > longest ? length : longest;
    }
    logger::info("store [{} {}]: {} entries, longest chain {}", what.label, when, all.size(),
                 longest);

    std::uintptr_t table = 0;
    if (!assetstore::read_pointer(module_base + assetstore::kStreamTable, &table)) {
        table = 0;
    }
    dump_map(subject, all, store, table);

    // How much of this store has been overridden at all: a slot whose binding
    // breaks the run its two neighbours agree on.
    std::size_t overrides = 0;
    if (table != 0) {
        std::uint32_t previous[2]{};
        std::uint32_t current[2]{};
        std::uint32_t next[2]{};
        for (const Entry& entry : all) {
            if (entry.slot <= 0 ||
                !assetstore::read_stream_entry(table, store.base_index + entry.slot - 1, previous) ||
                !assetstore::read_stream_entry(table, store.base_index + entry.slot, current) ||
                !assetstore::read_stream_entry(table, store.base_index + entry.slot + 1, next)) {
                continue;
            }
            const Binding before = assetstore::unpack(previous[0]);
            const Binding now = assetstore::unpack(current[0]);
            const Binding after = assetstore::unpack(next[0]);
            if (before.image == after.image && after.index == before.index + 2 &&
                now.image != before.image) {
                ++overrides;
            }
        }
    }
    logger::info("store [{} {}]: {} of {} overridden by a later archive", what.label, when,
                 overrides, all.size());

    for (std::size_t i = 0; i < what.name_count; ++i) {
        const char* name = what.names[i];
        const std::uint32_t hash = assetstore::joaat(name);
        const std::int32_t slot = assetstore::find_slot(store, hash);
        if (slot < 0) {
            logger::info("store: \"{}\" -> hash 0x{:08X}, not in {}", name, hash, what.label);
            continue;
        }
        std::uint8_t bytes[32]{};
        std::uint8_t flag = 0;
        assetstore::read_slot(store, slot, bytes, &flag);
        logger::info("store: \"{}\" -> hash 0x{:08X}, slot {}, flag 0x{:02X}", name, hash, slot,
                     flag);
        logger::info("store:     slot bytes {}", hex(bytes, store.stride > 32 ? 32 : store.stride));
        report_block(store, table, name, slot);
    }
}

DWORD WINAPI run(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);

    // Wait for the map rather than for the clock.
    //
    // A fixed 45 seconds reported a full map once and an empty one the next time,
    // because that session sat in the main menu -- the stores fill when a save
    // loads. A fixed delay therefore measures the player, not the game, and costs
    // a session every time it guesses wrong.
    constexpr int kPollSeconds = 5;
    constexpr int kGiveUpSeconds = 30 * 60;
    int waited = 0;
    while (!assetstore::populated(module_base)) {
        Sleep(kPollSeconds * 1000);
        waited += kPollSeconds;
        if (waited % 60 == 0) {
            logger::info("store: still empty after {} s -- waiting for a session to load", waited);
        }
        if (waited >= kGiveUpSeconds) {
            logger::info("store: gave up after {} s with an empty map", waited);
            return 0;
        }
    }
    logger::info("store: the map filled after {} s", waited);

    // Let the load finish, and let rebind::apply go first -- its write lands at
    // +10 s, so reporting at +20 s shows the result rather than racing it.
    constexpr int kPasses = 3;
    constexpr int kAfter[kPasses] = {20, 60, 120};
    constexpr const char* kWhen[kPasses] = {"on load", "+60s", "+180s"};
    for (int pass = 0; pass < kPasses; ++pass) {
        Sleep(kAfter[pass] * 1000);
        for (std::size_t subject = 0; subject < sizeof(kSubjects) / sizeof(kSubjects[0]);
             ++subject) {
            report(module_base, subject, kWhen[pass]);
        }
    }
    return 0;
}

}  // namespace

void init(std::uintptr_t module_base, bool redirects_active) {
#ifndef RDR2FF_PROBES
    (void)module_base;
    (void)redirects_active;
#else
    g_redirects_active.store(redirects_active, std::memory_order_relaxed);
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("store: RDR2.exe is {} and these addresses are only known for {}"
                     " -- not reading",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }
    if (HANDLE handle =
            CreateThread(nullptr, 0, run, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("store: watching {} store(s), reporting once they fill",
                 sizeof(kSubjects) / sizeof(kSubjects[0]));
#endif
}

}  // namespace storeprobe
