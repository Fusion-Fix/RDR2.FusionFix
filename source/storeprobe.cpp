#include "storeprobe.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mem.h"

namespace storeprobe {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// All from the late dump, all recorded in docs/research/README.md.
constexpr std::uintptr_t kClipStore = 0x5A9B830;    // the global instance
constexpr std::uintptr_t kStreamTable = 0x5A85400;  // pointer to the global asset table

// Field offsets inside a store. The pool starts at +0x38; the map is separate.
constexpr std::size_t kBaseIndex = 0x08;
constexpr std::size_t kSlotArray = 0x40;
constexpr std::size_t kSlotFlags = 0x48;
constexpr std::size_t kSlotStride = 0x54;
constexpr std::size_t kMapEntries = 0x78;
constexpr std::size_t kMapBuckets = 0x80;
constexpr std::size_t kMapModulus = 0x88;

constexpr std::uint32_t kNoEntry = 0xFFFFFFFF;

struct Entry {
    std::uint32_t hash;
    std::int32_t slot;
    std::uint32_t next;
};

struct Store {
    std::uint32_t base_index;
    const std::uint8_t* slots;
    const std::uint8_t* flags;
    std::uint32_t stride;
    const Entry* entries;
    const std::uint32_t* buckets;
    std::uint32_t modulus;
};

// RAGE's joaat: lowercased, no length prefix.
std::uint32_t joaat(const char* text) {
    std::uint32_t hash = 0;
    for (; *text != 0; ++text) {
        unsigned char c = static_cast<unsigned char>(*text);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c + 32);
        }
        hash += c;
        hash += hash << 10;
        hash ^= hash >> 6;
    }
    hash += hash << 3;
    hash ^= hash >> 11;
    hash += hash << 15;
    return hash;
}

