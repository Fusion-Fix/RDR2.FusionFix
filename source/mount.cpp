#include "mount.h"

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

#include "log.h"
#include "mem.h"
#include "rpf8.h"
#include "provider.h"

namespace mount {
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
bool g_target_absent = false;

// Paths are logged once each. The game asks for the same handful thousands of
// times and a log of that is not a map, it is noise.
std::mutex g_seen_lock;
std::unordered_set<std::string> g_seen;
std::atomic<unsigned long long> g_asked{0};

constexpr std::size_t kMaxLogged = 400;

void note(const char* what, const char* path) {
#ifndef RDR2FF_PROBES
    // A line per distinct path was how the file layer got mapped. That map is
    // drawn; a shipped build has no use for four hundred of them.
    (void)what;
    (void)path;
#else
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
    logger::info("mount: {} {}", what, path);
#endif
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
    // A leading slash and nothing else. The game asks for this one both ways --
    // run one logged `appdata0.rpf` and `/appdata0.rpf` as separate paths -- and
    // missing whichever form the mount actually uses would look like a negative
    // result rather than a near miss.
    const char* trimmed = (path[0] == '/' || path[0] == '\\') ? path + 1 : path;
    if (g_substitute_for != trimmed) {
        return path;
    }
    // Only where nothing is.
    //
    // This answers a path the game asks for and does not find, which is why it
    // costs nothing: `appdata0.rpf` is absent on this installation and the game
    // shrugs and moves on. Where it exists, answering would replace a real game
    // file with our small archive -- and that is the one thing standing between
    // this being a trick inside a probe and something anybody can install.
    //
    // Established once at startup rather than per call: the answer cannot change
    // while the game runs, and this sits on a path the streaming system asks for
    // constantly.
    if (!g_target_absent) {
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
std::uintptr_t g_module_base = 0;

bool read_u32_guarded(std::uintptr_t from, std::uint32_t* out) {
    __try {
        *out = *reinterpret_cast<std::uint32_t*>(from);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_pointer_guarded(std::uintptr_t from, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<std::uintptr_t*>(from);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

DWORD WINAPI ask_the_object(LPVOID) {
    // Late, and then again. Not early -- that was tried and it broke the game.
    //
    // The reasoning for going early was sound and the premise was wrong. A slot
    // can only be repointed while its asset is unloaded, so binding sooner ought
    // to catch assets before the game starts using them. Moved to three seconds,
    // the run ended in the game's own "Unknown error FFFFFFFF" on the loading
    // screen.
    //
    // And the same log says the move bought nothing anyway. At three seconds the
    // streaming table was not readable yet, and at five the texture was "in none
    // of the 6 store(s)" -- the stores are not populated that early, so there is
    // nothing to bind to and every reason not to be writing into a game that is
    // still assembling itself.
    //
    // So: back to the timing that never once misbehaved, with the retry that was
    // the actual improvement. An asset busy at forty-five seconds gets another
    // chance every few seconds afterwards, which is strictly more than the single
    // attempt it used to get.
    constexpr unsigned kFirstLookMs = 45 * 1000;
    constexpr unsigned kIntervalMs = 5000;
    constexpr unsigned kAttempts = 48;
    Sleep(kFirstLookMs);

    // No remembered pointer, and no calls.
    //
    // The captured object was valid at the moment of the call -- its vtable read
    // as the packfile vtable packprobe measured -- and unreadable forty-five
    // seconds later, so it is freed or reused in between. Two runs went into
    // that, both looking for the mistake in the wrong place.
    //
    // The image array does not have that problem: an archive the game mounted is
    // in it, at the index that *is* its image id, for as long as it stays
    // mounted. And the whole question can be answered by reading, because each
    // object's table is at +0x78 and the table is the file header -- magic,
    // entry count and key id, all in the first fourteen bytes.
    //
    // Ours is the one with key 0x00FF and as many entries as we wrote into it.
    // That count is asked for rather than assumed: it was a literal 1 here while
    // the archive only ever held one file, and the first run with two failed to
    // recognise its own work and called it not mounted.
    //
    // shaders_x64.rpf is the only other 0xFF archive in the installation and has
    // four entries, so the pair is still unambiguous unless we ever ship exactly
    // four files -- which the log line below would make obvious.
    constexpr std::uintptr_t kImageArray = 0x5431A20;
    constexpr std::uintptr_t kArrayLength = 0x1C67A6C;
    constexpr std::uint32_t kRpf8 = 0x52504638;
    constexpr std::uint32_t kMaxImages = 0x4000;

    std::uintptr_t array = 0;
    if (!read_pointer_guarded(g_module_base + kImageArray, &array) || array == 0) {
        logger::info("mount: the image array could not be read");
        return 0;
    }

    std::uint32_t length = 0;
    if (!read_u32_guarded(g_module_base + kArrayLength, &length) || length == 0 ||
        length > kMaxImages) {
        length = kMaxImages;
    }

    const auto expected = static_cast<std::uint32_t>(
        provider::entry_count() != 0 ? provider::entry_count() : 1);
    logger::info("mount: looking for key 0x00FF with {} entr{}", expected,
                 expected == 1 ? "y" : "ies");

    std::uint32_t mounted = 0;
    std::uint32_t found = kMaxImages;
    for (unsigned look = 0; look < kAttempts && found == kMaxImages; ++look) {
        if (look != 0) {
            Sleep(kIntervalMs);
        }
        mounted = 0;
    for (std::uint32_t i = 0; i < length; ++i) {
        std::uintptr_t object = 0;
        if (!read_pointer_guarded(array + static_cast<std::uintptr_t>(i) * 8, &object) ||
            object == 0) {
            continue;
        }
        std::uintptr_t table = 0;
        if (!read_pointer_guarded(object + 0x78, &table) || table == 0) {
            continue;
        }
        std::uint32_t magic = 0;
        std::uint32_t count = 0;
        std::uint32_t key_and_version = 0;
        if (!read_u32_guarded(table, &magic) || magic != kRpf8 ||
            !read_u32_guarded(table + 4, &count) ||
            !read_u32_guarded(table + 0x0C, &key_and_version)) {
            continue;
        }
        ++mounted;
        const std::uint16_t key = static_cast<std::uint16_t>(key_and_version & 0xFFFF);
        if (key == 0x00FF && count == expected) {
            found = i;
        }
    }
    }

    logger::info("mount: {} mounted archive(s) in the image array", mounted);
    if (found == kMaxImages) {
        logger::info("mount: ours is NOT among them -- accepted at parse, not mounted");
        return 0;
    }
    logger::info("mount: ours is mounted as image {:04X}", found);

    // The image id is found rather than assumed. It was 0001 the first time and
    // there is no reason it has to stay that -- ids are handed out in mount
    // order, and we changed the mount order by existing.
    for (unsigned attempt = 0; attempt < kAttempts; ++attempt) {
        if (provider::bind(g_module_base, found)) {
            return 0;
        }
        Sleep(kIntervalMs);
    }
    logger::info("mount: gave up after {} s -- see the update lines for what was busy",
                 kAttempts * kIntervalMs / 1000);
    return 0;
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
        logger::info("mount:   ours: this 0x{:016X}, last {}, [this] 0x{:016X} {}", self, last,
                     at_zero,
                     !got            ? "(unreadable)"
                     : module.contains(at_zero)
                         ? "-- inside RDR2.exe"
                         : "-- OUTSIDE RDR2.exe");
    }

    if (read) {
        logger::info("mount: ParseHeader(\"{}\") key 0x{:04X}, {} entries -> {}{}",
                     path != nullptr ? path : "<null>", key, count, verdict,
                     ours ? "     <- OURS" : "");
    } else {
        logger::info("mount: ParseHeader(\"{}\") -> {}, table not readable{}",
                     path != nullptr ? path : "<null>", verdict, ours ? "     <- OURS" : "");
    }
    return result;
}

bool hook_one(const std::vector<mem::NamedRegion>& sections, const char* signature, void* detour,
              void** original, const char* name) {
    const auto pattern = mem::parse_pattern(signature);
    if (!pattern) {
        logger::info("mount: {} -- malformed signature", name);
        return false;
    }
    std::vector<std::uintptr_t> hits;
    for (const auto& [section, region] : sections) {
        mem::find_all(region, *pattern, hits);
    }
    if (hits.size() != 1) {
        logger::info("mount: {} matched {} time(s), need 1", name, hits.size());
        return false;
    }
    auto* target = reinterpret_cast<void*>(hits.front());
    if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK) {
        logger::info("mount: {} -- hooking failed", name);
        return false;
    }
    logger::info("mount: {} hooked at module +0x{:X}", name, hits.front() - mem::main_module().base);
    return true;
}

// Writes the archive we want the game's opinion of.
bool write_mini_archive(const std::filesystem::path& where, std::string& error) {
    // The `update` folder if there is one, and the prose line otherwise.
    //
    // The prose was for the question "does the game accept an archive we built",
    // which it answered. A payload nothing ever asks for cannot answer anything
    // further, so real files take its place when there are any.
    if (provider::prepare()) {
        const std::vector<unsigned char>& bytes = provider::archive();
        std::ofstream out(where, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "could not be opened for writing";
            return false;
        }
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        if (!out) {
            error = "could not be written";
            return false;
        }
        return true;
    }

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
// `x64/dlcPacks/ROWAssetPack/row.rpf` was the first choice and it answered the
// question it was picked for: the game accepts a hand-built header. It could not
// answer the next one, and that was a design error rather than a result. Our
// archive was parsed and did not appear in the image array -- but 4125 distinct
// paths were parsed in that run against 814 archives in the array, so parsed and
// not imaged is the ordinary case and says nothing. Worse, the real DLC packs
// arrive as `dlcpacks:/...` and hold image ids (patchpack001 is 004D), while
// that path came through as `platform:/dlcPacks/...`. Different kind of thing,
// no baseline, inconclusive by construction.
//
// `appdata0.rpf` is the better choice and costs no more. The game probes for it
// and it is not there; its sibling `appdata0_update.rpf` **is** there and holds
// image 0001. So a baseline exists -- an archive at that spot becomes an image
// -- and still nothing is displaced.
constexpr const char* kSubstituteDefault = "appdata0.rpf";

// One line: the path to answer with ours. Overrides the default above.
bool read_marker(std::string& path) {
    std::filesystem::path marker = logger::path();
    if (marker.empty()) {
        return false;
    }
    marker.replace_filename(L"substitute.txt");
    std::ifstream in(marker);
    if (!in) {
        logger::info("mount: no {}, using the compiled-in path", marker.string());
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
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("mount: RDR2.exe is {} and these offsets are only known for {}",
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

    // Only under --with-probes: it is how the format questions were answered and
    // it has nothing left to say once they are. A shipped build does not need a
    // line per archive the game opens.
#ifdef RDR2FF_PROBES
    auto* parse = reinterpret_cast<void*>(module_base + kParseHeader);
    if (MH_CreateHook(parse, reinterpret_cast<void*>(&parse_header_detour),
                      reinterpret_cast<void**>(&g_parse_header)) == MH_OK &&
        MH_EnableHook(parse) == MH_OK) {
        logger::info("mount: ParseHeader hooked at module +0x{:X}", kParseHeader);
    }
#endif

    std::string wanted;
    if (!read_marker(wanted)) {
        wanted = kSubstituteDefault;
    }

    std::filesystem::path mini = logger::path();
    mini.replace_filename(L"mini.rpf");
    std::string error;
    if (!write_mini_archive(mini, error)) {
        logger::info("mount: {} {}", mini.string(), error);
        return;
    }

    // The game's own directory is where a relative path like `appdata0.rpf`
    // resolves from, so that is where the question is asked.
    std::error_code ec;
    std::filesystem::path root;
    {
        wchar_t here[MAX_PATH]{};
        HMODULE us = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&kKnownVersion), &us);
        if (us != nullptr && GetModuleFileNameW(us, here, MAX_PATH) != 0) {
            root = std::filesystem::path(here).parent_path().parent_path();
        }
    }
    const std::filesystem::path occupied = root / wanted;
    g_target_absent = !root.empty() && !std::filesystem::exists(occupied, ec);
    if (!g_target_absent) {
        logger::info("mount: {} exists -- not answering it, so nothing of the game's is",
                     occupied.string());
        logger::info("mount:   replaced. The update folder is not mounted this run.");
        return;
    }

    g_substitute_for = wanted;
    g_substitute_with = mini.string();
    g_module_base = module_base;
    if (HANDLE handle = CreateThread(nullptr, 0, ask_the_object, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }

    logger::info("mount: answering \"{}\"", g_substitute_for);
    logger::info("mount:   with {}", g_substitute_with);
}

}  // namespace mount
