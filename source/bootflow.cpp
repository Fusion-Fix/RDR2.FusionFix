#include "bootflow.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "log.h"
#include "watchpoint.h"

namespace bootflow {
namespace {

// From Ghidra, against image base 0x7FF6750A0000. See docs/research/README.md.
constexpr std::uintptr_t kManagerGlobal = 0x3EC3FD0;
constexpr std::uintptr_t kGetContext = 0x0352108;       // returns the UI context
constexpr std::uintptr_t kToManager = 0x2CEDFF0;        // context -> flow manager
constexpr std::uintptr_t kFlowExists = 0x2CF8284;       // (mgr, &hash) -> bool
constexpr std::uintptr_t kCurrentActivity = 0x2CEEE58;  // (mgr, &out, &hash)
constexpr std::uintptr_t kMapFind = 0x0450210;          // (map, &hash) -> entry
constexpr std::uintptr_t kOnLegalScreen = 0x22CAA60;    // () -> bool

// The path parser, found with a read watchpoint after Ghidra would not give it
// up. It takes a target like "^.legal_screen", splits it on '.', hashes each
// segment and writes the hashes into the caller's array:
//
//   strchr(path, '.') -> copy segment -> hash -> out[+0x10 + n*4], count at +0x70
//
// Which makes it the place to act. Not a pointer to redirect, not a string to
// overwrite within its own length -- the path arrives as an argument, and an
// argument can simply be a different string of ours. Every constraint that
// defeated the last dozen attempts disappears here.
constexpr std::uintptr_t kParsePath = 0x2C7F9A8;

constexpr std::uint32_t kBootFlow = 0xBAAB6434;     // joaat("boot_flow")
constexpr std::uint32_t kLegalScreen = 0x43CB056E;  // joaat("legal_screen")
constexpr std::uint32_t kStinger = 0x5C23AF9B;      // joaat("stinger")

// Names from boot_launcher_flow.ymt, so a node found by scanning can be told
// apart from noise that happens to look like a hash.
struct Named {
    std::uint32_t hash;
    const char* name;
};
constexpr Named kNames[] = {
    {0xBAAB6434, "boot_flow"},
    {0x43CB056E, "legal_screen"},
    {0x5C23AF9B, "stinger"},
    {0xF4884F74, "account_picker"},
    {0x6FC6317F, "wait_for_profile"},
    {0x10854DEE, "boot_screen_host"},
    {0xDBE51ED3, "legal_screen_activity_sentinel"},
    {0xBB06508F, "account_picker_activity_sentinel"},
    {0x57B1C5DA, "profile_flow_activity_sentinel"},
    {0x5D25AB30, "input_context_switch"},
    {0x0AD02861, "legal_splash"},
    {0xC1048F76, "account_picker_wrapper"},
    {0x1AA8B711, "language_screen"},
    {0xBAC69AE4, "language_screen_wrapper"},
};

const char* name_of(std::uint32_t hash) {
    for (const auto& n : kNames) {
        if (n.hash == hash) {
            return n.name;
        }
    }
    return nullptr;
}

using GetContextFn = std::uintptr_t (*)();
using ToManagerFn = std::uintptr_t (*)(std::uintptr_t);
using ExistsFn = char (*)(std::uintptr_t, const std::uint32_t*);
using CurrentFn = std::uint32_t* (*)(std::uintptr_t, std::uint32_t*, const std::uint32_t*);
using MapFindFn = std::uintptr_t* (*)(std::uintptr_t, const std::uint32_t*);
using PredicateFn = char (*)();
using StackOfFn = std::uintptr_t (*)(std::uintptr_t);
using ParsePathFn = void (*)(void*, const char*);

std::uintptr_t g_base = 0;
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_dumped{false};
ULONGLONG g_next = 0;
int g_last = -1;
int g_faults = 0;
std::uint32_t g_activity = 0;
int g_dumps = 0;
constexpr int kMaxDumps = 6;
constexpr int kMaxFaults = 1200;  // 100 ms apart, so two minutes

// Every read of the game's memory goes through here.
//
// A live state machine may free anything under us, and a diagnostic that faults
// is worse than none -- that lesson cost three sessions this week.
bool read(std::uintptr_t at, void* into, std::size_t size) {
    __try {
        std::memcpy(into, reinterpret_cast<const void*>(at), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void hex_dump(const char* what, std::uintptr_t at, std::size_t bytes) {
    static const char kDigits[] = "0123456789ABCDEF";
    for (std::size_t off = 0; off < bytes; off += 16) {
        unsigned char row[16]{};
        if (!read(at + off, row, sizeof(row))) {
            logger::info("  {} +{:03X}  <unreadable>", what, off);
            return;
        }
        char text[64]{};
        std::size_t o = 0;
        for (const unsigned char c : row) {
            text[o++] = kDigits[c >> 4];
            text[o++] = kDigits[c & 0x0F];
            text[o++] = ' ';
        }
        logger::info("  {} +{:03X}  {}", what, off, text);
    }
}

// The early pass: read the heap, call nothing.
//
// This is the piece that can work during the stinger. It calls no game
// function, so Arxan's decryption schedule does not apply -- reading memory
// needs nothing decrypted. What stopped it before was volume, and the region
// profile settles that: the flow's strings live in the game's main heap, which
// is the only writable private region of its size, so there is exactly one
// place to look instead of 2877 MB spread over thousands.
//
// Sliced across ticks so it never blocks the worker for long, and every path is
// reported once.
std::uintptr_t g_heap_base = 0;
std::uintptr_t g_rejected[32]{};
int g_rejected_count = 0;

bool rejected(std::uintptr_t base) {
    for (int i = 0; i < g_rejected_count; ++i) {
        if (g_rejected[i] == base) {
            return true;
        }
    }
    return false;
}
std::size_t g_heap_size = 0;
std::size_t g_heap_at = 0;
int g_paths_seen = 0;
std::uint32_t g_seen[128]{};
int g_seen_count = 0;

bool already_seen(std::uint32_t hash) {
    for (int i = 0; i < g_seen_count; ++i) {
        if (g_seen[i] == hash) {
            return true;
        }
    }
    if (g_seen_count < 128) {
        g_seen[g_seen_count++] = hash;
    }
    return false;
}

std::uint32_t quick_hash(const char* text, std::size_t len) {
    std::uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < len; ++i) {
        h = (h ^ static_cast<unsigned char>(text[i])) * 16777619u;
    }
    return h;
}

// Four threads over every candidate region, from the moment we load.
//
// The knocking idea is dead. It assumed the flow paths sit at the start of
// their region, which came from a single observation and does not hold: in the
// last run a path sat below the base of the region the anchor was in. So the
// regions have to be read properly, and there are 367 of them over 1 MB.
//
// Single-threaded that is minutes and the stinger lasts seconds. But the 50-80
// MB/s measured earlier is page-fault bound rather than compute bound, and that
// is exactly what parallelises. Four threads share the regions out between them,
// and since nothing here calls the game, none of it waits for Arxan.
struct Candidate {
    std::uintptr_t base;
    std::size_t size;
};

// What has already been read, so a round only pays for what is new.
//
// Every round rescanned the whole heap, including the 700 MB that held nothing
// the first two times. By the time the heap reached 2.4 GB a round took longer
// than the boot, and the run that mattered got to round 11 instead of 18. The
// flow data appears in regions that did not exist before, so the new ones are
// exactly the ones worth reading.
struct Done {
    std::uintptr_t base;
    std::size_t size;
};
Done g_done[512]{};
int g_done_count = 0;

bool already_read(std::uintptr_t base, std::size_t size) {
    for (int i = 0; i < g_done_count; ++i) {
        if (g_done[i].base == base && g_done[i].size == size) {
            return true;
        }
    }
    return false;
}

void mark_read(std::uintptr_t base, std::size_t size) {
    if (g_done_count < 512) {
        g_done[g_done_count++] = {base, size};
    }
}

Candidate g_candidates[512]{};
int g_candidate_count = 0;
std::atomic<int> g_next_candidate{0};
std::atomic<int> g_threads_done{0};
CRITICAL_SECTION g_seen_lock;

void collect_candidates() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    auto at = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);
    std::size_t total = 0;
    while (at < limit && g_candidate_count < 500) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(at), &mbi, sizeof(mbi)) == 0 ||
            mbi.RegionSize == 0) {
            break;
        }
        const auto base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect & PAGE_READWRITE) != 0 && mbi.RegionSize >= 1024u * 1024) {
            if (!already_read(base, mbi.RegionSize)) {
                g_candidates[g_candidate_count++] = {base, mbi.RegionSize};
                total += mbi.RegionSize;
            }
        }
        at = base + mbi.RegionSize;
    }
    static int round = 0;
    static ULONGLONG next_line = 0;
    const ULONGLONG now = GetTickCount64();
    if (++round == 1 || now >= next_line) {
        next_line = now + 1000;
        // Likeliest first.
    //
    // When the heap arrives it arrives all at once -- 350 regions and 3.7 GB in
    // one round -- and reading that in address order spends the session on
    // memory we have no reason to suspect. Every run so far found the flow
    // strings in a region between 600 and 640 MB, so regions in that class go
    // to the front. It is a priority, not a filter: everything still gets read,
    // just not first.
    for (int i = 0, front = 0; i < g_candidate_count; ++i) {
        const std::size_t mb = g_candidates[i].size / (1024 * 1024);
        if (mb >= 500 && mb <= 800) {
            const Candidate likely = g_candidates[i];
            g_candidates[i] = g_candidates[front];
            g_candidates[front++] = likely;
        }
    }

    logger::info("early: round {}, {} new region(s), {:.0f} MB ({} read so far)", round,
                     g_candidate_count, static_cast<double>(total) / (1024.0 * 1024.0),
                     g_done_count);
    }
}

