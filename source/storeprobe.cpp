#include "storeprobe.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "assetstore.h"
#include "log.h"
#include "timermessage.h"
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

    // What to look for inside the loaded asset, if anything, terminated by a
    // null pointer.
    //
    // "Message" alone was not enough: both hits it produced were substrings of
    // the binding paths timerMessageString and isTimerMessageLow, and a
    // standalone literal has never been seen. So the list now carries controls.
    // "12:34" is the decisive one -- it is the timer's own RawText placeholder,
    // so if it is absent then RawText literals do not survive parsing as plain
    // text and the byte-sized fix does not exist in that form.
    const char* const* needles;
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

// Micah's coat and hair, from Nexus mod 1689.
//
// `.yld` is a cloth dictionary, and the names table has a ClothStore next to
// ClipStore, so this is the same shape as the sack: four files an update
// replaced, and a mod that puts the pre-patch versions back. If their blocks are
// broken the way the sack's was, the rebind is four lines and no files.
//
// `cs_` marks a cutscene asset, so these may only be resident during the scene
// they belong to -- but registration happens when the store fills, which is what
// matters here. Both spellings, because the convention is assumed again.
const char* const kClothNames[] = {
    "cs_micahbell_ms1_coat_000",
    "cs_micahbell_ms1_hair_000",
    "cs_micahbell_ms1_hair_001",
    "cs_micahbell_ms1_hair_002",
    "cs_micahbell_ms1_coat_000.yld",
};

const char* const kMetaNeedles[] = {
    "Message",      // the placeholder, and a substring of two binding paths
    "12:34",        // the control: the timer's own placeholder beside it
    "TXT_Message",  // the widget name, to tell the two kinds of hit apart
    "HUD_SCORE",    // a style name, to show what else survives as text

    // Present as text, so its hash is the control for the hash search: if even
    // this one is absent as a number, hashes are not what the literals became.
    "timerMessageString",
    nullptr,
};

// The player's bandolier, from Nexus mod 982.
//
// `.yed` is an expression dictionary and the store is `ExprDictStore`, whose
// instance sits at +0x5AD9CF0 -- found from the dump with the same four steps as
// the others: the LEA that loads the name string, the constructor prologue in
// front of it, the one E8 that targets it, the lea rcx before that call.
//
// The mod names both copies, which is what makes this worth a run: the update's
// at update_4.rpf/x64/anim/expressions.rpf and the base game's at
// anim_0.rpf/anim/expressions.rpf. Whether that makes it the sack's case or the
// timer's depends on something the archive list already hints at -- only the
// update copy of expressions.rpf is mounted -- and that hint needs confirming
// against the binding rather than trusting.
const char* const kExprNames[] = {
    "component_player_bandolier",
    "component_player_bandolier.yed",
    "expressions/component_player_bandolier",
};

const Subject kSubjects[] = {
    {"clip", assetstore::kClipStore, "clipstore-map.txt", kClipNames,
     sizeof(kClipNames) / sizeof(kClipNames[0]), nullptr},
    {"meta", 0x59B3E00, "metadatastore-map.txt", kMetaNames,
     sizeof(kMetaNames) / sizeof(kMetaNames[0]), kMetaNeedles},
    {"cloth", 0x5A8A810, "clothstore-map.txt", kClothNames,
     sizeof(kClothNames) / sizeof(kClothNames[0]), nullptr},
    {"expr", 0x5AD9CF0, "exprstore-map.txt", kExprNames,
     sizeof(kExprNames) / sizeof(kExprNames[0]), nullptr},
};

std::atomic<bool> g_redirects_active{true};
bool g_dumped[sizeof(kSubjects) / sizeof(kSubjects[0])]{};

