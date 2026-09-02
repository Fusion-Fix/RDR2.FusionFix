#include "loadprobe.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "assetstore.h"
#include "log.h"
#include "mem.h"
#include "provider.h"

namespace loadprobe {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// The store load method LML hooks -- and that is why this does not hook it.
//
// Both used MinHook on the same function, which is the one thing two hooking
// libraries cannot share: the second to install copies the already-patched
// prologue into its trampoline, so "call the original" jumps back into the first
// detour and the stack runs out. The loading screen died on the first run with
// both present, and it was not the store addresses or the ordering, it was this.
//
// So the entry is taken in the vtable instead of in the function. The two
// compose: our pointer is what the dispatch reads, we call what was there, and
// what was there is whatever LML patched. We end up outermost, which is also the
// right place for the measurement -- the request can be read before LML sees it
// and again afterwards, and the difference is the answer.
// Both of them, because one was not enough.
//
// The run of 2026-09-02 resolved the texture to txd streaming index 144452, went
// through every beard length, saw 424 loads and watched none of them.
//
// That is not evidence the asset does not come through here, and saying so was
// too quick. A hash-named file out of a mod may belong to a beard length nobody
// is wearing, or to John before he is playable -- an asset that never loads
// cannot be seen loading, and nothing in that run established it should have.
//
// LML hooks two store load methods and we had hooked one. `+0x2BAB784` is the
// other, its vtable entry is at `+0x366F4C8`, and 424 loads for a whole session
// is low enough on its own to say that one of these covers a small part of what
// the game streams.
struct Slot {
    std::uintptr_t function;  // for the log
    std::uintptr_t entry;     // the vtable pointer we take
};

constexpr Slot kSlots[] = {
    {0x2BAB690, 0x366F818},
    {0x2BAB784, 0x366F4C8},
};
constexpr std::size_t kSlotCount = sizeof(kSlots) / sizeof(kSlots[0]);

// From the decompilation of the descriptor constructor:
//
//     count = request[0] + request[1]
//     record i at request + 0x10 + i * 0x18
//         +0x00  a pointer
//         +0x08  a pointer
//         +0x10  a 56-bit field
constexpr std::size_t kRecords = 0x10;
constexpr std::size_t kRecordStride = 0x18;
constexpr std::size_t kMaxRecords = 12;
constexpr std::size_t kHeadBytes = 32;

// Everything full width. A byte-sized argument declared as `int` truncated a
// register and crashed the game once in this project already.
using LoadFn = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t);
LoadFn g_original[kSlotCount]{};
std::uintptr_t g_module_base = 0;

struct Record {
    std::uintptr_t first;
    std::uintptr_t second;
    std::uint64_t packed;
    bool read;
    std::uint8_t head[kHeadBytes];

    // The same bytes once the original has run.
    //
    // Before the call the buffers hold zeros, a pointer in the 0x50xxxxxx space
    // and a four-byte mark -- allocated and not filled with anything that looks
    // like an asset. Whether the read happens inside this call is the last
    // question of the whole line, and one comparison answers it: unchanged means
    // the bytes arrive somewhere else and this is as late as every other point
    // tried; different means they arrive here, and here is where a file goes.
    bool read_after;
    std::uint8_t after[kHeadBytes];
};

struct Captured {
    std::uintptr_t store;
    std::uint32_t slot;
    std::uint32_t base_index;
    bool base_read;
    std::uint8_t counters[2];
    std::uint32_t records;
    Record record[kMaxRecords];
};

// A handful, in full. One is enough to read the layout; a few guard against
// reading a single odd one as the rule.
constexpr std::size_t kRing = 24;
Captured g_ring[kRing]{};
std::atomic<unsigned long long> g_written{0};
std::atomic<unsigned long long> g_read{0};
std::atomic<unsigned long long> g_calls{0};
std::atomic<unsigned long long> g_seen{0};