// The one string the whole feature turns on.
//
// Found at 0x0197A0C810C0 in a boot: "^.legal_screen" is the stinger's to_legal
// target, and redirecting it to the stinger itself is the entire edit the .ymt
// mods make. Fourteen characters against nine, so the replacement fits where
// the original sits and the rest is padded with nulls.
// From the original boot_launcher_flow.ymt, extracted from the game's own RPF.
//
// The flow, as the game ships it:
//
//   account_picker_wrapper  --failed/profile_changed/profile_unchanged-->
//   ^.^.legal_screen_activity_sentinel.stinger
//   stinger  --to_legal-->  ^.legal_screen
//   legal_screen  --next-->  ^.^.profile_flow_activity_sentinel.wait_for_profile
//
// Two things fall out of it. "^.legal_screen" really is the stinger's to_legal
// target, so the address I doubted was right all along. And the .ymt mod writes
// "^.stinger" there -- a link to its own state -- so the endless loop is in the
// mod's own file, not something I introduced.
//
// The better lever is one step earlier. Three links leave the account picker
// and all three go to the stinger; redirecting that one string skips the video
// and the legal screen together, landing exactly where the legal screen would
// have sent us.
// Take the scenes away instead of redirecting the links.
//
// Redirecting needs a destination that fits, and the only link we can reach
// after parsing has 14 bytes -- room for "^.stinger" and nothing that moves
// forward. But a state does not have to be skipped to be invisible: both of
// these are StateUIObjectStreamedSceneHost, and a scene host with no scene has
// nothing to show.
//
// Both names are long, and both are read when the state is entered, which is
// after the walk has run. The stinger's scene is read when the video starts;
// the legal screen's when the video ends.
//
// The failure mode to watch for is a state that waits forever for a scene that
// never arrives. That is a hang rather than a crash, and we have survived
// several already.
struct Rewrite {
    const char* from;
    const char* to;
};
constexpr Rewrite kScenes[] = {
    {"boot_flow/legal_splash/stinger", "boot_flow/legal_splash/nothing"},
    {"boot_flow/legal_splash/legal_splash", "boot_flow/legal_splash/nothing____"},
};

constexpr char kFromPath[] = "^.^.legal_screen_activity_sentinel.stinger";

// The three ways the flow spells its way to the legal screen and back.
//
// Only the first was ever patched, on the grounds that it matches the .ymt --
// and it was never checked whether the stinger's link is the one that points at
// it. If the stinger uses the qualified form instead, every attempt so far has
// been rewiring a reference belonging to something else, which would explain
// both failures without anything being wrong with the approach.
//
// So: count the pointers to each, and write nothing.
constexpr const char* kCandidates[] = {
    "^.legal_screen",
    "^.^.legal_screen_activity_sentinel.legal_screen",
    "^.^.legal_screen_activity_sentinel.stinger",
};

// Where the legal screen itself goes, which is where the stinger should go if
// the screen is to be skipped rather than looped.
//
// "^.stinger" was the first attempt and it worked in the sense that the legal
// screen never appeared -- and then the intro video played forever, because a
// link pointing at its own state is a loop. The .ymt mods can afford that
// because they replace the whole flow; we cannot.
//
// This target is 50 characters against 14, so it does not fit where the
// original sits. It does not have to: what the flow follows is a pointer, and a
// pointer can be aimed at a string of ours.
// The target, chosen to fit rather than to match the mod.
//
// The mistake was insisting on the stinger's own link, "^.legal_screen", which
// is 14 characters and leaves room for nothing useful. The account picker's
// link to the stinger is 42, and it is the one all three of its outcomes take,
// so redirecting it skips the video and the legal screen in one go.
//
// And the destination does not have to name wait_for_profile. Pointing at the
// sentinel that contains it is 34 characters and gets there anyway, because a
// StateActivitySentinel is a container: entering it enters its child. That is
// what turns "does not fit" into eight bytes to spare.
constexpr char kToPath[] = "^.^.profile_flow_activity_sentinel";
char g_replacement[sizeof(kToPath)] = {};

std::atomic<bool> g_skip_intro{false};
std::atomic<int> g_patched{0};