// One page at a time, so an unmapped page ends the walk instead of the process.
bool copy_guarded(std::uintptr_t from, std::uint8_t* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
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

// Is a named asset loaded, and where does its data sit?
//
// A slot holds the pointer at +0x00 and a reference count at +0x08, and the
// streaming table's second word says whether the streamer considers it resident.
// All three have to agree before the pointer means anything.
//
// The window search is for one specific string. `core/countdown_timer` carries
// a design-time placeholder, <RawText>Message</RawText>, which shows on screen
// whenever the binding behind it is empty -- that is the whole of the timer bug.
// Finding it in the loaded template is what would turn the fix into one byte.
// Look for one string in the asset's first 64 KB.
//
// Reports whether each hit stands alone. That is the whole question: a hit
// inside `timerMessageString` is a binding path and means nothing, while a
// null-terminated literal on its own is the placeholder a fix would blank.
void search_for(std::uintptr_t base, const char* needle) {
    // 64 KB found the binding paths and none of the three controls. Widened so
    // that "the literals are not stored as text" cannot be confused with "the
    // window was too small" -- the cheapest way to make a negative robust.
    constexpr std::size_t kWindow = 256 * 1024;
    constexpr std::size_t kStep = 4096;
    const std::size_t length = std::strlen(needle);
    int found = 0;
    for (std::size_t offset = 0; offset + kStep <= kWindow && found < 8; offset += kStep) {
        std::uint8_t page[kStep]{};
        if (!copy_guarded(base + offset, page, kStep)) {
            break;
        }
        for (std::size_t i = 1; i + length * 2 < kStep; ++i) {
            bool ascii = true;
            bool wide = true;
            for (std::size_t k = 0; k < length; ++k) {
                ascii = ascii && page[i + k] == static_cast<std::uint8_t>(needle[k]);
                wide = wide && page[i + k * 2] == static_cast<std::uint8_t>(needle[k]) &&
                       page[i + k * 2 + 1] == 0;
            }
            if (!ascii && !wide) {
                continue;
            }
            const bool standalone =
                ascii && page[i - 1] == 0 && page[i + length] == 0;
            logger::info("asset:   \"{}\" ({}{}) at asset+0x{:X}  ->  0x{:016X}", needle,
                         wide ? "utf-16" : "ascii", standalone ? ", standalone" : ", inside a word",
                         offset + i, base + offset + i);

            const std::size_t from = i >= 48 ? i - 48 : 0;
            const std::size_t count = i + 64 < kStep ? i + 64 - from : kStep - from;
            std::string text;
            text.reserve(count);
            for (std::size_t k = 0; k < count; ++k) {
                const std::uint8_t c = page[from + k];
                text.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.');
            }
            logger::info("asset:     -48 .. +64  {}", text);
            if (++found >= 8) {
                break;
            }
        }
    }
    if (found == 0) {
        logger::info("asset:   \"{}\" is not in the first {} KB", needle, kWindow / 1024);
    }
}

// The same question asked of hashes instead of text.
//
// The literals are not in the asset as characters, which does not mean they are
// gone -- it means they became something else while the resource was built, and
// in RAGE that is nearly always a joaat. `timerMessageString` is the control:
// it is present as text, so if hashes are stored at all its hash should turn up
// too, and if it does not then this whole search is looking for the wrong shape.
void search_hash(std::uintptr_t base, const char* text) {
    constexpr std::size_t kWindow = 256 * 1024;
    constexpr std::size_t kStep = 4096;
    const std::uint32_t wanted = assetstore::joaat(text);
    int found = 0;
    for (std::size_t offset = 0; offset + kStep <= kWindow && found < 6; offset += kStep) {
        std::uint8_t page[kStep]{};
        if (!copy_guarded(base + offset, page, kStep)) {
            break;
        }
        for (std::size_t i = 0; i + 4 <= kStep; ++i) {
            std::uint32_t value = 0;
            std::memcpy(&value, page + i, sizeof(value));
            if (value != wanted) {
                continue;
            }
            const std::size_t from = i >= 32 ? i - 32 : 0;
            const std::size_t count = i + 48 < kStep ? i + 48 - from : kStep - from;
            std::string context;
            context.reserve(count);
            for (std::size_t k = 0; k < count; ++k) {
                const std::uint8_t c = page[from + k];
                context.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.');
            }
            logger::info("asset:   joaat(\"{}\") = 0x{:08X} at asset+0x{:X}{}", text, wanted,
                         offset + i, (i % 4) == 0 ? "" : " (unaligned)");
            logger::info("asset:     -32 .. +48  {}", context);
            logger::info("asset:     bytes       {}", hex(page + from, count > 48 ? 48 : count));
            if (++found >= 6) {
                break;
            }
        }
    }
    if (found == 0) {
        logger::info("asset:   joaat(\"{}\") = 0x{:08X} is not in the first 256 KB", text, wanted);
    }
}

// What the asset points at, rather than what it contains.
//
// Neither the characters nor a joaat of them are inside the asset, and the one
// remaining ordinary explanation is that a string member holds a pointer to a
// separately allocated buffer -- rage::atString is exactly that shape, and the
// buffer can be anywhere on the heap. The packfile objects behaved the same way:
// the archive's name was not in the object, it was one pointer away at +0x68.
//
// So: every aligned word in the asset that could be a pointer gets followed once
// and reported if it lands on a short, printable, null-terminated string.
void follow_pointers(std::uintptr_t base) {
    constexpr std::size_t kWindow = 64 * 1024;
    constexpr std::size_t kStep = 4096;
    int reported = 0;
    for (std::size_t offset = 0; offset + kStep <= kWindow && reported < 60; offset += kStep) {
        std::uint8_t page[kStep]{};
        if (!copy_guarded(base + offset, page, kStep)) {
            break;
        }
        for (std::size_t i = 0; i + 8 <= kStep && reported < 60; i += 8) {
            std::uintptr_t candidate = 0;
            std::memcpy(&candidate, page + i, sizeof(candidate));
            if (candidate < 0x10000 || candidate > 0x7FFFFFFFFFFF) {
                continue;
            }
            std::uint8_t target[64]{};
            if (!copy_guarded(candidate, target, sizeof(target))) {
                continue;
            }
            std::size_t length = 0;
            while (length < sizeof(target) && target[length] >= 0x20 && target[length] < 0x7F) {
                ++length;
            }
            if (length < 2 || length >= sizeof(target) || target[length] != 0) {
                continue;
            }
            logger::info("asset:   +0x{:X} -> \"{}\"", offset + i,
                         std::string(reinterpret_cast<const char*>(target), length));
            ++reported;
        }
    }
    if (reported == 0) {
        logger::info("asset:   nothing in the first 64 KB points at a string");
    }
}

// The whole process, once, for one very unusual string.
//
// Three searches have now failed to find the widget's placeholder, and every one
// of them looked in a window measured from the asset pointer -- 64 KB, then 256
// KB, then following absolute pointers out of it. What they proved is that the
// literals are not *there*, not that they are nowhere: a compiled .ymt need not
// be one contiguous block, and RAGE resources commonly address their own parts
// by relative offset, which a pointer scan discards as too small to be an
// address.
//
// So this stops guessing where and asks the address space. "12:34" is the
// deciding needle: it is the timer's own RawText placeholder, it is short but
// rare, and if it exists anywhere in the process then RawText literals survive
// as text and the region holding it is the structure to work with. If it exists
// nowhere, they do not survive at all, and no amount of further searching in
// this direction is worth a run.
//
// Reads only, skips executable images, and stops on a budget rather than
// scanning until something gives.
void sweep_process(const char* const* needles) {
    constexpr std::size_t kMaxBytes = 6ull * 1024 * 1024 * 1024;
    constexpr DWORD kMaxMilliseconds = 30 * 1000;
    constexpr int kMaxHits = 24;

    const DWORD started = GetTickCount();
    std::size_t scanned = 0;
    int hits = 0;
    std::vector<std::uint8_t> buffer;

    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    auto address = reinterpret_cast<std::uintptr_t>(info.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(info.lpMaximumApplicationAddress);

    while (address < limit && scanned < kMaxBytes && hits < kMaxHits) {
        if (GetTickCount() - started > kMaxMilliseconds) {
            logger::info("sweep: out of time after {} MB", scanned / (1024 * 1024));
            break;
        }
        MEMORY_BASIC_INFORMATION region{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &region, sizeof(region)) == 0) {
            break;
        }
        address = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;

        const bool readable = region.State == MEM_COMMIT && region.Type != MEM_IMAGE &&
                              (region.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                                 PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) != 0 &&
                              (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
        if (!readable || region.RegionSize == 0 || region.RegionSize > 512ull * 1024 * 1024) {
            continue;
        }

        buffer.resize(region.RegionSize);
        if (!copy_guarded(reinterpret_cast<std::uintptr_t>(region.BaseAddress), buffer.data(),
                          buffer.size())) {
            continue;
        }
        scanned += buffer.size();

        for (const char* const* cursor = needles; *cursor != nullptr && hits < kMaxHits; ++cursor) {
            const std::size_t length = std::strlen(*cursor);
            for (std::size_t i = 1; i + length + 1 < buffer.size() && hits < kMaxHits; ++i) {
                if (std::memcmp(buffer.data() + i, *cursor, length) != 0) {
                    continue;
                }
                if (buffer[i - 1] != 0 || buffer[i + length] != 0) {
                    continue;  // inside a longer word, which is what the last two runs found
                }
                const std::uintptr_t at =
                    reinterpret_cast<std::uintptr_t>(region.BaseAddress) + i;
                const std::size_t from = i >= 48 ? i - 48 : 0;
                const std::size_t count = i + 64 < buffer.size() ? i + 64 - from : 0;
                std::string text;
                for (std::size_t k = 0; k < count; ++k) {
                    const std::uint8_t c = buffer[from + k];
                    text.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.');
                }
                logger::info("sweep: standalone \"{}\" at 0x{:016X}  ({})", *cursor, at,
                             region.Type == MEM_PRIVATE ? "private" : "mapped");
                logger::info("sweep:   {}", text);
                ++hits;
            }
        }
    }
    logger::info("sweep: {} MB scanned, {} standalone hit(s)", scanned / (1024 * 1024), hits);
}

void inspect_asset(const Store& store, std::uintptr_t table, const char* name, std::int32_t slot,
                   const char* const* needles) {
    std::uint8_t bytes[32]{};
    std::uint8_t flag = 0;
    if (!assetstore::read_slot(store, slot, bytes, &flag)) {
        return;
    }
    const auto* asset = *reinterpret_cast<void* const*>(bytes);
    const auto references = *reinterpret_cast<const std::uint32_t*>(bytes + 8);
    std::uint32_t stream[2]{};
    const bool have =
        table != 0 && assetstore::read_stream_entry(table, store.base_index + slot, stream);

    logger::info("asset: \"{}\" slot {} -- pointer 0x{:016X}, {} reference(s), state {}", name,
                 slot, reinterpret_cast<std::uintptr_t>(asset), references,
                 have ? (stream[1] & assetstore::kStateMask) : 99);
    if (asset == nullptr || needles == nullptr) {
        return;
    }

    // Bounded, page by page, every read guarded: this is a pointer into the
    // game's heap and the size of what it points at is unknown.
    const auto base = reinterpret_cast<std::uintptr_t>(asset);
    for (const char* const* cursor = needles; *cursor != nullptr; ++cursor) {
        search_for(base, *cursor);
    }
    for (const char* const* cursor = needles; *cursor != nullptr; ++cursor) {
        search_hash(base, *cursor);
    }
    follow_pointers(base);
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
        inspect_asset(store, table, name, slot, what.needles);
    }
}


// Watch the named slots for the moment they load.
//
// Three fixed samples missed the timer widget entirely: the last one fell at
// +180 s and the session ran three minutes longer. A widget template that only
// exists while it is on screen cannot be caught by a clock, only by watching --
// the same lesson the map fill already taught, applied one level down.
struct Watched {
    std::size_t subject;
    const char* name;
    std::int32_t slot;
    bool resident;
};

DWORD WINAPI watch(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);
    while (!assetstore::populated(module_base)) {
        Sleep(5000);
    }
    Sleep(15 * 1000);

    std::vector<Watched> watched;
    for (std::size_t subject = 0; subject < sizeof(kSubjects) / sizeof(kSubjects[0]); ++subject) {
        Store store{};
        if (!assetstore::read_store(module_base + kSubjects[subject].rva, &store)) {
            continue;
        }
        for (std::size_t i = 0; i < kSubjects[subject].name_count; ++i) {
            const char* name = kSubjects[subject].names[i];
            const std::int32_t slot = assetstore::find_slot(store, assetstore::joaat(name));
            if (slot >= 0) {
                watched.push_back({subject, name, slot, false});
            }
        }
    }
    logger::info("asset: watching {} slot(s) for the moment they load", watched.size());

    std::uintptr_t table = 0;
    assetstore::read_pointer(module_base + assetstore::kStreamTable, &table);

    for (;;) {
        for (Watched& entry : watched) {
            Store store{};
            if (!assetstore::read_store(module_base + kSubjects[entry.subject].rva, &store)) {
                continue;
            }
            std::uint8_t bytes[32]{};
            std::uint8_t flag = 0;
            if (!assetstore::read_slot(store, entry.slot, bytes, &flag)) {
                continue;
            }
            const bool resident = *reinterpret_cast<void* const*>(bytes) != nullptr;
            if (resident == entry.resident) {
                continue;
            }
            entry.resident = resident;
            if (!resident) {
                logger::info("asset: \"{}\" slot {} unloaded", entry.name, entry.slot);
                continue;
            }
            inspect_asset(store, table, entry.name, entry.slot,
                          kSubjects[entry.subject].needles);
            if (kSubjects[entry.subject].needles != nullptr) {
                timermessage::sweep_now();
            }

            // Once, and only for the widget: the sweep is expensive and there is
            // exactly one question it answers.
            static bool swept = false;
            if (!swept && kSubjects[entry.subject].needles != nullptr) {
                swept = true;
                sweep_process(kSubjects[entry.subject].needles);
            }
        }
        Sleep(500);
    }
}

