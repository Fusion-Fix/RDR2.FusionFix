#include "packprobe.h"

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

#include "assetstore.h"
#include "log.h"
#include "mem.h"

namespace packprobe {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";
constexpr std::uintptr_t kImageArray = 0x5431A20;

// The three already named in toc.cpp, so the census has known landmarks in it.
// If these do not show up as called, the instance being watched is not being
// streamed from and the run says nothing.
constexpr std::size_t kImageIdSlot = 0x1D8;
constexpr std::size_t kCountSlot = 0x280;
constexpr std::size_t kNameSlot = 0x2A0;

// 0x2A0 is already known to be in use, so the table is at least 85 entries. 160
// is room to spare without walking far into whatever follows it.
constexpr std::size_t kMaxSlots = 160;

constexpr std::size_t kStubBytes = kStubSize;

// Archives to instrument, chosen for being certain to see traffic rather than
// for being interesting. Any one of them answering is enough.
struct Subject {
    std::uint32_t image;
    const char* why;
};

constexpr Subject kSubjects[] = {
    {0x085B, "platform clip_mech_inventory -- eating, satchel, camp chores"},
    {0x0830, "platform clip_amb_camp -- camp scenes"},
    {0x0C57, "patchPack001 component_models -- cloth, loads in cutscenes"},
};

struct Watched {
    std::uint32_t image = 0;
    std::uintptr_t object = 0;
    std::uintptr_t original_vtable = 0;
    std::uintptr_t counters = 0;
    std::uintptr_t originals = 0;
    std::size_t slots = 0;
};

std::vector<Watched> g_watched;

bool read_pointer_at(std::uintptr_t from, std::uintptr_t* out) {
    return assetstore::read_pointer(from, out);
}

// How many entries of this vtable are function pointers into the image?
//
// A vtable is not terminated, so the end has to be inferred. Anything that is
// not a pointer into an executable section of RDR2.exe is past it, which stops
// on the first piece of data that follows, whatever that turns out to be.
std::size_t measure_vtable(std::uintptr_t vtable,
                           const std::vector<mem::NamedRegion>& sections) {
    std::size_t count = 0;
    for (; count < kMaxSlots; ++count) {
        std::uintptr_t entry = 0;
        if (!read_pointer_at(vtable + count * 8, &entry) || entry == 0) {
            break;
        }
        bool inside = false;
        for (const auto& [name, region] : sections) {
            if (region.contains(entry)) {
                inside = true;
                break;
            }
        }
        if (!inside) {
            break;
        }
    }
    return count;
}

// One block holding everything, so every displacement below is a short hop
// inside it and nothing has to reach further than a rel32 can carry.
//
//   counters[slots]   8 bytes each, incremented with LOCK, because streaming
//                     runs on more than one thread and a plain increment would
//                     quietly undercount
//   originals[slots]  where each stub jumps
//   stubs[slots]      16 bytes each
//   vtable[slots]     the copy the instance is given
bool instrument(Watched& out, std::uintptr_t vtable, std::size_t slots) {
    const std::size_t counters_bytes = slots * 8;
    const std::size_t originals_bytes = slots * 8;
    const std::size_t stubs_bytes = slots * kStubBytes;
    const std::size_t vtable_bytes = slots * 8;
    const std::size_t total = counters_bytes + originals_bytes + stubs_bytes + vtable_bytes;

    auto* block = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, total, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (block == nullptr) {
        return false;
    }
    std::memset(block, 0, total);

    const auto base = reinterpret_cast<std::uintptr_t>(block);
    const std::uintptr_t counters = base;
    const std::uintptr_t originals = counters + counters_bytes;
    const std::uintptr_t stubs = originals + originals_bytes;
    const std::uintptr_t copy = stubs + stubs_bytes;

    for (std::size_t i = 0; i < slots; ++i) {
        std::uintptr_t entry = 0;
        if (!read_pointer_at(vtable + i * 8, &entry)) {
            VirtualFree(block, 0, MEM_RELEASE);
            return false;
        }
        std::memcpy(reinterpret_cast<void*>(originals + i * 8), &entry, sizeof(entry));

        const std::uintptr_t stub_address = stubs + i * kStubBytes;
        write_stub(reinterpret_cast<unsigned char*>(stub_address), stub_address, counters + i * 8,
                   originals + i * 8);

        std::memcpy(reinterpret_cast<void*>(copy + i * 8), &stub_address, sizeof(stub_address));
    }

    FlushInstructionCache(GetCurrentProcess(), block, total);

    out.original_vtable = vtable;
    out.counters = counters;
    out.originals = originals;
    out.slots = slots;

    // Last, because from here the game is running our stubs.
    std::memcpy(reinterpret_cast<void*>(out.object), &copy, sizeof(copy));
    return true;
}

void install(std::uintptr_t array, const Subject& subject) {
    std::uintptr_t object = 0;
    if (!read_pointer_at(array + static_cast<std::uintptr_t>(subject.image) * 8, &object) ||
        object == 0) {
        logger::info("packprobe: {:04X} is not mounted -- {}", subject.image, subject.why);
        return;
    }
    std::uintptr_t vtable = 0;
    if (!read_pointer_at(object, &vtable)) {
        return;
    }
    const mem::Region module = mem::main_module();
    if (!module.contains(vtable)) {
        logger::info("packprobe: {:04X} -- its vtable is outside RDR2.exe, leaving it alone",
                     subject.image);
        return;
    }

    const std::size_t slots = measure_vtable(vtable, mem::executable_sections(module));
    if (slots * 8 <= kNameSlot) {
        logger::info("packprobe: {:04X} -- the table stops after {} slot(s), but +0x2A0 is known",
                     subject.image, slots);
        logger::info("packprobe:   to be in use, so this is not the object it looks like");
        return;
    }

    Watched watched;
    watched.image = subject.image;
    watched.object = object;
    if (!instrument(watched, vtable, slots)) {
        logger::info("packprobe: {:04X} -- could not build the counting table", subject.image);
        return;
    }
    g_watched.push_back(watched);
    logger::info("packprobe: {:04X} watched -- {} vtable slot(s), vtable +0x{:X}   {}",
                 subject.image, slots, vtable - module.base, subject.why);
}

const char* landmark(std::size_t offset) {
    if (offset == kImageIdSlot) {
        return "  <- image id";
    }
    if (offset == kCountSlot) {
        return "  <- entry count";
    }
    if (offset == kNameSlot) {
        return "  <- name of entry n";
    }
    return "";
}

void report(std::uintptr_t module_base) {
    for (const Watched& watched : g_watched) {
        std::size_t used = 0;
        unsigned long long total = 0;
        for (std::size_t i = 0; i < watched.slots; ++i) {
            std::uintptr_t count = 0;
            if (read_pointer_at(watched.counters + i * 8, &count) && count != 0) {
                ++used;
                total += count;
            }
        }
        if (used == 0) {
            logger::info("packprobe: {:04X} -- nothing called on it yet", watched.image);
            continue;
        }
        logger::info("");
        logger::info("packprobe: {:04X} -- {} of {} slot(s) called, {} call(s) in total",
                     watched.image, used, watched.slots, total);
        for (std::size_t i = 0; i < watched.slots; ++i) {
            std::uintptr_t count = 0;
            std::uintptr_t original = 0;
            if (!read_pointer_at(watched.counters + i * 8, &count) || count == 0) {
                continue;
            }
            read_pointer_at(watched.originals + i * 8, &original);
            logger::info("packprobe:   +0x{:03X}  ->  module +0x{:X}   {} call(s){}", i * 8,
                         original - module_base, count, landmark(i * 8));
        }
    }
}

DWORD WINAPI run(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);

    while (!assetstore::populated(module_base)) {
        Sleep(5000);
    }
    Sleep(20 * 1000);

    std::uintptr_t array = 0;
    if (!read_pointer_at(module_base + kImageArray, &array) || array == 0) {
        logger::info("packprobe: the archive array could not be read");
        return 0;
    }
    for (const Subject& subject : kSubjects) {
        install(array, subject);
    }
    if (g_watched.empty()) {
        logger::info("packprobe: nothing to watch");
        return 0;
    }

    for (;;) {
        Sleep(30 * 1000);
        report(module_base);
    }
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_PROBES
    (void)module_base;
#else
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("packprobe: RDR2.exe is {} and these offsets are only known for {}",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }
    if (HANDLE handle =
            CreateThread(nullptr, 0, run, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("packprobe: will count what the game calls on a mounted archive");
#endif
}

}  // namespace packprobe