// Three of them, and they are allocated once at startup.
//
// Two steps in one mechanism. **Copy** the buffer before the original runs --
// that is the raw, unrelocated resource, which is a correctly laid out file we
// could never have built ourselves and can now simply harvest. **Write the same
// bytes straight back** before calling on, which changes nothing and therefore
// tests only one thing: whether writing here is allowed at all.
//
// If that crashes, the write path is the fault and no payload was involved. If it
// does not, writing is safe and only content can be wrong from here on -- which
// is the separation every failure tonight lacked.
constexpr std::size_t kHarvest = 3;
constexpr std::size_t kHarvestMax = 2 * 1024 * 1024;

struct Harvest {
    std::uint8_t* bytes;
    std::size_t size;
    std::uint32_t index;
    bool written_back;
    std::atomic<bool> ready;
};

Harvest g_harvest[kHarvest]{};
std::atomic<std::size_t> g_harvested{0};

// Step three: give one back, changed.
//
// Keyed on the streaming index rather than on a name, because the index is in
// the arguments and a name would need the store identified -- and the store these
// come from, `module + 0x5A89F40`, is not one the name recipe reaches. It is also
// the honest key: it is what the game is actually asking for.
//
// A file in `inject\` named the way `harvest\` names them -- `<index>_<size>.bin`
// -- is written into the buffer in place of what is there, and only when both the
// index and the size match. A size mismatch means a different page layout, which
// is the one thing that cannot be fixed up afterwards, so it is refused rather
// than truncated.
struct Injection {
    std::uint32_t index;
    std::size_t size;
    std::uint8_t* bytes;
    bool used;
};

constexpr std::size_t kMaxInjections = 8;
Injection g_inject[kMaxInjections]{};
std::atomic<std::size_t> g_injections{0};

// Which asset to work on, by name, instead of whatever loads first.
//
// Taking the first three single-page requests answered "can we write here", and
// it cannot answer anything else: nobody knows what those three were. A test you
// cannot look at is not a test.
//
// So a line in `harvest.txt` names an asset -- `amb_wander@code_human_sack_wander@male_a@walk`,
// say -- and it is resolved the way this project resolves every name: joaat,
// then find_slot across the stores it knows, then base index plus slot. That
// number is the streaming index, and it is what the load method is called with.
//
// Empty or missing means the old behaviour, which is still the right thing for
// answering a question about the mechanism rather than about an asset.
constexpr std::size_t kMaxTargets = 4;
std::uint32_t g_target[kMaxTargets]{};
std::atomic<std::size_t> g_targets{0};

bool wanted(std::uint32_t index) {
    const std::size_t count = g_targets.load(std::memory_order_relaxed);
    if (count == 0) {
        return true;  // no list: take what comes, as before
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (g_target[i] == index) {
            return true;
        }
    }
    return false;
}

// The ring only holds the first kRing calls; anything later has no record.
bool c_records_one(unsigned long long call);
void note_store(std::uintptr_t store, std::uint32_t base);

