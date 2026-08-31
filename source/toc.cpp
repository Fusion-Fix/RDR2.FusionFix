#include "toc.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "assetstore.h"
#include "log.h"
#include "mem.h"

namespace toc {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// From +0x2B3DED8, the loop that registers an archive's contents at mount:
//
//     count   = packfile->vtable[0x280](packfile);
//     imageId = packfile->vtable[0x1D8](packfile);
//     handle  = (imageId << 16) | i;
//     packfile->vtable[0x2A0](packfile, handle, buffer, 0x100, 0);
constexpr std::size_t kImageIdSlot = 0x1D8;
constexpr std::size_t kCountSlot = 0x280;
constexpr std::size_t kNameSlot = 0x2A0;

constexpr std::uintptr_t kImageArray = 0x5431A20;

using ImageIdFn = std::uint32_t (*)(void*);
using CountFn = std::uint32_t (*)(void*);
using NameFn = void (*)(void*, std::uint32_t, char*, std::uint32_t, std::uint32_t);

// An archive's contents are worth naming when a name might have moved out of it.
struct Subject {
    std::uint32_t image;
    const char* why;
};

constexpr Subject kSubjects[] = {
    // The comparison that sizes the loose-file question.
    //
    // Everything this project has written so far sets an entry's "is a resource"
    // bit to zero, because the only file it ever supplied was a widget. Textures
    // and models are resources, and they are what anyone would actually want to
    // replace. What the streaming code asks about them is known by name from
    // RageOpenRDR2's fiCollection.h -- IsResource, GetCompressorId,
    // GetDatResourceInfo, GetInMemorySize -- and our own census watched those
    // slots being called. What is not known is which bits of the 24-byte entry
    // answer them.
    //
    // A resource entry beside a non-resource one answers that by subtraction.
    // 0044 is textures, 0048 is the widget archive the timer came out of, and
    // its entry 0x027 is already decoded field by field in the research notes.
    //
    // One detail makes this worth measuring rather than assuming: the interface
    // spells that method `GetDatResourceInfo(void* data, uint16_t)` -- it takes
    // the *data*. If the page layout comes out of the file's own header rather
    // than the entry, then supplying a resource is very nearly free, because a
    // file copied out of the game already carries it.
    {0x0044, "ui_startup_textures -- resources, for comparison"},

    // The widget archive the Blood Money update replaced. 457 entries against
    // the base game's 401, and it is the only one of the two the game gives an
    // image id -- so there is no base copy to point a slot back at, and the
    // timer cannot be fixed the way the sack was. What this run is for is the
    // entry index, which is the first thing a replacement would need.
    {0x0048, "update widgets -- should hold countdown_timer"},

    {0x0C57, "patchPack001 component_models -- holds Micah's cloth today"},
    {0x0AC5, "metapeds_cutscene_m_r -- the alphabetical range that held it before"},
};

// Names to watch for, and the index each one is expected at, where that is
// already known from somewhere else.
struct Wanted {
    const char* name;
    std::uint32_t image;
    std::int32_t expected;  // -1 when unknown
};

constexpr Wanted kWanted[] = {
    // ClothStore binds these four, and their indices in 0x0C57 are already read
    // out of the streaming table. Finding the same numbers by a completely
    // different route is the check that this works at all.
    {"cs_micahbell_ms1_coat_000", 0x0C57, 0x00A},
    {"cs_micahbell_ms1_hair_001", 0x0C57, 0x26E},
    {"cs_micahbell_ms1_hair_002", 0x0C57, 0x36C},
    {"cs_micahbell_ms1_hair_000", 0x0C57, 0x417},

    // The same four in the base archive, which is the whole point.
    {"cs_micahbell_ms1_coat_000", 0x0AC5, -1},
    {"cs_micahbell_ms1_hair_000", 0x0AC5, -1},
    {"cs_micahbell_ms1_hair_001", 0x0AC5, -1},
    {"cs_micahbell_ms1_hair_002", 0x0AC5, -1},
};

bool read_vtable(std::uintptr_t object, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uintptr_t*>(object);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_slot(std::uintptr_t vtable, std::size_t offset, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uintptr_t*>(vtable + offset);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The three calls, each on its own so a fault names which one faulted.
bool call_image_id(std::uintptr_t function, void* object, std::uint32_t* out) {
    __try {
        *out = reinterpret_cast<ImageIdFn>(function)(object);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool call_count(std::uintptr_t function, void* object, std::uint32_t* out) {
    __try {
        *out = reinterpret_cast<CountFn>(function)(object);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool call_name(std::uintptr_t function, void* object, std::uint32_t handle, char* buffer) {
    __try {
        buffer[0] = 0;
        reinterpret_cast<NameFn>(function)(object, handle, buffer, 0x100, 0);
        buffer[0xFF] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool contains(const char* haystack, const char* needle) {
    return std::strstr(haystack, needle) != nullptr;
}

// The entry table, read rather than called.
//
// +0x368 decompiles to four instructions and gives the whole layout away:
//
//     rax = this[0x78]                  the table
//     i   = handle & 0xFFFF             the entry index
//     rcx = rax + (i + 12) * 24         so entries are 24 bytes, from +0x110
//     *out = *(void **)(rcx)            a pointer at entry+0x10
//
// +0x290 reads a u32 at entry+0x00 and +0x298 a u64 at entry+0x08, which agrees.
// +0x318 and +0x2A0 are base-class stubs that name nothing, which is why the
// first attempt got 1257 empty buffers.
//
// And names are not there to be had in any case: RPF8 keeps hashes, not strings,
// which is why OpenIV shows hashes for these archives. That turns out not to
// matter -- an asset store is keyed by joaat too, and the four hashes wanted here
// were logged the first time ClothStore was read.
constexpr std::size_t kTableField = 0x78;
constexpr std::size_t kEntryBase = 0x110;
constexpr std::size_t kEntryStride = 24;

// Enough of them to see whether a field is constant for an archive or varies by
// file, which is the difference between a format flag and a per-entry one.
constexpr std::uint32_t kEntriesShown = 10;

struct Hunted {
    const char* name;
    std::uint32_t hash;
    std::int32_t expected_in_0C57;  // -1 when unknown
};

constexpr Hunted kHunted[] = {
    // The timer's placeholder, entry 8 in docs/ideas.md.
    //
    // Which spelling the archive stores is unknown, so all four go in: eight
    // searches over 457 entries is nothing, and guessing one and missing has
    // cost this project three separate hunts. The bare name's hash is the one
    // recorded in August, and it comes out of this joaat unchanged, which is a
    // check on both.
    {"countdown_timer", 0x75A48961, -1},
    {"countdown_timer.ymt", 0x4AECF6D9, -1},
    {"core/countdown_timer", 0x16A0C629, -1},
    {"core/countdown_timer.ymt", 0xD6B1A846, -1},

    {"cs_micahbell_ms1_coat_000", 0x016D243F, 0x00A},
    {"cs_micahbell_ms1_hair_000", 0xD713EBC7, 0x417},
    {"cs_micahbell_ms1_hair_001", 0x8505479B, 0x26E},
    {"cs_micahbell_ms1_hair_002", 0xB79EACDD, 0x36C},
};

bool read_bytes(std::uintptr_t from, std::uint8_t* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void scan_entries(std::uint32_t image, std::uintptr_t object, std::uint32_t count,
                  std::uintptr_t name_fn) {
    std::uintptr_t table = 0;
    if (!assetstore::read_pointer(object + kTableField, &table) || table == 0) {
        logger::info("toc: {:04X} -- no entry table at +0x{:X}", image, kTableField);
        return;
    }
    logger::info("toc: {:04X} entry table at 0x{:016X}, {} entries of {} bytes", image, table,
                 count, kEntryStride);

    // The first entries in full, and taken apart.
    //
    // Raw as well as decoded, because the decoding is this project's own reading
    // of the accessors and the raw bytes are what anyone would check it against.
    for (std::uint32_t i = 0; i < kEntriesShown && i < count; ++i) {
        std::uint8_t bytes[kEntryStride]{};
        if (!read_bytes(table + kEntryBase + static_cast<std::size_t>(i) * kEntryStride, bytes,
                        sizeof(bytes))) {
            continue;
        }
        std::string hex;
        for (std::uint8_t b : bytes) {
            char pair[4]{};
            std::snprintf(pair, sizeof(pair), "%02X", b);
            hex += pair;
        }
        logger::info("toc:   entry {:03X}  {}", i, hex);

        std::uint32_t name_hash = 0;
        std::uint64_t packed = 0;
        std::uint64_t in_memory = 0;
        std::memcpy(&name_hash, bytes + 0x00, sizeof(name_hash));
        std::memcpy(&packed, bytes + 0x08, sizeof(packed));
        std::memcpy(&in_memory, bytes + 0x10, sizeof(in_memory));

        const std::uint64_t on_disk = (packed & 0x0FFFFFFFull) << 4;
        const std::uint64_t offset = (packed >> 24) & 0x7FFFFFF0ull;
        const std::uint32_t compressor = static_cast<std::uint32_t>(packed >> 0x3B);

        logger::info("toc:     hash 0x{:08X}  ext 0x{:02X}  key 0x{:02X}  b6 0x{:02X}"
                     "  b7 0x{:02X} (bit0 {})",
                     name_hash, bytes[4], bytes[5], bytes[6], bytes[7], bytes[7] & 1);
        logger::info("toc:     offset {}  on disk {}  in memory {}  compressor {}", offset, on_disk,
                     in_memory, compressor);

        char name[0x100]{};
        if (name_fn != 0 &&
            call_name(name_fn, reinterpret_cast<void*>(object), (image << 16) | i, name) &&
            name[0] != 0) {
            logger::info("toc:     \"{}\"", name);
        }
    }

    // Every u32 of every entry, against every hash wanted. Which word holds the
    // name hash is not known, so the offset it is found at is part of the answer.
    std::uint32_t hits = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint8_t bytes[kEntryStride]{};
        if (!read_bytes(table + kEntryBase + static_cast<std::size_t>(i) * kEntryStride, bytes,
                        sizeof(bytes))) {
            logger::info("toc: {:04X} -- entry {:03X} could not be read, stopping", image, i);
            return;
        }
        for (std::size_t offset = 0; offset + 4 <= kEntryStride; offset += 4) {
            std::uint32_t value = 0;
            std::memcpy(&value, bytes + offset, sizeof(value));
            for (const Hunted& want : kHunted) {
                if (value != want.hash) {
                    continue;
                }
                ++hits;
                {
                    // The full entry for every hit. cs_micahbell_ms1_hair_001
                    // matches two consecutive entries in both archives, which
                    // RPF8 hashing without the extension would explain, and the
                    // bytes are what would tell the pair apart if the wrong one
                    // were ever picked.
                    std::string dump;
                    for (std::uint8_t b : bytes) {
                        char pair[4]{};
                        std::snprintf(pair, sizeof(pair), "%02X", b);
                        dump += pair;
                    }
                    logger::info("toc:     entry {:03X}  {}", i, dump);
                }
                if (image == 0x0C57 && want.expected_in_0C57 >= 0) {
                    logger::info("toc:   {:04X}:{:03X} +0x{:02X}  {}   (streaming table says"
                                 " {:03X}: {})",
                                 image, i, offset, want.name, want.expected_in_0C57,
                                 static_cast<std::int32_t>(i) == want.expected_in_0C57 ? "match"
                                                                                       : "MISMATCH");
                } else {
                    logger::info("toc:   {:04X}:{:03X} +0x{:02X}  {}", image, i, offset, want.name);
                }
            }
        }
    }
    logger::info("toc: {:04X} scanned {} entries, {} hash hit(s)", image, count, hits);
}

void enumerate(std::uintptr_t module_base, std::uintptr_t array, const Subject& subject) {
    std::uintptr_t object = 0;
    if (!assetstore::read_pointer(array + static_cast<std::uintptr_t>(subject.image) * 8,
                                  &object) ||
        object == 0) {
        logger::info("toc: {:04X} is not mounted -- {}", subject.image, subject.why);
        return;
    }

    std::uintptr_t vtable = 0;
    if (!read_vtable(object, &vtable)) {
        logger::info("toc: {:04X} -- its vtable pointer could not be read", subject.image);
        return;
    }

    // A vtable belongs to the module. Anything else means this is not the object
    // it is being treated as, and the calls below would be nonsense.
    const mem::Region module = mem::main_module();
    if (!module.contains(vtable)) {
        logger::info("toc: {:04X} -- vtable 0x{:016X} is outside RDR2.exe, not calling",
                     subject.image, vtable);
        return;
    }

    logger::info("toc: {:04X} object 0x{:016X}, vtable +0x{:X}", subject.image, object,
                 vtable - module.base);

    std::uintptr_t image_id_fn = 0;
    std::uintptr_t count_fn = 0;
    std::uintptr_t name_fn = 0;
    if (!read_slot(vtable, kImageIdSlot, &image_id_fn) ||
        !read_slot(vtable, kCountSlot, &count_fn) || !read_slot(vtable, kNameSlot, &name_fn)) {
        logger::info("toc: {:04X} -- its vtable could not be read", subject.image);
        return;
    }

    logger::info("toc:   +0x1D8 -> +0x{:X}   +0x280 -> +0x{:X}   +0x2A0 -> +0x{:X}",
                 image_id_fn - module.base, count_fn - module.base, name_fn - module.base);

    // The gate. Ask the object the one thing already known about it.
    std::uint32_t reported = 0;
    if (!call_image_id(image_id_fn, reinterpret_cast<void*>(object), &reported)) {
        logger::info("toc: {:04X} -- the image-id call faulted, stopping", subject.image);
        return;
    }
    if (reported != subject.image) {
        logger::info("toc: {:04X} -- the object says it is {:04X}, stopping", subject.image,
                     reported);
        return;
    }

    std::uint32_t count = 0;
    if (!call_count(count_fn, reinterpret_cast<void*>(object), &count)) {
        logger::info("toc: {:04X} -- the count call faulted, stopping", subject.image);
        return;
    }
    if (count == 0 || count > 200000) {
        logger::info("toc: {:04X} -- reports {} entries, which is not believable", subject.image,
                     count);
        return;
    }
    logger::info("toc: {:04X} confirms its id and reports {} entries -- {}", subject.image, count,
                 subject.why);

    scan_entries(subject.image, object, count, name_fn);
}

DWORD WINAPI run(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);

    // Late, and once. The archives worth reading only mount while the content
    // that needs them is in memory, and nothing here should be competing with a
    // load for the same objects.
    while (!assetstore::populated(module_base)) {
        Sleep(5000);
    }
    Sleep(60 * 1000);

    std::uintptr_t array = 0;
    if (!assetstore::read_pointer(module_base + kImageArray, &array) || array == 0) {
        logger::info("toc: the archive array could not be read");
        return 0;
    }
    for (const Subject& subject : kSubjects) {
        enumerate(module_base, array, subject);
    }
    return 0;
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_PROBES
    (void)module_base;
#else
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("toc: RDR2.exe is {} and these offsets are only known for {} -- not calling",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }
    if (HANDLE handle =
            CreateThread(nullptr, 0, run, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("toc: will name the contents of {} archive(s) a minute after the stores fill",
                 sizeof(kSubjects) / sizeof(kSubjects[0]));
#endif
}

}  // namespace toc