// Every raw read lives in a function with no C++ objects in it. MSVC refuses
// __try in a function that also needs unwinding, and the store is being read
// while the game is writing it.
bool read_store(std::uintptr_t address, Store* out) {
    __try {
        const auto* store = reinterpret_cast<const std::uint8_t*>(address);
        out->base_index = *reinterpret_cast<const std::uint32_t*>(store + kBaseIndex);
        out->slots = *reinterpret_cast<const std::uint8_t* const*>(store + kSlotArray);
        out->flags = *reinterpret_cast<const std::uint8_t* const*>(store + kSlotFlags);
        out->stride = *reinterpret_cast<const std::uint32_t*>(store + kSlotStride);
        out->entries = *reinterpret_cast<const Entry* const*>(store + kMapEntries);
        out->buckets = *reinterpret_cast<const std::uint32_t* const*>(store + kMapBuckets);
        out->modulus = *reinterpret_cast<const std::uint32_t*>(store + kMapModulus);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_bucket(const Store& store, std::uint32_t index, std::uint32_t* out) {
    __try {
        *out = store.buckets[index];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_entry(const Store& store, std::uint32_t index, Entry* out) {
    __try {
        *out = store.entries[index];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_slot(const Store& store, std::int32_t index, std::uint8_t* out, std::uint8_t* flag) {
    __try {
        *flag = store.flags[index];
        std::memcpy(out, store.slots + static_cast<std::size_t>(store.stride) * index, 32);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_stream_entry(std::uintptr_t table, std::uint32_t index, std::uint32_t* out) {
    __try {
        const auto* base = reinterpret_cast<const std::uint32_t*>(table);
        out[0] = base[index * 2];
        out[1] = base[index * 2 + 1];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_pointer(std::uintptr_t address, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uintptr_t*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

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

// Names worth asking about.
//
// The first seven were guesses off the archive name and all seven missed, which
// killed the assumption that a clip dictionary is named after its .rpf. The rest
// come from two .ycd filenames actually pulled out of those archives, so they are
// evidence rather than convention -- tried with and without the extension,
// because which half RAGE hashes is exactly what is unknown.
const char* const kCandidates[] = {
    "clip_amb_wander",
    "amb_wander",
    "anim/ingame/clip_amb_wander",
    "clip_amb_wander.rpf",
    "amb_wander_carry",
    "clip_amb_creature",
    "clip_amb_default",
    "amb_wander@code_human_sack_wander@male_a@walk",
    "amb_wander@code_human_sack_wander@male_a@walk.ycd",
    "amb_wander@code_human_sack_wander@male_a",
    "amb_wander@code_human_sack_wander",
    "amb_wander@code_human_wander@male@generic",
    "amb_wander@code_human_wander@male@generic.ycd",
    "amb_wander@code_human_wander@male",
};

std::atomic<bool> g_redirects_active{true};

bool g_dumped = false;

// Every pair, once, to a file of its own.
//
// A hash cannot be turned back into a name, so a miss in the candidate list
// teaches nothing and costs a whole play session. With the table written out,
// any name list that turns up later can be matched offline instead of guessing
// again in front of the game.
void dump_map(const std::vector<Entry>& all, const Store& store, std::uintptr_t table) {
    if (g_dumped) {
        return;
    }
    g_dumped = true;

    const char* local = std::getenv("LOCALAPPDATA");
    if (local == nullptr) {
        return;
    }
    const std::string path = std::string(local) + "\\RDR2.FusionFix\\clipstore-map.txt";

    FILE* file = nullptr;
    if (fopen_s(&file, path.c_str(), "w") != 0 || file == nullptr) {
        logger::info("store: could not write {}", path);
        return;
    }
    std::fprintf(file, "# ClipStore, base index %u, stride 0x%X\n", store.base_index, store.stride);
    std::fprintf(file, "# hash\tslot\tflag\tstream0\tstream1\n");
    for (const Entry& entry : all) {
        std::uint8_t bytes[32]{};
        std::uint8_t flag = 0xFF;
        read_slot(store, entry.slot, bytes, &flag);
        std::uint32_t stream[2]{};
        const bool have =
            table != 0 && read_stream_entry(table, store.base_index + entry.slot, stream);
        std::fprintf(file, "%08X\t%d\t%02X\t%08X\t%08X\n", entry.hash, entry.slot, flag,
                     have ? stream[0] : 0, have ? stream[1] : 0);
    }
    std::fclose(file);
    logger::info("store: wrote {} entries to {}", all.size(), path);
}

// The neighbourhood of one dictionary, slot by slot.
//
// A block belongs to one archive and its file index climbs in step with the
// slot number, so an override shows up as a break in the run -- a foreign
// archive at its own low index, and a gap where the block's index should have
// been. Printing forty-eight slots either side makes that readable at a glance,
// and makes an A/B run trivial to compare: with the redirect off, whichever
// entries move are the ones the redirect was holding.
void report_block(const Store& store, std::uintptr_t table, const std::vector<Entry>& all,
                  const char* name, std::uint32_t hash) {
    std::int32_t centre = -1;
    for (const Entry& entry : all) {
        if (entry.hash == hash) {
            centre = entry.slot;
            break;
        }
    }
    if (centre < 0) {
        logger::info("store: no block for \"{}\" -- the name is not in the map", name);
        return;
    }
    if (table == 0) {
        return;
    }

    logger::info("store: block around \"{}\", slot {} (redirects {})", name, centre,
                 g_redirects_active.load(std::memory_order_relaxed) ? "ON" : "OFF");

    const std::int32_t first = centre - 24 < 0 ? 0 : centre - 24;
    const std::int32_t last = centre + 24;
    std::uint32_t previous_image = 0xFFFFFFFF;
    std::uint32_t previous_index = 0;
    for (std::int32_t slot = first; slot <= last; ++slot) {
        std::uint32_t stream[2]{};
        if (!read_stream_entry(table, store.base_index + slot, stream)) {
            continue;
        }
        const std::uint32_t image = stream[0] >> 16;
        const std::uint32_t index = stream[0] & 0x7FF;
        const bool breaks_run =
            previous_image != 0xFFFFFFFF && (image != previous_image || index != previous_index + 1);
        logger::info("store:   {} slot {:5}  {:04X}:{:03X}{}", slot == centre ? "->" : "  ", slot,
                     image, index, breaks_run ? "   <-- out of run" : "");
        previous_image = image;
        previous_index = index;
    }
}

void report(std::uintptr_t module_base, const char* when) {
    Store store{};
    if (!read_store(module_base + kClipStore, &store)) {
        logger::info("store: ClipStore at +0x{:X} could not be read", kClipStore);
        return;
    }
    if (store.entries == nullptr || store.buckets == nullptr || store.modulus == 0) {
        logger::info("store [{}]: ClipStore's map is still empty (entries 0x{:016X},"
                     " buckets 0x{:016X}, modulus {})",
                     when, reinterpret_cast<std::uintptr_t>(store.entries),
                     reinterpret_cast<std::uintptr_t>(store.buckets), store.modulus);
        return;
    }

    logger::info("store [{}]: ClipStore base index {}, stride 0x{:X}, {} bucket(s)", when,
                 store.base_index, store.stride, store.modulus);

    // Walk every chain. This is the only way to count entries -- the store keeps
    // no total, and the free list is not distinguishable from outside.
    std::vector<Entry> all;
    std::size_t longest = 0;
    std::size_t truncated = 0;
    for (std::uint32_t bucket = 0; bucket < store.modulus; ++bucket) {
        std::uint32_t index = 0;
        if (!read_bucket(store, bucket, &index)) {
            logger::info("store: bucket {} could not be read -- stopping the walk", bucket);
            break;
        }
        std::size_t length = 0;
        while (index != kNoEntry) {
            Entry entry{};
            if (!read_entry(store, index, &entry)) {
                break;
            }
            all.push_back(entry);
            ++length;

            // A corrupt or moving chain must not spin forever.
            if (length > 64) {
                ++truncated;
                break;
            }
            index = entry.next;
        }
        if (length > longest) {
            longest = length;
        }
    }
    logger::info("store [{}]: {} entries, longest chain {}{}", when, all.size(), longest,
                 truncated != 0 ? " (some chains cut off at 64)" : "");

    // The question this probe exists for. Two entries carrying one hash means
    // two slots for one name, and a redirect is then a returned integer.
    std::size_t duplicates = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        for (std::size_t j = i + 1; j < all.size(); ++j) {
            if (all[i].hash == all[j].hash) {
                ++duplicates;
                if (duplicates <= 8) {
                    logger::info("store: hash 0x{:08X} carries slot {} AND slot {}", all[i].hash,
                                 all[i].slot, all[j].slot);
                }
            }
        }
    }
    logger::info("store [{}]: {} duplicate hash(es) -- {}", when, duplicates,
                 duplicates == 0 ? "one slot per name, archives collide before the lookup"
                                 : "a name can hold more than one slot");

    std::uintptr_t table = 0;
    if (!read_pointer(module_base + kStreamTable, &table)) {
        table = 0;
    }

    // Every pair, once, to a file of its own.
    //
    // A hash cannot be turned back into a name, so a miss here teaches nothing
    // and costs a whole play session. With the table written out, any name list
    // that turns up later can be matched offline instead.
    dump_map(all, store, table);

    for (const char* name : kCandidates) {
        const std::uint32_t hash = joaat(name);
        bool found = false;
        for (const Entry& entry : all) {
            if (entry.hash != hash) {
                continue;
            }
            found = true;
            std::uint8_t bytes[32]{};
            std::uint8_t flag = 0;
            if (!read_slot(store, entry.slot, bytes, &flag)) {
                logger::info("store: \"{}\" -> hash 0x{:08X}, slot {} (unreadable)", name, hash,
                             entry.slot);
                continue;
            }
            std::uint32_t stream[2]{};
            const bool have_stream =
                table != 0 && read_stream_entry(table, store.base_index + entry.slot, stream);
            logger::info("store: \"{}\" -> hash 0x{:08X}, slot {}, flag 0x{:02X}{}", name, hash,
                         entry.slot, flag, (flag & 0x80) != 0 ? " (free)" : "");
            logger::info("store:     slot bytes {}", hex(bytes, 32));
            if (have_stream) {
                logger::info("store:     stream[{}] = 0x{:08X} 0x{:08X}, state {}",
                             store.base_index + entry.slot, stream[0], stream[1], stream[1] & 3);
            }
        }
        if (!found) {
            logger::info("store: \"{}\" -> hash 0x{:08X}, not in the map", name, hash);
        }
    }

    report_block(store, table, all, "amb_wander@code_human_sack_wander@male_a@walk", 0xE5C896F0);
    report_block(store, table, all, "amb_wander@code_human_wander@male@generic", 0xD45DE08B);
}

// Is there anything in the map yet?
//
// Cheaper than report() and silent, so it can be asked every few seconds. One
// non-empty bucket is enough -- the walk itself can wait until it is worth doing.
bool populated(std::uintptr_t module_base) {
    Store store{};
    if (!read_store(module_base + kClipStore, &store)) {
        return false;
    }
    if (store.entries == nullptr || store.buckets == nullptr || store.modulus == 0) {
        return false;
    }
    for (std::uint32_t bucket = 0; bucket < store.modulus; ++bucket) {
        std::uint32_t index = 0;
        if (!read_bucket(store, bucket, &index)) {
            return false;
        }
        if (index != kNoEntry) {
            return true;
        }
    }
    return false;
}

DWORD WINAPI run(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);

    // Wait for the map rather than for the clock.
    //
    // The first run of this probe reported at a fixed 45 seconds and caught a
    // full map; the second reported 0 entries at 45 and at 195 seconds, because
    // that session sat in the main menu. ClipStore is empty there -- it fills
    // when a save loads. A fixed delay therefore measures the player, not the
    // game, and costs a session every time it guesses wrong.
    constexpr int kPollSeconds = 5;
    constexpr int kGiveUpSeconds = 30 * 60;
    int waited = 0;
    while (!populated(module_base)) {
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

    // Let the load finish before walking it, and let rebind::apply go first --
    // its write lands at +10 s, so reporting at +20 s shows the result rather
    // than racing it.
    //
    // The store primitives below predate `assetstore.h` and duplicate it. They
    // stay until the rebind experiment has been run: this is the measuring
    // instrument, and re-typing it the day it is needed is how a wrong reading
    // gets believed.
    Sleep(20 * 1000);
    report(module_base, "on load");
    Sleep(60 * 1000);
    report(module_base, "+60s");
    Sleep(120 * 1000);
    report(module_base, "+180s");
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
        logger::info("store: RDR2.exe is {} and ClipStore's address is only known for {}"
                     " -- not reading",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }
    if (HANDLE handle =
            CreateThread(nullptr, 0, run, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("store: watching ClipStore at +0x{:X}, reporting once it fills", kClipStore);
#endif
}

}  // namespace storeprobe