// Archive ids, and the objects behind them.
//
// +0x2B44ADC reads `imageArray[handle >> 16]` and calls two virtuals on what it
// finds, one of them filling a 256-byte buffer -- so the top sixteen bits of
// every binding this project reads are an index into one array of real packfile
// objects, each with a vtable of its own. That is the layer GetDevice does not
// expose: it hands back the containing device, shared between archives.
//
// The objects are read rather than the virtuals called. A formatting call would
// be shorter and would re-enter the engine from a thread it does not know about.
//
// One known pair pins whatever offset holds the name: archive 0x0047 is
// widgets.rpf, because it registered 457 entries and 457 is update_4.rpf's file
// count against the base game's 401.
constexpr std::uintptr_t kImageArray = 0x5431A20;

constexpr std::uint32_t kInterestingImages[] = {
    0x0047,  // widgets.rpf -- the anchor
    0x083D,  // the base game's clip_amb_wander.rpf, proven by the A/B run
    0x0E47,  // the patch archive that replaces the sack clip, one file in total
    0x0C57,  // all four of Micah's cloth files, and 146 files in ClothStore
    0x0AC4, 0x0AC5, 0x0AC7, 0x0AC8,  // the other large cloth contributors
};

// Anything printable and long enough to be a name, wherever it hides.
void report_strings_in(std::uintptr_t address, const char* what) {
    std::uint8_t bytes[0x100]{};
    if (!copy_guarded(address, bytes, sizeof(bytes))) {
        logger::info("image:     {} at 0x{:016X} could not be read", what, address);
        return;
    }

    std::string text;
    text.reserve(sizeof(bytes));
    for (std::uint8_t c : bytes) {
        text.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.');
    }
    logger::info("image:     {} 0x{:016X}  {}", what, address, text);

    // Every aligned word that could be a pointer to a string gets followed once.
    for (std::size_t offset = 0; offset + 8 <= sizeof(bytes); offset += 8) {
        std::uintptr_t candidate = 0;
        std::memcpy(&candidate, bytes + offset, sizeof(candidate));
        if (candidate < 0x10000 || candidate > 0x7FFFFFFFFFFF) {
            continue;
        }
        std::uint8_t target[64]{};
        if (!copy_guarded(candidate, target, sizeof(target))) {
            continue;
        }
        std::size_t length = 0;
        while (length < sizeof(target) && target[length] >= 0x20 && target[length] < 0x7F) {
            ++length;
        }
        if (length < 4 || length >= sizeof(target) || target[length] != 0) {
            continue;
        }
        logger::info("image:       +0x{:02X} -> \"{}\"", offset,
                     std::string(reinterpret_cast<const char*>(target), length));
    }
}