bool poke(std::uintptr_t to, const void* from, std::size_t count) {
    __try {
        std::memcpy(reinterpret_cast<void*>(to), from, count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool peek(std::uintptr_t from, void* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Copies and returns. Nothing here writes to the log, allocates, or takes a
// lock: deviceprobe established what file I/O on the game's own thread inside a
// function it calls constantly amounts to, and it is not a diagnostic.
std::uintptr_t detour(std::size_t which, std::uintptr_t store, std::uintptr_t slot,
                      std::uintptr_t request) {
    // Which request this is, and whether we care about it.
    //
    // With no target list this takes the first kRing calls, which is right for a
    // question about the mechanism. With one it must take the named asset
    // *whenever* it loads -- a beard texture is nowhere near the first
    // twenty-four requests, and gating on the call number would have watched the
    // wrong part of the session and reported the silence as a result.
    std::uint32_t base = 0;
    const bool base_ok = peek(store + 8, &base, sizeof(base));
    const std::uint32_t index = base_ok ? base + static_cast<std::uint32_t>(slot) : 0;
    // Counted before the filter, and that is the point.
    //
    // With a target list the probe is silent about everything else, so "no lines
    // in the log" would have two readings: the asset never loaded, or something
    // intercepted the load before it reached us. A total makes those different
    // -- thousands of loads and none of them ours says one thing, no loads at all
    // says another.
    g_seen.fetch_add(1, std::memory_order_relaxed);
    note_store(store, base);

    const bool targeting = g_targets.load(std::memory_order_relaxed) != 0;
    if (targeting && !wanted(index)) {
        return g_original[which](store, slot, request);
    }

    const unsigned long long call = g_calls.fetch_add(1, std::memory_order_relaxed);
    if (call < kRing) {
        Captured& out = g_ring[call % kRing];
        std::memset(&out, 0, sizeof(out));
        out.store = store;
        out.slot = static_cast<std::uint32_t>(slot);
        out.base_read = base_ok;
        out.base_index = base;

        std::uintptr_t list = 0;
        if (peek(request, &list, sizeof(list)) && list != 0 &&
            peek(list, out.counters, sizeof(out.counters))) {
            const std::uint32_t total =
                static_cast<std::uint32_t>(out.counters[0]) + out.counters[1];
            out.records = total < kMaxRecords ? total : kMaxRecords;
            for (std::uint32_t i = 0; i < out.records; ++i) {
                const std::uintptr_t at = list + kRecords + i * kRecordStride;
                Record& record = out.record[i];
                peek(at + 0x00, &record.first, sizeof(record.first));
                peek(at + 0x08, &record.second, sizeof(record.second));
                peek(at + 0x10, &record.packed, sizeof(record.packed));
                record.packed &= 0x00FFFFFFFFFFFFFFull;
                // The buffer is the second field, not the first.
                //
                // The first run printed 0x0000000050000000 there -- a flag or a
                // size class, not an address -- so the head never got read and
                // the one question this probe exists for went unanswered. The
                // second field is page-aligned heap and the 56-bit field is a
                // size: 0x90000 for the first request, 0xD0000 for the next.
                if (record.second != 0) {
                    record.read = peek(record.second, record.head, sizeof(record.head));
                }
            }
        }
    }

    // Harvest and write back, before the fixup turns the pointers real.
    if (call < kRing) {
        const Captured& c = g_ring[call % kRing];
        if (c.records == 1 && c.record[0].second != 0 && c.record[0].packed != 0 &&
            c.record[0].packed <= kHarvestMax) {
            const std::size_t at = g_harvested.fetch_add(1, std::memory_order_relaxed);
            if (at < kHarvest && g_harvest[at].bytes != nullptr) {
                Harvest& h = g_harvest[at];
                const std::size_t size = static_cast<std::size_t>(c.record[0].packed);
                if (peek(c.record[0].second, h.bytes, size)) {
                    h.size = size;
                    h.index = index;
                    h.written_back = poke(c.record[0].second, h.bytes, size);
                    h.ready.store(true, std::memory_order_release);
                }
            }
        }
    }

    // And the substitution, in the same window: after the raw bytes are there,
    // before the fixup turns the pointers real.
    if (c_records_one(call)) {
        const Captured& c = g_ring[call % kRing];
        const std::size_t size = static_cast<std::size_t>(c.record[0].packed);
        for (std::size_t i = 0; i < g_injections.load(std::memory_order_relaxed); ++i) {
            Injection& in = g_inject[i];
            if (in.index != index || in.size != size || in.bytes == nullptr) {
                continue;
            }
            in.used = poke(c.record[0].second, in.bytes, in.size);
            break;
        }
    }

    const std::uintptr_t result = g_original[which](store, slot, request);

    if (call < kRing) {
        Captured& out = g_ring[call % kRing];
        for (std::uint32_t i = 0; i < out.records; ++i) {
            Record& record = out.record[i];
            if (record.second != 0) {
                record.read_after = peek(record.second, record.after, sizeof(record.after));
            }
        }
        g_written.fetch_add(1, std::memory_order_relaxed);
    }
    return result;
}

bool c_records_one(unsigned long long call) {
    return call < kRing && g_ring[call % kRing].records == 1 &&
           g_ring[call % kRing].record[0].second != 0 && g_ring[call % kRing].record[0].packed != 0;
}

// Resolves the names in `harvest.txt` to streaming indices.
//
// Same four places a name can live and the same lookup `provider` uses, so a
// name that works there works here. The log prints the store, the slot and the
// index, which is also the file name the harvest will get -- so the round trip
// from "I want to change this animation" to "this is the file" is one line each
// way.
// Names still waiting for a store to know them.
std::vector<std::string> g_pending;

// Which stores come through these functions at all.
//
// The question the single-asset test could not answer, and this one does not
// depend on any particular asset loading: every distinct store pointer seen, with
// a count. If the texture store never appears across a whole session then
// textures do not stream through here, whatever any one beard was doing -- and if
// it does appear, then the earlier silence was about that file and not about the
// path.
constexpr std::size_t kMaxStores = 16;
struct Seen {
    std::uintptr_t store;
    std::uint32_t base;
    std::atomic<unsigned long long> count;
};
Seen g_stores[kMaxStores]{};
std::atomic<std::size_t> g_store_count{0};

void note_store(std::uintptr_t store, std::uint32_t base) {
    const std::size_t count = g_store_count.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < count; ++i) {
        if (g_stores[i].store == store) {
            g_stores[i].count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    if (count >= kMaxStores) {
        return;
    }
    g_stores[count].store = store;
    g_stores[count].base = base;
    g_stores[count].count.store(1, std::memory_order_relaxed);
    g_store_count.store(count + 1, std::memory_order_release);
}

// Asks again for the ones that are not resolved yet.
//
// Once was not enough. `assetstore::populated` only asks ClipStore, and the run
// of 2026-09-02 looked up a texture twenty-four seconds in and got "in none of
// the stores" -- TxdStore fills later than that, and the same hash had resolved
// perfectly well at forty-five seconds two days earlier. A single attempt turned
// a timing difference into a wrong answer.
void resolve_pending(std::uintptr_t module_base) {
    for (auto it = g_pending.begin(); it != g_pending.end() && g_targets < kMaxTargets;) {
        std::uint32_t index = 0;
        const char* store = nullptr;
        if (std::uint32_t hash = 0; provider::parse_hash_name(it->c_str(), &hash)) {
            store = provider::locate_hash(module_base, hash, &index);
        } else {
            store = provider::locate(module_base, it->c_str(), &index);
        }
        if (store == nullptr) {
            ++it;
            continue;
        }
        g_target[g_targets.fetch_add(1, std::memory_order_relaxed)] = index;
        logger::info("load: \"{}\" is {} streaming index {} -- its harvest will be named", *it,
                     store, index);
        logger::info("load:   {}_<size>.bin", index);
        it = g_pending.erase(it);
    }
}

void load_targets(std::uintptr_t module_base) {
    std::filesystem::path where;
    for (const std::filesystem::path& root : provider::folders()) {
        std::filesystem::path candidate = root;
        candidate.remove_filename();
        candidate /= L"harvest.txt";
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            where = candidate;
            break;
        }
    }
    if (where.empty()) {
        logger::info("load: no harvest.txt -- taking the first requests that come");
        return;
    }

    std::ifstream in(where);
    std::string line;
    while (std::getline(in, line) && g_targets < kMaxTargets) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        // A name that is already a hash is taken as one, exactly as the update
        // folder does it -- files a mod tool could not name are written
        // `0xA5804433`, and hashing that would hash the hash.
        g_pending.push_back(line);
    }
    logger::info("load: {} name(s) from {}, resolving until the stores know them",
                 g_pending.size(), where.string());
    resolve_pending(module_base);
}

// Loads `inject\` once, on our own thread.
void load_injections() {
    std::filesystem::path where = logger::path();
    if (where.empty()) {
        return;
    }
    where.remove_filename();
    where /= L"inject";
    std::error_code ec;
    if (!std::filesystem::is_directory(where, ec)) {
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(where, ec)) {
        if (ec || !entry.is_regular_file(ec) || g_injections >= kMaxInjections) {
            break;
        }
        unsigned index = 0;
        unsigned long long size = 0;
        if (std::sscanf(entry.path().filename().string().c_str(), "%u_%llu.bin", &index, &size) !=
            2) {
            logger::info("load: {} is not named <index>_<size>.bin -- ignored",
                         entry.path().filename().string());
            continue;
        }
        const auto actual = static_cast<unsigned long long>(entry.file_size(ec));
        if (ec || actual != size) {
            logger::info("load: {} is {} bytes but its name says {} -- ignored",
                         entry.path().filename().string(), actual, size);
            continue;
        }

        auto* bytes = static_cast<std::uint8_t*>(
            VirtualAlloc(nullptr, static_cast<SIZE_T>(size), MEM_COMMIT | MEM_RESERVE,
                         PAGE_READWRITE));
        std::ifstream in(entry.path(), std::ios::binary);
        if (bytes == nullptr || !in ||
            !in.read(reinterpret_cast<char*>(bytes), static_cast<std::streamsize>(size))) {
            logger::info("load: {} could not be read", entry.path().string());
            continue;
        }
        const std::size_t at = g_injections.fetch_add(1, std::memory_order_relaxed);
        g_inject[at] = {index, static_cast<std::size_t>(size), bytes, false};
        logger::info("load: will substitute streaming index {} with {} bytes from {}", index, size,
                     entry.path().filename().string());
    }
}

// One thunk per slot: a vtable entry carries nothing saying which it is. Two is
// few enough to write out, and generating stubs the way packprobe does would be
// more machinery than two lines deserve.
std::uintptr_t detour_0(std::uintptr_t store, std::uintptr_t slot, std::uintptr_t request) {
    return detour(0, store, slot, request);
}
std::uintptr_t detour_1(std::uintptr_t store, std::uintptr_t slot, std::uintptr_t request) {
    return detour(1, store, slot, request);
}

using Detour = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t);
constexpr Detour kDetours[kSlotCount] = {detour_0, detour_1};

std::string printable(const std::uint8_t* bytes, std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        out += (bytes[i] >= 0x20 && bytes[i] < 0x7F) ? static_cast<char>(bytes[i]) : '.';
    }
    return out;
}

// Writing the harvest out, from our own thread rather than the game's.
void save(Harvest& h) {
    std::filesystem::path where = logger::path();
    if (where.empty()) {
        return;
    }
    where.remove_filename();
    where /= L"harvest";
    std::error_code ec;
    std::filesystem::create_directories(where, ec);

    char name[64]{};
    std::snprintf(name, sizeof(name), "%u_%zu.bin", h.index, h.size);
    where /= name;

    std::ofstream out(where, std::ios::binary | std::ios::trunc);
    if (!out) {
        logger::info("load: {} could not be written", where.string());
        return;
    }
    out.write(reinterpret_cast<const char*>(h.bytes), static_cast<std::streamsize>(h.size));
    logger::info("load: harvested {} bytes to {}", h.size, where.string());
    logger::info("load:   writing the same bytes back {}",
                 h.written_back ? "succeeded" : "FAILED -- the buffer is not writable");
}

DWORD WINAPI drain(LPVOID parameter) {
    // Resolving a name needs the stores, and at init there are none.
    //
    // load_targets used to run from init, where it asked eleven store addresses
    // -- six of them derived and never once confirmed in the game -- for a hash,
    // before any of them were initialised. That crashed the loading screen, and
    // even without the crash it could not have worked: an uninitialised store
    // has nothing to find.
    //
    // Every other probe here waits for assetstore::populated. This one does now
    // too, which is both the fix and what should have been written the first
    // time.
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);
    while (!assetstore::populated(module_base)) {
        Sleep(2000);
    }
    load_targets(module_base);
    load_injections();

    unsigned long long reported = 0;
    unsigned ticks = 0;
    for (;;) {
        Sleep(2000);

        if (!g_pending.empty()) {
            resolve_pending(module_base);
        }

        // Every ten seconds, so a silent run still says how much went past.
        if (++ticks % 5 == 0) {
            const unsigned long long seen = g_seen.load(std::memory_order_relaxed);
            if (seen != reported) {
                reported = seen;
                logger::info("load: {} load(s) seen so far, {} of them watched", seen,
                             g_calls.load(std::memory_order_relaxed));
                const std::size_t stores = g_store_count.load(std::memory_order_acquire);
                for (std::size_t i = 0; i < stores; ++i) {
                    logger::info("load:   store 0x{:016X} (module +0x{:X}?) base {}  {} load(s)",
                                 g_stores[i].store,
                                 g_stores[i].store > module_base ? g_stores[i].store - module_base
                                                                 : 0,
                                 g_stores[i].base,
                                 g_stores[i].count.load(std::memory_order_relaxed));
                }
            }
        }
        for (Harvest& h : g_harvest) {
            if (h.ready.exchange(false, std::memory_order_acquire)) {
                save(h);
            }
        }
        const unsigned long long written = g_written.load(std::memory_order_relaxed);
        while (g_read.load(std::memory_order_relaxed) < written) {
            const unsigned long long at = g_read.fetch_add(1, std::memory_order_relaxed);
            if (at >= kRing) {
                return 0;
            }
            const Captured& c = g_ring[at % kRing];

            logger::info("");
            logger::info("load: store 0x{:016X}  slot {}  base {}  -> streaming index {}", c.store,
                         c.slot, c.base_read ? static_cast<int>(c.base_index) : -1,
                         c.base_read ? static_cast<int>(c.base_index + c.slot) : -1);
            logger::info("load:   {} + {} = {} page(s)", c.counters[0], c.counters[1],
                         static_cast<unsigned>(c.counters[0]) + c.counters[1]);
            for (std::uint32_t i = 0; i < c.records; ++i) {
                const Record& r = c.record[i];
                logger::info("load:   [{}] flags 0x{:016X}  buffer 0x{:016X}  size 0x{:X}", i,
                             r.first, r.second, r.packed);
                const auto row = [](const std::uint8_t* bytes) {
                    std::string hex;
                    for (std::size_t b = 0; b < 16; ++b) {
                        char pair[4]{};
                        std::snprintf(pair, sizeof(pair), "%02X ", bytes[b]);
                        hex += pair;
                    }
                    return hex;
                };
                if (r.read) {
                    logger::info("load:     before {} {}", row(r.head),
                                 printable(r.head, kHeadBytes));
                }
                if (r.read_after) {
                    const bool same = std::memcmp(r.head, r.after, kHeadBytes) == 0;
                    logger::info("load:     after  {} {}{}", row(r.after),
                                 printable(r.after, kHeadBytes),
                                 same ? "   <- unchanged" : "   <- CHANGED");
                }
            }
        }
    }
}

}  // namespace

