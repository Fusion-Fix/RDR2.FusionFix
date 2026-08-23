#include "datafiles.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mem.h"

namespace datafiles {
namespace {

// The function that resolves every filename in a parsed content.xml.
//
// A hard offset, like the boot flow's parser and for the same reason: RDR2 is
// Arxan-packed, so a signature cannot be written honestly from one build. The
// version is checked and the hook stays out if it does not match.
constexpr std::uintptr_t kResolveFileNames = 0xE3BAB4;
constexpr const char* kKnownVersion = "1.0.1491.50";

using ResolveFn = void (*)(void*, void*);
ResolveFn g_original = nullptr;

// What each setting declines.
//
// Both spellings are matched: the hook runs after the original, so names are
// normally rewritten by then, but a name that did not match the rewriter's
// prefix is left as authored.
struct Decline {
    const char* resolved;
    const char* authored;
    const char* why;
};

std::vector<Decline> g_declines;

// content.xml, as the resolver walks it. Recovered from that function's loop
// bounds -- see docs/research/README.md.
constexpr std::size_t kChangeSets = 0x10;      // pointer; u16 count at +8
constexpr std::size_t kChangeSetStride = 0x90;
constexpr std::size_t kListsInChangeSet[] = {0x10, 0x20, 0x30};
constexpr std::size_t kTopLevelLists[] = {0x20, 0x30, 0x40};
constexpr std::size_t kEntryStride = 0x10;     // char* at +0, u16 at +8

std::atomic<unsigned long long> g_removed{0};

template <typename T>
bool read(std::uintptr_t address, T& out) {
    __try {
        std::memcpy(&out, reinterpret_cast<const void*>(address), sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Copies a NUL-terminated string out of the game's memory.
//
// Deliberately free of anything with a destructor: MSVC will not compile __try
// in a function that needs unwinding, and the guard is the point here -- the
// pointer comes from a structure whose layout we inferred.
bool copy_text(std::uintptr_t text, char* out, std::size_t capacity) {
    __try {
        const char* source = reinterpret_cast<const char*>(text);
        std::size_t i = 0;
        for (; i + 1 < capacity && source[i] != 0; ++i) {
            out[i] = source[i];
        }
        out[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The entry's filename, or an empty string if it cannot be read.
std::string entry_name(std::uintptr_t entry) {
    std::uintptr_t text = 0;
    if (!read(entry, text) || text == 0) {
        return {};
    }
    char buffer[512]{};
    if (!copy_text(text, buffer, sizeof(buffer))) {
        return {};
    }
    return std::string(buffer);
}

const Decline* declined(const std::string& name) {
    for (const Decline& decline : g_declines) {
        if (name == decline.resolved || name == decline.authored) {
            return &decline;
        }
    }
    return nullptr;
}

// Takes one entry out of a list: shift the tail down, then shorten the count.
//
// The string itself is left alone. Freeing memory this plugin did not allocate
// would be the one way to turn a tidy omission into a crash.
bool remove_at(std::uintptr_t array_field, std::uint16_t count, std::uint16_t index) {
    std::uintptr_t first = 0;
    if (!read(array_field, first) || first == 0 || index >= count) {
        return false;
    }
    __try {
        const std::size_t tail = static_cast<std::size_t>(count - index - 1) * kEntryStride;
        if (tail > 0) {
            std::memmove(reinterpret_cast<void*>(first + static_cast<std::size_t>(index) * kEntryStride),
                         reinterpret_cast<const void*>(first + static_cast<std::size_t>(index + 1) * kEntryStride),
                         tail);
        }
        const std::uint16_t shorter = static_cast<std::uint16_t>(count - 1);
        std::memcpy(reinterpret_cast<void*>(array_field + 8), &shorter, sizeof(shorter));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Walks one list and removes whatever this plugin was told to decline.
void sweep(std::uintptr_t array_field, const char* where) {
    std::uintptr_t first = 0;
    std::uint16_t count = 0;
    if (!read(array_field, first) || !read(array_field + 8, count) || first == 0 || count == 0) {
        return;
    }
    if (count > 4096) {
        return;  // not a list we understand; leave it alone
    }

    for (std::uint16_t i = 0; i < count;) {
        const std::string name = entry_name(first + static_cast<std::size_t>(i) * kEntryStride);
        const Decline* hit = declined(name);
        if (hit == nullptr) {
            ++i;
            continue;
        }
        logger::info("datafiles: {} [{}] \"{}\"", where, i, name);
        if (!remove_at(array_field, count, i)) {
            logger::info("datafiles:   could not remove it -- leaving the list untouched");
            return;
        }
        logger::info("datafiles:   removed -- {}", hit->why);
        g_removed.fetch_add(1, std::memory_order_relaxed);
        --count;
        if (!read(array_field, first)) {
            return;
        }
    }
}

void resolve_detour(void* content, void* setup) {
    g_original(content, setup);

    if (g_declines.empty() || content == nullptr) {
        return;
    }

    const auto base = reinterpret_cast<std::uintptr_t>(content);
    __try {
        for (std::size_t offset : kTopLevelLists) {
            sweep(base + offset, "data file");
        }

        std::uintptr_t sets = 0;
        std::uint16_t set_count = 0;
        if (read(base + kChangeSets, sets) && read(base + kChangeSets + 8, set_count) &&
            sets != 0 && set_count <= 4096) {
            for (std::uint16_t i = 0; i < set_count; ++i) {
                const std::uintptr_t record = sets + static_cast<std::size_t>(i) * kChangeSetStride;
                for (std::size_t offset : kListsInChangeSet) {
                    sweep(record + offset, "change set entry");
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logger::info("datafiles: fault while sweeping -- the layout is not what was expected");
    }
}

}  // namespace

void init(std::uintptr_t module_base, bool restore_sack_animation) {
    g_declines.clear();

    if (restore_sack_animation) {
        g_declines.push_back(
            {"dlc_content_extra_platform:/anim/ingame/clip_amb_wander.rpf",
             "dlc_content_extra:/%PLATFORM%/anim/ingame/clip_amb_wander.rpf",
             "the base game's sack carry animation stands"});
    }

    if (g_declines.empty()) {
        return;
    }

    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("datafiles: RDR2.exe is {} and the resolver's address is only known for {}"
                     " -- not hooking",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }

    auto* target = reinterpret_cast<void*>(module_base + kResolveFileNames);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&resolve_detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("datafiles: hooking the filename resolver failed");
        return;
    }
    logger::info("datafiles: resolver hooked, {} file(s) will be declined", g_declines.size());
    for (const Decline& decline : g_declines) {
        logger::info("datafiles:   {}", decline.resolved);
    }
}

}  // namespace datafiles