// Every archive the game has mounted, by id.
//
// The name sits at +0x68 in the object, learned from the one pair that was
// already proven: 0x0047 is update:/x64/data/ui/widgets.rpf, and 457 entries in
// MetaDataStore is update_4.rpf's file count against the base game's 401.
//
// Written out rather than logged: there are thousands of ids, and the useful
// thing is being able to look one up later without the game running.
constexpr std::size_t kNameOffset = 0x68;
// The first enumeration found 4329 archives and reported its highest id as
// 0x1FFF, which was the old cap rather than the end of the array.
constexpr std::uint32_t kMaxImageId = 0x8000;

bool read_name(std::uintptr_t object, std::string* out) {
    std::uintptr_t pointer = 0;
    if (!assetstore::read_pointer(object + kNameOffset, &pointer) || pointer < 0x10000) {
        return false;
    }
    std::uint8_t text[128]{};
    if (!copy_guarded(pointer, text, sizeof(text))) {
        return false;
    }
    std::size_t length = 0;
    while (length < sizeof(text) && text[length] >= 0x20 && text[length] < 0x7F) {
        ++length;
    }
    if (length < 2 || length >= sizeof(text) || text[length] != 0) {
        return false;
    }

    // An archive path, or just a string that happened to be there?
    //
    // The +0x68 pointer is a path for a packfile and something else for other
    // objects in the same array, so a run with a mod loader installed reported
    // 64 "new archives" with names like AudioMusicLevel and ConfigOnlineServices.
    // Nothing had rested on it, because every id looked up so far was a real
    // packfile -- but the count of mounted archives was inflated by it.
    const std::string candidate(reinterpret_cast<const char*>(text), length);
    if (candidate.find(":/") == std::string::npos && candidate.find(".rpf") == std::string::npos) {
        return false;
    }
    out->assign(candidate);
    return true;
}