// Redirect whatever points at the old string to a string of ours.
//
// Overwriting in place is out: the replacement is longer than the original.
// Pointers are not, so the fix is to find the eight bytes that hold the address
// of "^.legal_screen" and put ours there instead. Our copy lives in the
// plugin's own memory and outlives everything the game does with it.
// How many pointers hold this address, and where they are.
int count_pointers(std::uintptr_t string_at, const char* label) {
    char needle[sizeof(std::uintptr_t)];
    std::memcpy(needle, &string_at, sizeof(needle));

    // Near the string, not across the whole heap.
    //
    // The first version swept every candidate region -- five gigabytes, one
    // thread, in the middle of a round -- and the log simply stopped after the
    // first header. A pointer to a parsed string lives in the structure that
    // parsed it, which is the same allocation area, so sixteen megabytes either
    // side is generous and costs milliseconds.
    constexpr std::ptrdiff_t kWindow = 16 * 1024 * 1024;
    const std::uintptr_t from = string_at > kWindow ? string_at - kWindow : 0;
    const std::uintptr_t to = string_at + kWindow;

    int found = 0;
    __try {
        for (std::uintptr_t at = from & ~std::uintptr_t{7}; at + sizeof(needle) <= to; at += 8) {
            if (std::memcmp(reinterpret_cast<const void*>(at), needle, sizeof(needle)) != 0) {
                continue;
            }
            if (found < 8) {
                logger::info("intro:     pointer at 0x{:012X}, {:+} from the string", at,
                             static_cast<std::ptrdiff_t>(at) - static_cast<std::ptrdiff_t>(string_at));
            }
            ++found;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logger::info("intro:     (the window ran into unreadable memory)");
    }
    logger::info("intro:   \"{}\" at 0x{:012X}: {} pointer(s)", label, string_at, found);
    return found;
}

// "near" is a macro from windows.h -- it expands to nothing and leaves the
// comparison below with no left-hand side. Hence "anchor".
int redirect_pointers(std::uintptr_t string_at, std::uintptr_t anchor) {
    // Look where the pointer would be, not where the early scan left off.
    //
    // The first version walked g_candidates -- the heap scan's region list --
    // which by the time the walk runs has been consumed down to whatever
    // appeared last. That is why it reported zero pointers after fifty seconds
    // of looking: wrong regions, and slowly.
    //
    // A pointer to a link target lives in the structure that follows the link,
    // and those are the flow's own objects, next to the nodes. So the window
    // goes around the node.
    std::memcpy(g_replacement, kToPath, sizeof(kToPath));
    const auto ours = reinterpret_cast<std::uintptr_t>(&g_replacement[0]);

    char needle[sizeof(std::uintptr_t)];
    std::memcpy(needle, &string_at, sizeof(needle));

    constexpr std::ptrdiff_t kWindow = 16 * 1024 * 1024;
    const std::uintptr_t from = anchor > kWindow ? anchor - kWindow : 0;
    const std::uintptr_t to = anchor + kWindow;

    int redirected = 0;
    __try {
        for (std::uintptr_t at = from & ~std::uintptr_t{7}; at + sizeof(needle) <= to; at += 8) {
            if (std::memcmp(reinterpret_cast<const void*>(at), needle, sizeof(needle)) != 0) {
                continue;
            }
            *reinterpret_cast<std::uintptr_t*>(at) = ours;
            logger::info("intro: pointer at 0x{:012X} ({:+} from the node) now points at our copy",
                         at, static_cast<std::ptrdiff_t>(at) - static_cast<std::ptrdiff_t>(anchor));
            if (++redirected >= 8) {
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logger::info("intro: the pointer window ran into unreadable memory");
    }
    return redirected;
}

// A path has names in it, not an alphabet.
//
// The first round found two "paths" and both were character tables --
// "^._.`.a.b.c.d..." and "^.^/^0^1^2...". They pass a length test and nothing
// else, and because the loop stopped at the first hit they also ended the scan
// in the middle of the window that matters.
//
// A real target looks like "^.^.profile_flow_activity_sentinel.wait_for_profile":
// any number of "^." steps, then segments of name characters separated by dots.
// Requiring one segment of four or more is enough to throw the tables out.
bool looks_like_a_path(const char* text, std::size_t len) {
    std::size_t i = 0;
    while (i + 1 < len && text[i] == '^' && text[i + 1] == '.') {
        i += 2;
    }
    std::size_t run = 0;
    for (; i < len; ++i) {
        const char c = text[i];
        const bool name = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '_';
        if (name) {
            if (++run >= 4) {
                return true;
            }
        } else if (c == '.') {
            run = 0;
        } else {
            return false;
        }
    }
    return false;
}

// The whole point of the early thread, now that the target is known.
//
// The walk patches too late: the account picker follows its link before second
// six, and nothing can be asked of the game until Arxan finishes at around five.
// The last run wrote the right bytes at 13:24:23 into a link that had been
// followed at 13:24:22.
//
// Reading memory needs no decrypted code, so this thread can be there first.
// What it could not do before was find anything in time -- because it was
// enumerating every path in the heap and logging each one. Looking for one
// known 42-byte string is a different job entirely.
void hunt_and_patch(std::uintptr_t from, std::size_t length) {
    if (!g_skip_intro.load(std::memory_order_relaxed) || g_patched.load() > 0) {
        return;
    }
    const std::size_t needle = std::strlen(kFromPath);
    __try {
        const char* data = reinterpret_cast<const char*>(from);
        for (std::size_t i = 0; i + needle < length; ++i) {
            if (data[i] != kFromPath[0] || std::memcmp(data + i, kFromPath, needle) != 0) {
                continue;
            }
            char* target = const_cast<char*>(data + i);
            std::memcpy(target, kToPath, sizeof(kToPath) - 1);
            std::memset(target + sizeof(kToPath) - 1, 0, needle - (sizeof(kToPath) - 1));
            g_patched.fetch_add(1);
            logger::info("intro: patched at 0x{:012X} -- \"{}\" is now \"{}\"", from + i,
                         kFromPath, kToPath);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
}

std::size_t scan_slice(std::uintptr_t from, std::size_t length) {
    hunt_and_patch(from, length);
    __try {
        const char* data = reinterpret_cast<const char*>(from);
        for (std::size_t i = 0; i + 8 < length; ++i) {
            if (data[i] != '^' || data[i + 1] != '.') {
                continue;
            }
            std::size_t len = 0;
            while (len < 95 && i + len < length && data[i + len] >= 32 && data[i + len] < 127) {
                ++len;
            }
            if (len < 8 || !looks_like_a_path(data + i, len)) {
                continue;
            }
            char text[96]{};
            std::memcpy(text, data + i, len);
            // Any of the three, once each.
            for (const char* candidate : kCandidates) {
                const std::size_t clen = std::strlen(candidate);
                if (len != clen || std::memcmp(text, candidate, clen) != 0) {
                    continue;
                }
                static std::atomic<int> counted{0};
                if (counted.fetch_add(1) < 3) {
                    logger::info("intro: who points at \"{}\"?", candidate);
                    count_pointers(from + i, candidate);
                }
            }

            // The target, if this is it.
            if (len == sizeof(kFromPath) - 1 && std::memcmp(text, kFromPath, len) == 0) {
                // Disarmed, deliberately.
                //
                // The mechanism is proven: the string is found in time, the
                // pointer to it is found, and redirecting it works without a
                // crash. Both plausible targets break the boot, though --
                // "^.stinger" loops the intro video forever, and the legal
                // screen's own next target leaves a black screen with only the
                // cursor. A single link cannot stand in for a whole replaced
                // flow, and guessing further costs startups.
                //
                // So the option reports and does not write. Turning it on can
                // no longer break anything.
                constexpr bool kArmed = true;
                if (kArmed && g_skip_intro.load(std::memory_order_relaxed) &&
                    g_patched.load() == 0) {
                    logger::info("intro: \"{}\" at 0x{:012X} -- redirecting what points at it",
                                 kFromPath, from + i);
                    const int n = redirect_pointers(from + i, from + i);
                    logger::info("intro: {} pointer(s) redirected to \"{}\"", n, kToPath);
                    if (n > 0) {
                        g_patched.fetch_add(1);
                    }
                } else {
                    logger::info("intro: found \"{}\" at 0x{:012X} -- not writing, see the note"
                                 " in bootflow.cpp",
                                 kFromPath, from + i);
                }
            }

            // Counted, not printed.
            //
            // Printing every path fed the scan its own output: the last run's
            // six "finds" were all our log text, quotes and all. The full list
            // was worth having once, for the spellings; now only the three
            // candidates need saying.
            EnterCriticalSection(&g_seen_lock);
            if (!already_seen(quick_hash(text, len))) {
                ++g_paths_seen;
            }
            LeaveCriticalSection(&g_seen_lock);
            i += len;
        }
        return length;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return length;
    }
}

// The current activity, through the chain the walk already proved works.
bool current_activity(std::uint32_t* out) {
    __try {
        const std::uintptr_t context = reinterpret_cast<GetContextFn>(g_base + kGetContext)();
        if (context == 0) {
            return false;
        }
        const std::uintptr_t mgr = reinterpret_cast<ToManagerFn>(g_base + kToManager)(context);
        if (mgr == 0) {
            return false;
        }
        const std::uint32_t key = kBootFlow;
        reinterpret_cast<CurrentFn>(g_base + kCurrentActivity)(mgr, out, &key);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// RAGE keeps its arrays as a pointer followed by a u16 count and a u16
// capacity, and the shared object is full of them:
//
//   +018  F0 A9 F4 22 90 02 00 00   02 00 02 00
//         ^ elements                ^ count, capacity
//
// Reading that object as a flat run of pointers found nothing, which was the
// mistake: the pointers are there, with the counters in between. This walks the
// triples instead, and takes an element seriously only if it carries the node
// vtable -- the one test that tells a node from bytes that look like one.
void follow_arrays(const char* what, std::uintptr_t at, std::size_t span,
                   std::uintptr_t node_vtable) {
    int arrays = 0;
    int nodes_found = 0;
    for (std::size_t off = 0; off + 12 <= span; off += 8) {
        std::uintptr_t elements = 0;
        std::uint16_t count = 0;
        std::uint16_t capacity = 0;
        if (!read(at + off, &elements, sizeof(elements)) ||
            !read(at + off + 8, &count, sizeof(count)) ||
            !read(at + off + 10, &capacity, sizeof(capacity))) {
            continue;
        }
        if (elements < 0x10000 || count == 0 || count > capacity || capacity > 4096) {
            continue;
        }
        ++arrays;
        logger::info("bootflow:    {} +{:03X}  array of {} (cap {}) at 0x{:012X}", what, off, count,
                     capacity, elements);
        for (std::uint16_t i = 0; i < count && i < 64; ++i) {
            std::uintptr_t item = 0;
            if (!read(elements + static_cast<std::size_t>(i) * 8, &item, sizeof(item)) ||
                item < 0x10000) {
                continue;
            }
            std::uintptr_t vt = 0;
            std::uint32_t id = 0;
            if (!read(item, &vt, sizeof(vt)) || vt != node_vtable ||
                !read(item + 8, &id, sizeof(id))) {
                continue;
            }
            const char* name = name_of(id);
            logger::info("bootflow:      [{:2}] 0x{:012X}  id {:#010X}  {}{}", i, item, id,
                         name != nullptr ? name : "<unnamed>",
                         id == kStinger ? "   <<< the one the mod redirects" : "");
            if (id == kStinger) {
                hex_dump("stinger", item, 0xC0);
            }
            ++nodes_found;
        }
    }
    logger::info("bootflow:    {}: {} array(s), {} node(s)", what, arrays, nodes_found);
}

// Every step announces itself before it acts.
//
// Four startups died today without saying where, because the work happened
// before the logging. Here the line comes first, so a crash names the step.
void dump_flow() {
    logger::info("bootflow: --- dumping, step by step ---");

    std::uintptr_t global = 0;
    read(g_base + kManagerGlobal, &global, sizeof(global));
    logger::info("bootflow: 0. the manager global now holds 0x{:012X}", global);

    logger::info("bootflow: 1. context");
    const auto get_context = reinterpret_cast<GetContextFn>(g_base + kGetContext);
    const std::uintptr_t context = get_context();
    logger::info("bootflow:    context = 0x{:012X}", context);
    if (context == 0) {
        return;
    }

    logger::info("bootflow: 2. manager");
    const auto to_manager = reinterpret_cast<ToManagerFn>(g_base + kToManager);
    const std::uintptr_t mgr = to_manager(context);
    logger::info("bootflow:    manager = 0x{:012X}", mgr);
    if (mgr == 0) {
        return;
    }

    const std::uint32_t key = kBootFlow;

    logger::info("bootflow: 3. does boot_flow exist?");
    const auto exists = reinterpret_cast<ExistsFn>(g_base + kFlowExists);
    logger::info("bootflow:    {}", exists(mgr, &key) != 0 ? "yes" : "no");

    logger::info("bootflow: 4. current activity");
    const auto current = reinterpret_cast<CurrentFn>(g_base + kCurrentActivity);
    std::uint32_t activity = 0;
    current(mgr, &activity, &key);
    logger::info("bootflow:    {:#010X}{}", activity,
                 activity == kLegalScreen ? "  (legal_screen)"
                 : activity == kStinger   ? "  (stinger)"
                                          : "");

    logger::info("bootflow: 5. the flow object");
    const auto map_find = reinterpret_cast<MapFindFn>(g_base + kMapFind);
    std::uintptr_t* entry = map_find(mgr + 0x10, &key);
    logger::info("bootflow:    entry = 0x{:012X}", reinterpret_cast<std::uintptr_t>(entry));
    if (entry == nullptr) {
        return;
    }
    std::uintptr_t flow = 0;
    if (!read(reinterpret_cast<std::uintptr_t>(entry), &flow, sizeof(flow)) || flow == 0) {
        logger::info("bootflow:    nothing behind the entry");
        return;
    }
    logger::info("bootflow:    flow = 0x{:012X}", flow);

    logger::info("bootflow: 6. the state stack, through vtable[+8]");
    std::uintptr_t vtable = 0;
    std::uintptr_t getter = 0;
    if (!read(flow, &vtable, sizeof(vtable)) || vtable == 0 ||
        !read(vtable + 8, &getter, sizeof(getter)) || getter == 0) {
        logger::info("bootflow:    no vtable entry");
        return;
    }
    const std::uintptr_t stack = reinterpret_cast<StackOfFn>(getter)(flow);
    logger::info("bootflow:    stack = 0x{:012X}", stack);
    if (stack == 0) {
        return;
    }

    std::uintptr_t nodes = 0;
    std::uint16_t depth = 0;
    std::uint32_t fallback = 0;
    read(stack + 0x10, &nodes, sizeof(nodes));
    read(stack + 0x18, &depth, sizeof(depth));
    read(stack + 0x38, &fallback, sizeof(fallback));
    logger::info("bootflow:    nodes = 0x{:012X}, depth = {}, fallback id = {:#010X}", nodes, depth,
                 fallback);
    hex_dump("stack", stack, 0x60);

    logger::info("bootflow: 7. the nodes");
    for (std::uint16_t i = 0; i < depth && i < 16; ++i) {
        std::uintptr_t node = 0;
        if (!read(nodes - 8 + (static_cast<std::size_t>(i) + 1) * 8, &node, sizeof(node)) ||
            node == 0) {
            continue;
        }
        std::uint32_t id = 0;
        read(node + 8, &id, sizeof(id));
        logger::info("bootflow:  node {} at 0x{:012X}, id {:#010X}{}", i, node, id,
                     id == kStinger       ? "  <- stinger, the state the mod redirects"
                     : id == kLegalScreen ? "  <- legal_screen"
                                          : "");
        hex_dump("node", node, 0xC0);
    }

    // The link targets, as text, near the nodes.
    //
    // The node is not what I said it was. Its constructor and destructor
    // (FUN_7FF677D7C114 and FUN_7FF677D81E7C) build an object of 0x18 bytes:
    // vtable, the id at +0x08, one pointer at +0x10. Everything past that is
    // the next allocation, so the link string I reported "at node +0x58" is not
    // in the node at all -- it is simply nearby.
    //
    // It is still there, and it is still the thing worth having. The mod's edit
    // is one target path: the stinger's to_legal goes from "^.legal_screen" to
    // "^.stinger". So look for that text in a window around a node we know.
    // Sixty-four kilobytes, not gigabytes, because the parsed flow data and the
    // nodes come out of the same allocations.
    logger::info("bootflow: 8. the link targets as text, around the nodes");
    {
        std::uintptr_t known = 0;
        read(nodes - 8 + 8, &known, sizeof(known));
        static const char* const kTargets[] = {
            "^.legal_screen",
            "^.stinger",
            "legal_splash/stinger",
            "profile_flow_activity_sentinel.wait_for_profile",
        };
        if (known != 0) {
            constexpr std::ptrdiff_t kWindow = 64 * 1024;
            const std::uintptr_t from = known > kWindow ? known - kWindow : 0;
            int hits = 0;
            std::uintptr_t anchor_found = 0;
            for (std::uintptr_t at = from; at < known + kWindow; ++at) {
                for (const char* target : kTargets) {
                    const std::size_t len = std::strlen(target);
                    char buffer[64]{};
                    if (len >= sizeof(buffer) || !read(at, buffer, len)) {
                        continue;
                    }
                    if (std::memcmp(buffer, target, len) != 0) {
                        continue;
                    }
                    anchor_found = at;
                    logger::info("bootflow:    \"{}\" at 0x{:012X}, {:+} from the node", target, at,
                                 static_cast<std::ptrdiff_t>(at) - static_cast<std::ptrdiff_t>(known));
                    hex_dump("around", at > 32 ? at - 32 : at, 0x60);
                    if (++hits >= 12) {
                        break;
                    }
                }
                if (hits >= 12) {
                    break;
                }
            }
            logger::info("bootflow:    {} target string(s) in the window", hits);

            // Which region do the flow's strings live in?
            //
            // This is the one thing missing before the paths can be found
            // early. Reading memory needs no decrypted code, so the stinger's
            // link is readable while it is on screen -- but a blind search runs
            // at 50-80 MB/s against 2.7 GB of heap and never arrives. If the
            // strings sit in a region with a recognisable size and protection,
            // an early pass can look only at regions like it.
            if (anchor_found != 0) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (VirtualQuery(reinterpret_cast<LPCVOID>(anchor_found), &mbi, sizeof(mbi)) != 0) {
                    logger::info("bootflow: 8p. the strings live in region 0x{:012X}, {} KB,"
                                 " state {:#X}, type {:#X}, protect {:#X}",
                                 reinterpret_cast<std::uintptr_t>(mbi.BaseAddress),
                                 mbi.RegionSize / 1024, mbi.State, mbi.Type, mbi.Protect);
                    logger::info("bootflow:     allocation base 0x{:012X}, the anchor sits {} KB in",
                                 reinterpret_cast<std::uintptr_t>(mbi.AllocationBase),
                                 (anchor_found - reinterpret_cast<std::uintptr_t>(mbi.BaseAddress)) /
                                     1024);
                }

                // And for comparison, so the profile can be told from the rest:
                // how much of the heap looks like that region.
                std::size_t alike = 0;
                std::size_t alike_bytes = 0;
                std::size_t all = 0;
                std::size_t all_bytes = 0;
                SYSTEM_INFO si{};
                GetSystemInfo(&si);
                auto at = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
                const auto limit = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);
                while (at < limit) {
                    MEMORY_BASIC_INFORMATION other{};
                    if (VirtualQuery(reinterpret_cast<LPCVOID>(at), &other, sizeof(other)) == 0 ||
                        other.RegionSize == 0) {
                        break;
                    }
                    if (other.State == MEM_COMMIT && other.Type == MEM_PRIVATE &&
                        (other.Protect & PAGE_READWRITE) != 0) {
                        ++all;
                        all_bytes += other.RegionSize;
                        if (other.RegionSize == mbi.RegionSize) {
                            ++alike;
                            alike_bytes += other.RegionSize;
                        }
                    }
                    at = reinterpret_cast<std::uintptr_t>(other.BaseAddress) + other.RegionSize;
                }
                logger::info("bootflow:     {} of {} writable private regions are exactly that"
                             " size: {:.1f} MB of {:.1f} MB",
                             alike, all, static_cast<double>(alike_bytes) / (1024.0 * 1024.0),
                             static_cast<double>(all_bytes) / (1024.0 * 1024.0));
            }

            // Every link path that is resident, not the ones I can guess.
            //
            // The area around the anchor is ordinary heap in 0x40 blocks with
            // short names inline -- shader variables, UI object names -- and the
            // link paths are individual small allocations scattered among them.
            // There is no string table to walk, which is why a window around a
            // node found nothing, and guessing "^.legal_screen" was never going
            // to work: I do not know how the unmodded file spells it.
            //
            // Every target in the flow file starts with "^.", so that is the
            // needle. This lists what is actually there and lets the game tell
            // us the spelling.
            if (anchor_found != 0) {
                logger::info("bootflow: 8a. every \"^.\" path within 256 KB of the anchor");
                constexpr std::ptrdiff_t kSpan = 256 * 1024;
                const std::uintptr_t from_paths =
                    anchor_found > kSpan ? anchor_found - kSpan : 0;
                int paths = 0;
                for (std::uintptr_t at = from_paths; at < anchor_found + kSpan && paths < 60; ++at) {
                    char head[2]{};
                    if (!read(at, head, sizeof(head)) || head[0] != '^' || head[1] != '.') {
                        continue;
                    }
                    char text[96]{};
                    if (!read(at, text, sizeof(text) - 1)) {
                        continue;
                    }
                    std::size_t len = 0;
                    while (len < sizeof(text) - 1 && text[len] >= 32 && text[len] < 127) {
                        ++len;
                    }
                    text[len] = 0;
                    if (len < 6) {
                        continue;
                    }
                    logger::info("bootflow:    0x{:012X}  \"{}\"", at, text);
                    ++paths;
                    at += len;
                }
                logger::info("bootflow:    {} path(s) resident", paths);
            }

            // Anchor on the string, not on the node.
            //
            // The one target that turned up sat at the same address in both
            // dumps while the nodes moved around it, which says the parsed flow
            // data is its own stable allocation. So the rest of the link paths
            // are its neighbours, and the way to see them is to read around
            // that address as text rather than to hunt for them one by one.
            if (anchor_found != 0) {
                logger::info("bootflow: 8b. the flow's strings, around 0x{:012X}", anchor_found);
                const std::uintptr_t from_text =
                    anchor_found > 0x800 ? anchor_found - 0x800 : anchor_found;
                for (std::size_t off = 0; off < 0x1000; off += 64) {
                    char row[65]{};
                    unsigned char raw[64]{};
                    if (!read(from_text + off, raw, sizeof(raw))) {
                        continue;
                    }
                    bool interesting = false;
                    for (std::size_t i = 0; i < sizeof(raw); ++i) {
                        const char c = static_cast<char>(raw[i]);
                        const bool printable = c >= 32 && c < 127;
                        row[i] = printable ? c : '.';
                        if (printable && c != ' ') {
                            interesting = true;
                        }
                    }
                    if (interesting) {
                        logger::info("  text 0x{:012X}  {}", from_text + off, row);
                    }
                }
            }
        }
    }

    // What the two nodes have in common.
    //
    // The grid theory was wrong: 512 slots of 0x80 turned up exactly one named
    // node, so the two adjacent ones were a coincidence and not a layout. What
    // is not a coincidence is that both nodes carry the same pointer at +0x28
    // while +0x18 differs -- and +0x18 points into module data, so that is the
    // state's type rather than its place in the graph.
    //
    // A heap pointer shared by siblings is a container or a parent. Either way
    // it is the way to the rest of the graph, so it gets dumped, and then read
    // as an array of pointers: anything carrying the node vtable is a node, and
    // its id says which.
    logger::info("bootflow: 8. what the nodes share at +0x28");
    std::uintptr_t first_node = 0;
    read(nodes - 8 + 8, &first_node, sizeof(first_node));
    std::uintptr_t node_vtable = 0;
    std::uintptr_t shared = 0;
    if (first_node != 0 && read(first_node, &node_vtable, sizeof(node_vtable)) &&
        read(first_node + 0x28, &shared, sizeof(shared)) && shared != 0) {
        logger::info("bootflow:    shared = 0x{:012X}, node vtable = 0x{:012X}", shared,
                     node_vtable);
        hex_dump("shared", shared, 0x100);

        follow_arrays("shared", shared, 0x100, node_vtable);
    }

    // The pointer at +0xF8, which lands 0x48 before the shared object -- the
    // same allocation, so the rest of the structure is around there.
    logger::info("bootflow: 8b. what the flow points at from +0xF8");
    std::uintptr_t sibling = 0;
    if (read(flow + 0xF8, &sibling, sizeof(sibling)) && sibling > 0x10000) {
        logger::info("bootflow:    +0xF8 = 0x{:012X}", sibling);
        hex_dump("f8", sibling, 0x100);
        follow_arrays("f8", sibling, 0x100, node_vtable);
    }

    // The flow object in full. Its constructor clears five pointers at +0x108
    // and writes a marker at +0x148, and none of that has been looked at.
    logger::info("bootflow: 9. the flow object in full");
    hex_dump("flow", flow, 0x160);

    // The graph, not the path.
    //
    // The nodes are 0x80 apart and contiguous -- 0x...358 and 0x...3D8 in one
    // run, 0x...398 and 0x...418 in another. And the whole graph is built when
    // the flow is loaded, so every state exists from the start; only the active
    // ones are on the stack. The stinger was never hard to catch, it was simply
    // never where the walk was looking.
    //
    // So: from a node we do have, step the grid and read the id at +0x08. A few
    // hundred slots is tens of kilobytes, which is a different universe from
    // the scans that failed.
    logger::info("bootflow: 8. the graph around the known nodes");
    std::uintptr_t anchor = 0;
    read(nodes - 8 + 8, &anchor, sizeof(anchor));
    if (anchor != 0) {
        constexpr int kSlots = 512;  // +/- 256 nodes, 64 KB of grid
        int found = 0;
        for (int slot = -kSlots / 2; slot < kSlots / 2; ++slot) {
            const std::uintptr_t candidate = anchor + static_cast<std::ptrdiff_t>(slot) * 0x80;
            std::uint32_t id = 0;
            if (!read(candidate + 8, &id, sizeof(id))) {
                continue;
            }
            const char* name = name_of(id);
            if (name == nullptr) {
                continue;
            }
            logger::info("bootflow:  0x{:012X}  {:+5} slots  id {:#010X}  {}{}", candidate, slot,
                         id, name, id == kStinger ? "   <<< the one the mod redirects" : "");
            if (id == kStinger) {
                hex_dump("stinger", candidate, 0xC0);
            }
            ++found;
        }
        logger::info("bootflow:    {} named node(s) on the grid", found);
    }

    // Patch from here, not from the heap scan.
    //
    // The scan is unreliable: it depends on the heap having grown, on the right
    // region coming up early, and on the session lasting long enough. Three
    // runs in a row it never reached the string, so the last test measured
    // nothing at all.
    //
    // This walk, by contrast, works every time -- and the flow's strings sit
    // within a few hundred kilobytes of a node, which is how they were found in
    // the first place. It also runs at the first change of activity, which is
    // before the stinger hands over to the legal screen.
    if (g_skip_intro.load(std::memory_order_relaxed) && g_patched.load() == 0) {
        std::uintptr_t node = 0;
        read(nodes - 8 + 8, &node, sizeof(node));
        if (node != 0) {
            // Written where it stands.
            //
            // There is no pointer to redirect -- the search for one found none
            // anywhere near the node, and that fits what the file is: RBF keeps
            // its strings inline, so the structure reads them in place. Which is
            // also why the very first attempt worked at all, loop and all.
            constexpr std::ptrdiff_t kWindow = 64 * 1024 * 1024;
            const std::uintptr_t from = node > kWindow ? node - kWindow : 0;

            // The scene names first, since they are the point now.
            for (const auto& scene : kScenes) {
                const std::size_t len = std::strlen(scene.from);
                for (std::uintptr_t at = from; at < node + kWindow; ++at) {
                    char buffer[64]{};
                    if (!read(at, buffer, len) || std::memcmp(buffer, scene.from, len) != 0) {
                        continue;
                    }
                    __try {
                        std::memcpy(reinterpret_cast<char*>(at), scene.to, len);
                        logger::info("intro: scene at 0x{:012X}: \"{}\" -> \"{}\"", at,
                                     scene.from, scene.to);
                        g_patched.fetch_add(1);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {
                        logger::info("intro: the scene write at 0x{:012X} faulted", at);
                    }
                    break;
                }
            }

            // Who reads the stinger's link? Ask the CPU.
            //
            // Ghidra will not say: the resolver is reached through tables its
            // analysis never resolved, and three different routes into the flow
            // code ended in debug infrastructure. A read watchpoint does not
            // care how the address was computed -- it fires on the access, and
            // the instruction it reports is the resolver we have been looking
            // for. This is the same technique that found the FOV write site
            // when static analysis could not.
            //
            // "^.legal_screen" is the right target: it is the stinger's
            // to_legal, and it is read when the video ends -- which is after
            // this walk runs, so the watchpoint is armed in time.
            {
                constexpr const char* kLink = "^.legal_screen";
                const std::size_t link_len = std::strlen(kLink);
                for (std::uintptr_t at = from; at < node + kWindow; ++at) {
                    char buffer[32]{};
                    if (!read(at, buffer, link_len + 1) ||
                        std::memcmp(buffer, kLink, link_len) != 0 || buffer[link_len] != 0) {
                        continue;
                    }
                    logger::info("intro: watching reads of \"{}\" at 0x{:012X} for 25 s", kLink,
                                 at);
                    watchpoint::find_writers(at, g_base, 25000, watchpoint::Trap::ReadsAndWrites);
                    break;
                }
            }

            const std::size_t needle = std::strlen(kFromPath);
            for (std::uintptr_t at = from; at < node + kWindow; ++at) {
                char buffer[64]{};
                if (!read(at, buffer, needle) || std::memcmp(buffer, kFromPath, needle) != 0) {
                    continue;
                }
                __try {
                    char* target = reinterpret_cast<char*>(at);
                    std::memcpy(target, kToPath, sizeof(kToPath) - 1);
                    std::memset(target + sizeof(kToPath) - 1, 0, needle - (sizeof(kToPath) - 1));
                    logger::info("intro: 0x{:012X} ({:+} from a node): \"{}\" -> \"{}\"", at,
                                 static_cast<std::ptrdiff_t>(at) -
                                     static_cast<std::ptrdiff_t>(node),
                                 kFromPath, kToPath);
                    g_patched.fetch_add(1);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    logger::info("intro: the write at 0x{:012X} faulted", at);
                }
                break;
            }
            if (g_patched.load() == 0) {
                logger::info("intro: \"{}\" not within 64 MB of a node", kFromPath);
            }
        }
    }

    logger::info("bootflow: --- done ---");
}

// Collecting and scanning are different jobs, so they get different threads.
//
// A slow round used to block the next stocktake: the run before this scanned
// 415 MB from 19.8 s to 30.3 s and never looked for new regions in between --
// which is exactly when the flow file is loaded and exactly the memory worth
// looking at. The transition we are trying to beat happened at 23.3 s, in the
// middle of that blind stretch.
//
// So one thread does nothing but collect, every 150 ms, and the scanners take
// the newest region first. Memory that appeared a moment ago is where a file
// loaded a moment ago will be.
DWORD WINAPI collector_thread(LPVOID) {
    const ULONGLONG deadline = GetTickCount64() + 120000;
    while (GetTickCount64() < deadline && g_patched.load() == 0) {
        EnterCriticalSection(&g_seen_lock);
        collect_candidates();
        LeaveCriticalSection(&g_seen_lock);
        Sleep(150);
    }
    return 0;
}

DWORD WINAPI early_thread(LPVOID) {
    // Rounds, not one pass.
    //
    // The first version scanned at load and finished in 0.42 s -- 700 MB across
    // two regions at about 1.6 GB/s, so speed was never the problem. It found
    // nothing because at that moment the flow is not parsed and the other 365
    // regions do not exist yet. Throughput that good can simply be spent again:
    // collect, scan, repeat, while the boot builds the heap underneath.
    // Two minutes, because the heap arrives in one lump.
    //
    // Round 224 brought 3782 MB of new regions at once and the forty-second
    // deadline expired in the middle of reading it. The rounds themselves are
    // cheap now, so the limit is the only thing that was still cutting the pass
    // short.
    const ULONGLONG deadline = GetTickCount64() + 120000;
    for (;;) {
        if (GetTickCount64() > deadline) {
            break;
        }
        int index = -1;
        EnterCriticalSection(&g_seen_lock);
        if (g_candidate_count > 0) {
            index = --g_candidate_count;  // newest first
        }
        LeaveCriticalSection(&g_seen_lock);
        if (index < 0) {
            Sleep(20);  // the collector will bring more
            continue;
        }
        const Candidate region = g_candidates[index];
        mark_read(region.base, region.size);
        std::size_t at = 0;
        while (at < region.size) {
            constexpr std::size_t kSlice = 8u * 1024 * 1024;
            const std::size_t length =
                (region.size - at) < kSlice ? (region.size - at) : kSlice;
            at += scan_slice(region.base + at, length);
        }
    }
    if (g_threads_done.fetch_add(1) == 3) {
        logger::info("early: threads finished, {} path(s)", g_paths_seen);
    }
    return 0;
}

}  // namespace

void set_skip_intro(bool on) {
    g_skip_intro.store(on, std::memory_order_relaxed);
}

// Patch the bytes on their way in from disk.
//
// Every attempt so far has raced the game for memory that already exists, and
// lost: the account picker follows its link before second six, the flow file is
// parsed before that, and nothing can be found reliably in between. The one
// moment that is certainly earlier than all of it is the read itself.
//
// The .ymt lives in an RPF and arrives through ReadFile, which is kernel32 --
// statically imported, hooked while the plugin loads, entirely outside Arxan's
// reach. If the block that comes back contains the link, it is patched before
// anything has looked at it.
using ReadFileFn = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
ReadFileFn g_readfile_original = nullptr;

BOOL WINAPI readfile_detour(HANDLE file, LPVOID buffer, DWORD to_read, LPDWORD read_out,
                            LPOVERLAPPED overlapped) {
    const BOOL ok = g_readfile_original(file, buffer, to_read, read_out, overlapped);
    if (!ok || buffer == nullptr || read_out == nullptr || !g_skip_intro.load() ||
        g_patched.load() > 0) {
        return ok;
    }

    const DWORD got = *read_out;
    const std::size_t needle = std::strlen(kFromPath);
    if (got < needle) {
        return ok;
    }

    __try {
        char* data = static_cast<char*>(buffer);
        for (std::size_t i = 0; i + needle <= got; ++i) {
            if (data[i] != kFromPath[0] || std::memcmp(data + i, kFromPath, needle) != 0) {
                continue;
            }
            std::memcpy(data + i, kToPath, sizeof(kToPath) - 1);
            std::memset(data + i + sizeof(kToPath) - 1, 0, needle - (sizeof(kToPath) - 1));
            g_patched.fetch_add(1);
            logger::info("intro: patched in a {} byte read, at offset {} -- \"{}\" is now \"{}\"",
                         got, i, kFromPath, kToPath);
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return ok;
}

// Oodle, which is where the bytes first exist as text.
//
// ReadFile never fired: the game does not read its archives that way. But RPF
// contents are compressed, and the decompressing is done by oo2core_5_win64.dll
// -- an ordinary DLL in the game folder, statically imported, no Arxan.
//
// Its output buffer is the first moment our string exists at all, and it exists
// there before the parser has seen it. That is as early as an in-process patch
// can possibly be.
using OodleDecompressFn = std::intptr_t(*)(const void*, std::intptr_t, void*, std::intptr_t,
                                           int, int, int, void*, void*, void*, void*, void*,
                                           std::intptr_t, int);
OodleDecompressFn g_oodle_original = nullptr;

std::intptr_t oodle_detour(const void* src, std::intptr_t src_size, void* dst,
                           std::intptr_t dst_size, int a, int b, int c, void* d, void* e, void* f,
                           void* g, void* h, std::intptr_t i, int j) {
    const std::intptr_t produced =
        g_oodle_original(src, src_size, dst, dst_size, a, b, c, d, e, f, g, h, i, j);

    if (produced <= 0 || dst == nullptr || !g_skip_intro.load() || g_patched.load() > 0) {
        return produced;
    }
    const std::size_t needle = std::strlen(kFromPath);
    if (static_cast<std::size_t>(produced) < needle) {
        return produced;
    }

    __try {
        char* data = static_cast<char*>(dst);
        const std::size_t span = static_cast<std::size_t>(produced);
        for (std::size_t at = 0; at + needle <= span; ++at) {
            if (data[at] != kFromPath[0] || std::memcmp(data + at, kFromPath, needle) != 0) {
                continue;
            }
            std::memcpy(data + at, kToPath, sizeof(kToPath) - 1);
            std::memset(data + at + sizeof(kToPath) - 1, 0, needle - (sizeof(kToPath) - 1));
            g_patched.fetch_add(1);
            logger::info("intro: patched in a {} byte decompress, at offset {} --"
                         " \"{}\" is now \"{}\"",
                         produced, at, kFromPath, kToPath);
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return produced;
}

ParsePathFn g_parse_original = nullptr;

// What we hand the parser instead, and when.
//
// "^.legal_screen" is the stinger's to_legal: replacing it sends the boot past
// the legal screen to where the legal screen itself goes.
//
// The account picker's link to the stinger is parsed earlier, possibly before
// this hook exists; it is listed anyway, because if it is caught the intro
// video goes too, and if it is not, nothing is lost.
struct Substitution {
    const char* from;
    const char* to;
};
// One "^." more than the file says, because the runtime flow has one level
// more than the file.
//
// The substitution worked -- both screens gone, no legal_screen activity in the
// log at all -- and left a black screen, which is what a target that resolves to
// nothing looks like. The reason is in the parser's own output:
//
//   feedback_context_switch.boot_screen_host.sign_in_flow_activity_sentinel.
//   account_picker_activity_sentinel.account_picker_wrapper
//
// There is a sign_in_flow_activity_sentinel in there, and the .ymt extracted
// from the game does not contain it. The boot flow is extended at runtime, so
// from account_picker_wrapper "^.^." reaches that sentinel rather than
// boot_screen_host, and the path went nowhere.
//
// Three steps up, then. This is also a warning for anything else read out of
// that file: it describes the boot, but not the one that runs.
constexpr Substitution kSubstitutions[] = {
    {"^.legal_screen", "^.^.^.profile_flow_activity_sentinel.wait_for_profile"},
    {"^.^.legal_screen_activity_sentinel.stinger",
     "^.^.^.profile_flow_activity_sentinel.wait_for_profile"},
};

void parse_path_detour(void* out, const char* path) {
    if (path != nullptr && g_skip_intro.load(std::memory_order_relaxed)) {
        __try {
            for (const auto& s : kSubstitutions) {
                if (std::strcmp(path, s.from) != 0) {
                    continue;
                }
                logger::info("intro: parsing \"{}\" -- handing it \"{}\" instead", s.from, s.to);
                g_parse_original(out, s.to);
                g_patched.fetch_add(1);
                return;
            }
            // Everything else is logged once so the boot's own paths are on
            // record -- this is the first time we can see them as they are used
            // rather than by hunting for them in the heap.
            static std::atomic<int> seen{0};
            if (seen.fetch_add(1) < 40) {
                logger::info("intro:   parse \"{}\"", path);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_parse_original(out, path);
}

void hook_parse_path() {
    auto* target = reinterpret_cast<void*>(g_base + kParsePath);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&parse_path_detour),
                      reinterpret_cast<void**>(&g_parse_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("intro: hooking the path parser failed");
        return;
    }
    logger::info("intro: path parser hooked at module +0x{:X}", kParsePath);
}

void hook_oodle() {
    HMODULE oodle = GetModuleHandleW(L"oo2core_5_win64.dll");
    if (oodle == nullptr) {
        logger::info("intro: oo2core_5_win64.dll not loaded yet");
        return;
    }
    auto* target = GetProcAddress(oodle, "OodleLZ_Decompress");
    if (target == nullptr) {
        logger::info("intro: OodleLZ_Decompress not found");
        return;
    }
    if (MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&oodle_detour),
                      reinterpret_cast<void**>(&g_oodle_original)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(target)) != MH_OK) {
        logger::info("intro: hooking OodleLZ_Decompress failed");
        return;
    }
    logger::info("intro: watching OodleLZ_Decompress for the boot flow's link");
}

// One layer down, where ReadFile itself ends up.
//
// Neither ReadFile nor Oodle ever fired, so the game reaches its archives by
// some other path. ReadFile is only a wrapper around NtReadFile, and an engine
// with its own streaming layer may well call that directly -- in which case
// everything above it is invisible, which is exactly what the log shows.
using NtReadFileFn = LONG(NTAPI*)(HANDLE, HANDLE, void*, void*, void*, void*, ULONG, void*, void*);
NtReadFileFn g_ntread_original = nullptr;

LONG NTAPI ntread_detour(HANDLE file, HANDLE event, void* apc, void* apc_ctx, void* status,
                         void* buffer, ULONG length, void* offset, void* key) {
    const LONG result =
        g_ntread_original(file, event, apc, apc_ctx, status, buffer, length, offset, key);

    if (result != 0 || buffer == nullptr || !g_skip_intro.load() || g_patched.load() > 0) {
        return result;
    }
    const std::size_t needle = std::strlen(kFromPath);
    if (length < needle) {
        return result;
    }

    __try {
        char* data = static_cast<char*>(buffer);
        for (std::size_t at = 0; at + needle <= length; ++at) {
            if (data[at] != kFromPath[0] || std::memcmp(data + at, kFromPath, needle) != 0) {
                continue;
            }
            std::memcpy(data + at, kToPath, sizeof(kToPath) - 1);
            std::memset(data + at + sizeof(kToPath) - 1, 0, needle - (sizeof(kToPath) - 1));
            g_patched.fetch_add(1);
            logger::info("intro: patched in a {} byte NtReadFile, at offset {} --"
                         " \"{}\" is now \"{}\"",
                         length, at, kFromPath, kToPath);
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return result;
}

void hook_ntreadfile() {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto* target = ntdll != nullptr ? GetProcAddress(ntdll, "NtReadFile") : nullptr;
    if (target == nullptr) {
        logger::info("intro: no NtReadFile to hook");
        return;
    }
    if (MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&ntread_detour),
                      reinterpret_cast<void**>(&g_ntread_original)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(target)) != MH_OK) {
        logger::info("intro: hooking NtReadFile failed");
        return;
    }
    logger::info("intro: watching NtReadFile too");
}

void hook_readfile() {
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    auto* target = kernel != nullptr ? GetProcAddress(kernel, "ReadFile") : nullptr;
    if (target == nullptr) {
        logger::info("intro: no ReadFile to hook");
        return;
    }
    if (MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&readfile_detour),
                      reinterpret_cast<void**>(&g_readfile_original)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(target)) != MH_OK) {
        logger::info("intro: hooking ReadFile failed");
        return;
    }
    logger::info("intro: watching ReadFile for the boot flow's link");
}

void init(std::uintptr_t module_base, bool enabled) {
    g_base = module_base;
    g_enabled.store(enabled, std::memory_order_relaxed);
    if (!enabled) {
        // Said out loud, because the alternative wasted a startup: the setting
        // was in the ini, the parser never reached it, and the silence looked
        // exactly like a plugin that had run and found nothing.
        logger::info("bootflow: off (DumpBootFlow is not set)");
        return;
    }
    if (g_skip_intro.load()) {
        hook_oodle();
        hook_readfile();
        hook_ntreadfile();
    }

    InitializeCriticalSection(&g_seen_lock);
    collect_candidates();
    if (HANDLE collector = CreateThread(nullptr, 0, &collector_thread, nullptr, 0, nullptr)) {
        CloseHandle(collector);
    }
    for (int i = 0; i < 4; ++i) {
        if (HANDLE thread = CreateThread(nullptr, 0, &early_thread, nullptr, 0, nullptr)) {
            CloseHandle(thread);
        }
    }

    if (g_skip_intro.load()) {
        hook_parse_path();
    }

    std::uintptr_t global = 0;
    read(module_base + kManagerGlobal, &global, sizeof(global));
    logger::info("bootflow: armed. module 0x{:012X}, the manager global holds 0x{:012X}",
                 module_base, global);
}


void tick() {
    if (!g_enabled.load(std::memory_order_relaxed) || g_base == 0) {
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now < g_next) {
        return;
    }
    // Fast once it answers, slow while it cannot.
    //
    // The stinger never showed up, and the timings say why: the predicate
    // becomes callable 3.2 s in, the legal screen arrives 1.2 s after that, and
    // a 250 ms tick takes about five samples in between. The stinger is in
    // there, or just before it, and five samples is not enough to see a state
    // that lasts a moment.
    //
    // While the code is still encrypted there is nothing to gain from asking
    // often, so the retry stays lazy and only the working phase goes fast.
    g_next = now + (g_faults > 0 ? 100 : 30);

    // The predicate first, on its own, because it is the cheapest possible test
    // of whether these offsets mean anything at all in this build of the game.
    const auto predicate = reinterpret_cast<PredicateFn>(g_base + kOnLegalScreen);
    int on = -1;
    __try {
        on = predicate() != 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Keep trying rather than give up.
        //
        // The first run of this gave up on the first fault and called the
        // offsets wrong. They may well be right: RDR2.exe is Arxan-packed and a
        // function's body is still encrypted until the game has run it once --
        // which is why the letterbox signatures in this same plugin need
        // several seconds and a retry loop before they exist at all. Calling
        // into an encrypted body faults exactly like a wrong address does.
        //
        // So: same treatment as the signature scan. Try for two minutes, say so
        // once at the start and once at the end, and stay quiet in between.
        const int n = ++g_faults;
        if (n == 1) {
            logger::info("bootflow: the predicate faults -- probably still encrypted, retrying");
        } else if (n == kMaxFaults) {
            logger::info("bootflow: still faulting after {} tries over {} s -- giving up. Either"
                         " the offsets are wrong for this build, or the flow never ran.",
                         n, n / 4);
            g_enabled.store(false, std::memory_order_relaxed);
        }
        return;
    }

    if (g_faults > 0) {
        logger::info("bootflow: the predicate answers now, after {} faulted tries ({:.1f} s)",
                     g_faults, static_cast<double>(g_faults) / 4.0);
        g_faults = 0;
    }

    (void)on;

    // Dump on every change of activity, not only on the legal screen.
    //
    // The first successful walk arrived too late: by the time the predicate
    // said yes, the flow was already on legal_screen and the stinger -- whose
    // to_legal link is the one the .ymt mods redirect -- had been and gone.
    // Watching the activity id catches each state as it becomes current.
    std::uint32_t activity = 0;
    if (!current_activity(&activity) || activity == g_activity) {
        return;
    }
    g_activity = activity;
    const char* name = name_of(activity);
    logger::info("bootflow: activity is now {:#010X}{}{}", activity,
                 name != nullptr ? "  " : "", name != nullptr ? name : "");
    if (g_dumps < kMaxDumps) {
        ++g_dumps;
        dump_flow();
    }
}

}  // namespace bootflow
