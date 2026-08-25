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
// A DLC entry, and the base game's own copy of the same archive.
//
// The pack's entry is pointed at the base file instead of being taken off the
// list. Removing it was tried first and broke the load outright: something holds
// positions into these arrays, so shortening one is not survivable.
struct Redirect {
    const char* from;  // as it reads once %PLATFORM% has been resolved
    const char* to;    // the base game's device path for the same archive
    const char* why;
};

std::vector<Redirect> g_redirects;

// content.xml, as the resolver walks it. Recovered from that function's loop
// bounds -- see docs/research/README.md.
constexpr std::size_t kChangeSets = 0x10;      // pointer; u16 count at +8
constexpr std::size_t kChangeSetStride = 0x90;
constexpr std::size_t kListsInChangeSet[] = {0x10, 0x20, 0x30};
constexpr std::size_t kTopLevelLists[] = {0x20, 0x30, 0x40};
constexpr std::size_t kEntryStride = 0x10;     // char* at +0, u16 at +8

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

const Redirect* redirect_for(const std::string& name) {
    for (const Redirect& redirect : g_redirects) {
        if (name == redirect.from) {
            return &redirect;
        }
    }
    return nullptr;
}

// Overwrites the entry's filename in place.
//
// The string object is RAGE's atString: `char*` at +0, `u16` length at +8,
// `u16` capacity at +0x0A. `FUN_7ff6776b6714` is where that was read off. A
// shorter replacement therefore needs no allocation -- write the bytes, add the
// terminator, correct the length, leave the capacity alone.
bool rewrite_entry(std::uintptr_t entry, const char* text) {
    std::uintptr_t data = 0;
    std::uint16_t length = 0;
    std::uint16_t capacity = 0;
    if (!read(entry, data) || !read(entry + 8, length) || !read(entry + 10, capacity)) {
        return false;
    }
    const std::size_t wanted = std::strlen(text);
    if (data == 0 || wanted + 1 > capacity) {
        return false;  // would have to reallocate, which is not ours to do
    }
    __try {
        std::memcpy(reinterpret_cast<void*>(data), text, wanted + 1);
        const auto shorter = static_cast<std::uint16_t>(wanted);
        std::memcpy(reinterpret_cast<void*>(entry + 8), &shorter, sizeof(shorter));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Reports one list, entry by entry.
//
// Removing an entry was tried on 2026-08-23 and broke the game: taking the
// clip_amb_wander name out made the load fail with the engine's own
// "Unknown error FFFFFFFF". It was found at index 4 of a list this code called
// top level, and index 4 is exactly where clip_amb_wander.rpf sits in
// DLC_CONTENT_EXTRA_ANIM's filesToEnable -- so the layout assumed here is wrong,
// and something evidently holds positions into these lists.
//
// So: read everything, change nothing, until the structure is actually known.
void sweep(std::uintptr_t array_field) {
    std::uintptr_t first = 0;
    std::uint16_t count = 0;
    if (!read(array_field, first) || !read(array_field + 8, count)) {
        return;
    }
    if (first == 0 || count == 0 || count > 4096) {
        return;
    }
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::string name = entry_name(first + static_cast<std::size_t>(i) * kEntryStride);
        if (name.empty()) {
            continue;
        }
        const Redirect* redirect = redirect_for(name);
        if (redirect == nullptr) {
            continue;
        }
        const std::uintptr_t entry = first + static_cast<std::size_t>(i) * kEntryStride;
        logger::info("datafiles: [{}] {}", i, name);
        if (rewrite_entry(entry, redirect->to)) {
            logger::info("datafiles:   -> {}   ({})", redirect->to, redirect->why);
        } else {
            logger::info("datafiles:   could not rewrite it -- left as it was");
        }
    }
}

void resolve_detour(void* content, void* setup) {
    g_original(content, setup);

    if (g_redirects.empty() || content == nullptr) {
        return;
    }

    const auto base = reinterpret_cast<std::uintptr_t>(content);
    __try {
        for (std::size_t offset : kTopLevelLists) {
            sweep(base + offset);
        }

        std::uintptr_t sets = 0;
        std::uint16_t set_count = 0;
        if (read(base + kChangeSets, sets) && read(base + kChangeSets + 8, set_count) &&
            sets != 0 && set_count <= 4096) {
            for (std::uint16_t i = 0; i < set_count; ++i) {
                const std::uintptr_t record = sets + static_cast<std::size_t>(i) * kChangeSetStride;
                for (std::size_t offset : kListsInChangeSet) {
                    sweep(record + offset);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logger::info("datafiles: fault while reading -- the layout is not what was expected");
    }
}

}  // namespace

void init(std::uintptr_t module_base, bool enabled) {
    g_redirects.clear();
    if (!enabled) {
        logger::info("datafiles: redirects disabled by DataFileRedirects = false"
                     " -- the sack animation will be the patched one");
        return;
    }
    g_redirects.push_back({"dlc_content_extra_platform:/anim/ingame/clip_amb_wander.rpf",
                           "platform:/anim/ingame/clip_amb_wander.rpf",
                           "the base game's sack carry animation stands"});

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
    logger::info("datafiles: resolver hooked, {} redirect(s)", g_redirects.size());
    for (const Redirect& redirect : g_redirects) {
        logger::info("datafiles:   {}", redirect.from);
        logger::info("datafiles:     -> {}", redirect.to);
    }
}

}  // namespace datafiles