void dump_images(std::uintptr_t array) {
    const char* local = std::getenv("LOCALAPPDATA");
    if (local == nullptr) {
        return;
    }
    const std::string path = std::string(local) + "\\RDR2.FusionFix\\archives.txt";
    FILE* file = nullptr;
    if (fopen_s(&file, path.c_str(), "w") != 0 || file == nullptr) {
        return;
    }
    std::fprintf(file, "# id\tobject\tname\n");

    std::uint32_t mounted = 0;
    std::uint32_t named = 0;
    std::uint32_t highest = 0;
    for (std::uint32_t id = 0; id < kMaxImageId; ++id) {
        std::uintptr_t object = 0;
        if (!assetstore::read_pointer(array + static_cast<std::uintptr_t>(id) * 8, &object)) {
            break;
        }
        if (object == 0) {
            continue;
        }
        ++mounted;
        highest = id;
        std::string name;
        if (read_name(object, &name)) {
            ++named;
            std::fprintf(file, "%04X\t%016llX\t%s\n", id,
                         static_cast<unsigned long long>(object), name.c_str());
        } else {
            std::fprintf(file, "%04X\t%016llX\t?\n", id,
                         static_cast<unsigned long long>(object));
        }
    }
    std::fclose(file);
    logger::info("image: {} archive(s) mounted, {} named, highest id {:04X} -- written to {}",
                 mounted, named, highest, path);
}