void init(std::uintptr_t module_base) {
#ifndef RDR2FF_PROBES
    (void)module_base;
#else
    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("load: RDR2.exe is {} and +0x{:X} is only known for {}",
                     version.empty() ? "<unknown>" : version, kSlots[0].function, kKnownVersion);
        return;
    }

    g_module_base = module_base;

    // Swap each pointer, keeping whatever was there to call on.
    std::size_t taken = 0;
    for (std::size_t i = 0; i < kSlotCount; ++i) {
        const std::uintptr_t entry = module_base + kSlots[i].entry;
        std::uintptr_t was = 0;
        if (!peek(entry, &was, sizeof(was)) || was != module_base + kSlots[i].function) {
            logger::info("load: +0x{:X} does not hold +0x{:X} -- left alone", kSlots[i].entry,
                         kSlots[i].function);
            continue;
        }
        g_original[i] = reinterpret_cast<LoadFn>(was);

        DWORD previous = 0;
        const auto ours = reinterpret_cast<std::uintptr_t>(kDetours[i]);
        if (VirtualProtect(reinterpret_cast<LPVOID>(entry), sizeof(ours), PAGE_READWRITE,
                           &previous) == 0) {
            continue;
        }
        const bool wrote = poke(entry, &ours, sizeof(ours));
        DWORD restored = 0;
        VirtualProtect(reinterpret_cast<LPVOID>(entry), sizeof(ours), previous, &restored);
        if (!wrote) {
            logger::info("load: +0x{:X} could not be written", kSlots[i].entry);
            continue;
        }
        ++taken;
        logger::info("load: watching +0x{:X} through its vtable entry +0x{:X}", kSlots[i].function,
                     kSlots[i].entry);
    }
    if (taken == 0) {
        return;
    }

    logger::info("load:   {} request(s) will be printed", kRing);
    logger::info("load:   and the first {} single-page ones are harvested and written back", kHarvest);
    if (HANDLE handle = CreateThread(nullptr, 0, drain,
                                     reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
#endif
}

}  // namespace loadprobe
