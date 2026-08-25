#include "toc.h"

#include <windows.h>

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

    // Not the whole archive any more.
    //
    // 1257 calls to +0x2A0 wrote nothing and faulted never, so that slot is not
    // the name formatter -- re-reading its call site, the caller returns a
    // separate out-parameter built by +0x368, and +0x2A0 only fills a scratch
    // buffer along the way. Until the right slot is known from its decompiled
    // body rather than from its call site, this tries eight entries, not
    // thousands.
    constexpr std::uint32_t kTrial = 8;
    char buffer[0x100]{};
    std::uint32_t named = 0;
    std::uint32_t faults = 0;
    const std::uint32_t limit = count < kTrial ? count : kTrial;
    for (std::uint32_t i = 0; i < limit; ++i) {
        const std::uint32_t handle = (subject.image << 16) | i;
        if (!call_name(name_fn, reinterpret_cast<void*>(object), handle, buffer)) {
            if (++faults > 8) {
                logger::info("toc: {:04X} -- too many faults, stopping at entry {}", subject.image,
                             i);
                return;
            }
            continue;
        }
        if (buffer[0] == 0) {
            continue;
        }
        ++named;

        logger::info("toc:   {:04X}:{:03X}  {}", subject.image, i, buffer);
        for (const Wanted& want : kWanted) {
            if (want.image != subject.image || !contains(buffer, want.name)) {
                continue;
            }
            if (want.expected >= 0) {
                logger::info("toc:   {:04X}:{:03X}  {}   (expected {:03X}: {})", subject.image, i,
                             buffer, want.expected,
                             static_cast<std::int32_t>(i) == want.expected ? "match" : "MISMATCH");
            } else {
                logger::info("toc:   {:04X}:{:03X}  {}", subject.image, i, buffer);
            }
        }
    }
    logger::info("toc: {:04X} done -- {} of {} tried entries named, {} fault(s)", subject.image,
                 named, limit, faults);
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