// The inside of a mounted archive.
//
// The rebind needs one thing it cannot get from a store: the file index a name
// had before a patch pack took it. A store keeps one slot per name and the loser
// leaves no trace, but the archive that used to own the name is still mounted
// and still holds its own table of contents.
//
// Same anchor trick as twice before: archive 0x0047 is update_4.rpf's
// widgets.rpf and holds 457 files, a number established from the outside. If a
// u32 in the packfile object equals 457, that is the entry count -- and whatever
// pointer sits beside it is the table.
constexpr std::uint32_t kWidgetsImage = 0x0047;
constexpr std::uint32_t kWidgetsFiles = 457;

void report_packfile(std::uintptr_t array, std::uint32_t id, const char* note) {
    std::uintptr_t object = 0;
    if (!assetstore::read_pointer(array + static_cast<std::uintptr_t>(id) * 8, &object) ||
        object == 0) {
        logger::info("toc: {:04X} is not mounted ({})", id, note);
        return;
    }
    std::uint8_t bytes[0x200]{};
    if (!copy_guarded(object, bytes, sizeof(bytes))) {
        logger::info("toc: {:04X} at 0x{:016X} could not be read", id, object);
        return;
    }
    std::string name;
    if (!read_name(object, &name)) {
        name = "?";
    }
    logger::info("toc: {:04X} \"{}\" at 0x{:016X}  ({})", id, name, object, note);

    // Where does the known count sit?
    for (std::size_t offset = 0; offset + 4 <= sizeof(bytes); offset += 4) {
        std::uint32_t value = 0;
        std::memcpy(&value, bytes + offset, sizeof(value));
        if (value == kWidgetsFiles || (value > 16 && value < 100000 && id != kWidgetsImage &&
                                       offset >= 0x70 && offset <= 0xC0)) {
            logger::info("toc:     +0x{:03X} = {} ({:#x})", offset, value, value);
        }
    }

    // Four lines of raw object, so a count and the pointer beside it can be seen
    // together rather than one at a time.
    for (std::size_t offset = 0x40; offset < 0xE0; offset += 0x20) {
        logger::info("toc:     +0x{:03X}  {}", offset, hex(bytes + offset, 0x20));
    }
}

