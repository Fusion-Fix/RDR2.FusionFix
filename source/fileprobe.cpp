#include "fileprobe.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "assetstore.h"
#include "log.h"
#include "mem.h"
#include "rpf8.h"

namespace fileprobe {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// From RageOpenRDR2, checked against this build: each matches exactly once.
constexpr const char* kOpenBulkSig =
    "40 53 48 81 EC ? ? ? ? 49 8B D8 48 8D 4C 24 ? 4C 8B C2 BA ? ? ? ? E8 ? ? ? ? 48 83 64 24";
constexpr const char* kGetFileSizeSig =
    "48 81 EC ? ? ? ? 4C 8B C2 48 8D 4C 24 ? BA ? ? ? ? E8 ? ? ? ? 48 8B C8 4C 8D 44 24 ? 33 D2 "
    "FF 15 ? ? ? ? 85 C0 75 ? 33 C0 EB ? 8B 44 24 3C";
constexpr const char* kGetFileTimeSig =
    "48 81 EC ? ? ? ? 4C 8B C2 48 8D 4C 24 ? BA ? ? ? ? E8 ? ? ? ? 48 8B C8 4C 8D 44 24 ? 33 D2 "
    "FF 15 ? ? ? ? 85 C0 75 ? 33 C0 EB ? 8B 44 24 38";
constexpr const char* kGetAttributesSig =
    "48 89 5C 24 ? 57 48 81 EC ? ? ? ? 4C 8B C2 48 8D 4C 24 ? BA ? ? ? ? E8 ? ? ? ? 48 8B C8";

// Ours, from the decompilation rather than from a signature: the one call site
// RageOpenRDR2's own ParseHeader signature resolves to.
constexpr std::uintptr_t kParseHeader = 0x25B260C;

// Everything full width. A byte-sized argument declared as `int` truncated a
// register and crashed the game once in this project already.
using OpenBulkFn = std::uintptr_t (*)(std::uintptr_t, const char*, std::uintptr_t);
using PathQueryFn = std::uintptr_t (*)(std::uintptr_t, const char*);
using ParseHeaderFn = std::uintptr_t (*)(std::uintptr_t, const char*, std::uintptr_t,
                                         std::uintptr_t, std::uintptr_t, std::uintptr_t);

OpenBulkFn g_open_bulk = nullptr;
PathQueryFn g_get_size = nullptr;
PathQueryFn g_get_time = nullptr;
PathQueryFn g_get_attributes = nullptr;
ParseHeaderFn g_parse_header = nullptr;

// What to answer with, and for which path. Empty means run one: watch only.
std::string g_substitute_for;
std::string g_substitute_with;

// Paths are logged once each. The game asks for the same handful thousands of
// times and a log of that is not a map, it is noise.
std::mutex g_seen_lock;
std::unordered_set<std::string> g_seen;
std::atomic<unsigned long long> g_asked{0};

constexpr std::size_t kMaxLogged = 400;

void note(const char* what, const char* path) {
    if (path == nullptr) {
        return;
    }
    g_asked.fetch_add(1, std::memory_order_relaxed);

    std::string key(what);
    key += ' ';
    key += path;

    {
        const std::lock_guard<std::mutex> lock(g_seen_lock);
        if (g_seen.size() >= kMaxLogged || !g_seen.insert(key).second) {
            return;
        }
    }
    logger::info("fileprobe: {} {}", what, path);
}

// Only ever an exact match, and only for the one path the marker names.
//
// RageOpenRDR2 prepends `mods/` to everything and asks the filesystem whether
// the result exists, which is the right design for a loader and the wrong one
// for an experiment: it would substitute things nobody asked it to and any
// crash would be unattributable.
const char* substitute(const char* path) {
    if (path == nullptr || g_substitute_for.empty()) {
        return path;
    }
    if (g_substitute_for != path) {
        return path;
    }
    return g_substitute_with.c_str();
}

std::uintptr_t open_bulk_detour(std::uintptr_t device, const char* path, std::uintptr_t out) {
    note("OpenBulk", path);
    return g_open_bulk(device, substitute(path), out);
}

std::uintptr_t get_size_detour(std::uintptr_t device, const char* path) {
    note("GetFileSize", path);
    return g_get_size(device, substitute(path));
}

std::uintptr_t get_time_detour(std::uintptr_t device, const char* path) {
    note("GetFileTime", path);
    return g_get_time(device, substitute(path));
}

std::uintptr_t get_attributes_detour(std::uintptr_t device, const char* path) {
    note("GetAttributes", path);
    return g_get_attributes(device, substitute(path));
}

// Question two: is the thing we mounted an archive, or only a parsed header?
//
// Mounting means the loop at +0x2B3DED8 walked the entries and handed each one
// `(imageId << 16) | i`. If our archive got an image id, a store slot can be
// pointed at it -- and that half already ships, twice. If it did not, "accepted"
// and "mounted" are different words and it is worth knowing early.
//
// The object is `param_1`, and only the table pointer is indexed.
//
// I got this wrong in the first version and the run said so: "vtable is outside
// RDR2.exe". ParseHeader stores the table at `param_6 * 8 + param_1 + 0x78`, and
// I read that as the object being at `param_1 + param_6 * 8`. It is not -- every
// other field in that function is taken from `param_1` directly: `+0x10`,
// `+0x18`, `+0x30`, `+0x88`. So `+0x78` is an *array of table pointers* on one
// object, indexed by the last argument, and the object itself is `param_1`.
//
// Second time this one argument has cost a run. The first was ignoring it and
// reading `self + 0x78`, which made every nested archive unreadable; this was
// over-applying the correction.
//
// Identified by what it says about itself rather than by its path: the path
// arrives here in `platform:/...` form while the substitution is keyed on the
// filesystem one, and only our archive reports key 0x00FF with a single entry.
// `shaders_x64.rpf` is the other 0xFF archive and has four; `rowpack_0.rpf` has
// one entry but a real key.
std::atomic<std::uintptr_t> g_ours_object{0};
std::uintptr_t g_module_base = 0;

// The three toc.cpp established, in byte offsets rather than indices.
constexpr std::size_t kImageIdSlot = 0x1D8;
constexpr std::size_t kCountSlot = 0x280;

using ImageIdFn = std::uint32_t (*)(void*);
using CountFn = std::uint32_t (*)(void*);

bool call_u32(std::uintptr_t function, void* object, std::uint32_t* out) {
    __try {
        *out = reinterpret_cast<CountFn>(function)(object);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

DWORD WINAPI ask_the_object(LPVOID) {
    // Late enough that mounting has finished, early enough to be in the same
    // session as the ParseHeader line it follows up on.
    Sleep(45 * 1000);

    const std::uintptr_t object = g_ours_object.load(std::memory_order_relaxed);
    if (object == 0) {
        logger::info("fileprobe: our archive was never parsed this run -- nothing to ask");
        return 0;
    }

    std::uintptr_t vtable = 0;
    if (!assetstore::read_pointer(object, &vtable)) {
        logger::info("fileprobe: our archive's vtable pointer could not be read");
        return 0;
    }
    const mem::Region module = mem::main_module();
    if (!module.contains(vtable)) {
        logger::info("fileprobe: our archive's vtable is outside RDR2.exe -- not calling");
        return 0;
    }

    std::uintptr_t count_fn = 0;
    std::uintptr_t id_fn = 0;
    if (!assetstore::read_pointer(vtable + kCountSlot, &count_fn) ||
        !assetstore::read_pointer(vtable + kImageIdSlot, &id_fn)) {
        logger::info("fileprobe: our archive's vtable could not be read");
        return 0;
    }

    // The count first, because we already know the answer. A wrong object or a
    // wrong calling convention then shows up as a mismatched integer rather than
    // as a crash inside the call after it.
    std::uint32_t count = 0;
    if (!call_u32(count_fn, reinterpret_cast<void*>(object), &count)) {
        logger::info("fileprobe: asking our archive for its entry count faulted");
        return 0;
    }
    if (count != 1) {
        logger::info("fileprobe: our archive reports {} entries, not 1 -- wrong object, stopping",
                     count);
        return 0;
    }

    std::uint32_t image = 0;
    if (!call_u32(id_fn, reinterpret_cast<void*>(object), &image)) {
        logger::info("fileprobe: asking our archive for its image id faulted");
        return 0;
    }
    logger::info("fileprobe: our archive answers as image {:04X} with {} entry", image, count);

    // And the proof it is registered rather than merely willing to say so: the
    // game's own image array should point back at this object under that id.
    constexpr std::uintptr_t kImageArray = 0x5431A20;
    std::uintptr_t array = 0;
    std::uintptr_t registered = 0;
    if (assetstore::read_pointer(g_module_base + kImageArray, &array) && array != 0 &&
        assetstore::read_pointer(array + static_cast<std::uintptr_t>(image) * 8, &registered)) {
        if (registered == object) {
            logger::info("fileprobe:   and the image array holds it at that id -- it is mounted,");
            logger::info("fileprobe:   so a store slot can be pointed at ({:04X} << 16) | 0", image);
        } else {
            logger::info("fileprobe:   but the image array holds 0x{:016X} at that id, not us",
                         registered);
        }
    }
    return 0;
}

bool read_pointer_guarded(std::uintptr_t from, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<std::uintptr_t*>(from);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Separate, and only PODs in it: MSVC refuses __try in a function that also has
// objects needing unwinding, and the detour below builds log strings.
bool read_table_fields(std::uintptr_t self, std::uintptr_t which, std::uint16_t* key,
                       std::uint32_t* count) {
    __try {
        // Not `self + 0x78`. ParseHeader computes `lVar10 = param_6 * 8 + param_1`
        // and stores the table at `lVar10 + 0x78`, so the last argument selects a
        // sub-object. Run one read 798 of 4768 calls as "table not readable"
        // purely because of this, and every one of them was a nested archive.
        const std::uintptr_t table = *reinterpret_cast<std::uintptr_t*>(self + which * 8 + 0x78);
        if (table == 0) {
            return false;
        }
        *count = *reinterpret_cast<std::uint32_t*>(table + 4);
        *key = *reinterpret_cast<std::uint16_t*>(table + 0x0C);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The whole point of the exercise.
//
// Logs what the archive said about itself and what the game decided. The key id
// and entry count come out of the header the function is about to read, so they
// are read afterwards, from the object, rather than guessed beforehand.
std::uintptr_t parse_header_detour(std::uintptr_t self, const char* path, std::uintptr_t read_header,
                                   std::uintptr_t custom_header, std::uintptr_t info,
                                   std::uintptr_t last) {
    const std::uintptr_t result =
        g_parse_header(self, path, read_header, custom_header, info, last);

    std::uint32_t count = 0;
    std::uint16_t key = 0;
    const bool read = read_table_fields(self, last, &key, &count);

    // The low byte, and only the low byte.
    //
    // The function returns a bool in AL and leaves the rest of RAX as it found
    // it, so reading the whole register printed numbers like 2476431606017 in
    // run one. Masked, all 4768 of those calls returned 1.
    const unsigned verdict = static_cast<unsigned>(result & 0xFF);

    // By what it says about itself, not by its path -- see above.
    const bool ours = read && key == 0x00FF && count == 1;
    if (ours) {
        g_ours_object.store(self, std::memory_order_relaxed);

        // Read here, while the object is certainly alive.
        //
        // Two runs have now come back "vtable is outside RDR2.exe" -- first with
        // the object taken as self + last * 8, then as self. Rather than guess a
        // third time, this records what is actually at offset 0 at the moment of
        // the call, and what the last argument was. If it is a module address
        // now and not in forty-five seconds, the object is being freed and the
        // question is when to ask, not where. If it is not a module address even
        // now, then param_1 is not the object it was taken for and the
        // decompilation needs re-reading rather than the timing.
        std::uintptr_t at_zero = 0;
        const bool got = read_pointer_guarded(self, &at_zero);
        const mem::Region module = mem::main_module();
        logger::info("fileprobe:   ours: this 0x{:016X}, last {}, [this] 0x{:016X} {}", self, last,
                     at_zero,
                     !got            ? "(unreadable)"
                     : module.contains(at_zero)
                         ? "-- inside RDR2.exe"
                         : "-- OUTSIDE RDR2.exe");
    }

    if (read) {
        logger::info("fileprobe: ParseHeader(\"{}\") key 0x{:04X}, {} entries -> {}{}",
                     path != nullptr ? path : "<null>", key, count, verdict,
                     ours ? "     <- OURS" : "");
    } else {
        logger::info("fileprobe: ParseHeader(\"{}\") -> {}, table not readable{}",
                     path != nullptr ? path : "<null>", verdict, ours ? "     <- OURS" : "");
    }
    return result;
}

bool hook_one(const std::vector<mem::NamedRegion>& sections, const char* signature, void* detour,
              void** original, const char* name) {
    const auto pattern = mem::parse_pattern(signature);
    if (!pattern) {
        logger::info("fileprobe: {} -- malformed signature", name);
        return false;
    }
    std::vector<std::uintptr_t> hits;
    for (const auto& [section, region] : sections) {
        mem::find_all(region, *pattern, hits);
    }
    if (hits.size() != 1) {
        logger::info("fileprobe: {} matched {} time(s), need 1", name, hits.size());
        return false;
    }
    auto* target = reinterpret_cast<void*>(hits.front());
    if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK) {
        logger::info("fileprobe: {} -- hooking failed", name);
        return false;
    }
    logger::info("fileprobe: {} hooked at module +0x{:X}", name, hits.front() - mem::main_module().base);
    return true;
}

// Writes the archive we want the game's opinion of.
bool write_mini_archive(const std::filesystem::path& where, std::string& error) {
    const char payload[] =
        "RDR2.FusionFix -- one entry, no encryption, no signature. If ParseHeader accepted the "
        "archive holding this, a file provider is possible.";

    std::vector<unsigned char> bytes(rpf8::size_for(sizeof(payload)));
    const std::size_t written =
        rpf8::build_single(bytes.data(), payload, sizeof(payload), 0x46465850);

    std::ofstream out(where, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "could not be opened for writing";
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(written));
    if (!out) {
        error = "could not be written";
        return false;
    }
    return true;
}

// The path run two answers with our own archive.
//
// Compiled in rather than left to the marker file, because I cannot reliably
// deliver a marker file: this assistant runs in an MSIX container, so a write to
// %LOCALAPPDATA% lands in a private LocalCache the game process does not see.
// That cost a session in August over `fov.txt` and there is no reason to spend
// another one on the same thing.
//
// Chosen out of run one's 33 paths the game probes for and does not find, as the
// one where answering costs nothing: a DLC pack whose absence is plainly the
// normal state here. We are not taking anything away, we are putting something
// where there was nothing.
constexpr const char* kSubstituteDefault = "x64/dlcPacks/ROWAssetPack/row.rpf";

// One line: the path to answer with ours. Overrides the default above.
bool read_marker(std::string& path) {
    std::filesystem::path marker = logger::path();
    if (marker.empty()) {
        return false;
    }
    marker.replace_filename(L"substitute.txt");
    std::ifstream in(marker);
    if (!in) {
        logger::info("fileprobe: no {}, using the compiled-in path", marker.string());
        return false;
    }
    std::getline(in, path);
    while (!path.empty() && (path.back() == '\r' || path.back() == ' ')) {
        path.pop_back();
    }
    return !path.empty();
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_PROBES
    (void)module_base;
#else
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("fileprobe: RDR2.exe is {} and these offsets are only known for {}",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }

    const mem::Region module = mem::main_module();
    const std::vector<mem::NamedRegion> sections = mem::executable_sections(module);

    hook_one(sections, kOpenBulkSig, reinterpret_cast<void*>(&open_bulk_detour),
             reinterpret_cast<void**>(&g_open_bulk), "OpenBulk");
    hook_one(sections, kGetFileSizeSig, reinterpret_cast<void*>(&get_size_detour),
             reinterpret_cast<void**>(&g_get_size), "GetFileSize");
    hook_one(sections, kGetFileTimeSig, reinterpret_cast<void*>(&get_time_detour),
             reinterpret_cast<void**>(&g_get_time), "GetFileTime");
    hook_one(sections, kGetAttributesSig, reinterpret_cast<void*>(&get_attributes_detour),
             reinterpret_cast<void**>(&g_get_attributes), "GetAttributes");

    auto* parse = reinterpret_cast<void*>(module_base + kParseHeader);
    if (MH_CreateHook(parse, reinterpret_cast<void*>(&parse_header_detour),
                      reinterpret_cast<void**>(&g_parse_header)) == MH_OK &&
        MH_EnableHook(parse) == MH_OK) {
        logger::info("fileprobe: ParseHeader hooked at module +0x{:X}", kParseHeader);
    } else {
        logger::info("fileprobe: ParseHeader -- hooking failed, which is the one that matters");
    }

    std::string wanted;
    if (!read_marker(wanted)) {
        wanted = kSubstituteDefault;
    }

    std::filesystem::path mini = logger::path();
    mini.replace_filename(L"mini.rpf");
    std::string error;
    if (!write_mini_archive(mini, error)) {
        logger::info("fileprobe: {} {}", mini.string(), error);
        return;
    }

    g_substitute_for = wanted;
    g_substitute_with = mini.string();
    g_module_base = module_base;
    if (HANDLE handle = CreateThread(nullptr, 0, ask_the_object, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }

    logger::info("fileprobe: answering \"{}\"", g_substitute_for);
    logger::info("fileprobe:   with {}", g_substitute_with);
    logger::info("fileprobe:   watch for the ParseHeader line marked OURS");
#endif
}

}  // namespace fileprobe