void report_tocs(std::uintptr_t module_base) {
    std::uintptr_t array = 0;
    if (!assetstore::read_pointer(module_base + kImageArray, &array) || array == 0) {
        return;
    }
    report_packfile(array, kWidgetsImage, "the anchor: 457 files");
    report_packfile(array, 0x0AC5, "metapeds_cutscene_m_r -- where Micah's cloth was");
    report_packfile(array, 0x0C57, "patchPack001 component_models -- where it is now");
    report_packfile(array, 0x083D, "clip_amb_wander, the base copy");
}

void report_images(std::uintptr_t module_base) {
    std::uintptr_t array = 0;
    if (!assetstore::read_pointer(module_base + kImageArray, &array) || array == 0) {
        logger::info("image: the archive array at +0x{:X} could not be read", kImageArray);
        return;
    }
    logger::info("image: the archive array is at 0x{:016X}", array);

    // Written on every pass, not once.
    //
    // 0x0C57 -- the archive all four of Micah's cloth files bind to -- was empty
    // in the first enumeration, and so was every id from 0x0C40 to 0x0C70. That
    // region mounts on demand, so a single sweep at load time cannot name it and
    // the answer only appears while the content that needs it is in memory.
    dump_images(array);

    for (std::uint32_t id : kInterestingImages) {
        std::uintptr_t object = 0;
        if (!assetstore::read_pointer(array + static_cast<std::uintptr_t>(id) * 8, &object)) {
            logger::info("image: {:04X} -- the slot could not be read", id);
            continue;
        }
        if (object == 0) {
            logger::info("image: {:04X} -- no archive", id);
            continue;
        }
        logger::info("image: {:04X} -> 0x{:016X}", id, object);
        report_strings_in(object, "object");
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
        report_images(module_base);
        report_tocs(module_base);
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
    if (HANDLE handle =
            CreateThread(nullptr, 0, watch, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("store: watching {} store(s), reporting once they fill",
                 sizeof(kSubjects) / sizeof(kSubjects[0]));
#endif
}

}  // namespace storeprobe
