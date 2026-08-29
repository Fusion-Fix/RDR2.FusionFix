#include "assetload.h"

#include <windows.h>

#include <intrin.h>

#include <MinHook.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

#include "assetstore.h"
#include "log.h"
#include "mem.h"

namespace assetload {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// ClipStore's vtable slot 10 -- "place this resource in this slot".
constexpr std::uintptr_t kPlaceResource = 0x2BAB380;

// The streaming loop's queue pop, one hop further upstream.
//
// `+0x2B48430` -- the only caller of slot 10, seen 61 times out of 61 -- sits in
// a loop that reads:
//
//     request    = queue_pop(this + 0x3650);       a ~0x90 byte work item
//     index      = *(int *)(request + 0xC);        the global streaming index
//     module     = module_for(index);              the store
//     descriptor = build(request fields, ...);     our container
//     module->vtable[0x50](module, index - module[1], descriptor);
//
// So the container is only *built* there, out of fields the request already
// carries, and the reading happened before the item reached the queue. Whether
// the data pointer is already set when an item is dequeued is the next thing
// worth knowing, and it decides whether the read is one hop away or several.
constexpr std::uintptr_t kQueuePop = 0x2B40ADC;

// The one asset whose correct and incorrect states are both already known, which
// is what makes it the right thing to watch first: if this is not seen arriving,
// the whole approach is wrong and nothing further is worth building.
constexpr const char* kWatched = "amb_wander@code_human_sack_wander@male_a@walk";

// Every argument full width.
//
// The parser detour crashed the game because a byte-sized argument was declared
// as `int` and truncated a register. Nothing here is narrower than a machine
// word, whatever the real signature turns out to be.
using PlaceFn = void (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t);
PlaceFn g_original = nullptr;

using PopFn = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t);
PopFn g_pop_original = nullptr;

// A handful of requests, in full. One is enough to read the layout and a few
// guard against reading a single odd one as the rule.
constexpr unsigned long long kRequestsLogged = 6;
std::atomic<unsigned long long> g_pops{0};

struct Request {
    bool read;
    std::uint8_t bytes[0x90];

    // The first bytes behind each of the work item's heap pointers, taken at the
    // moment it leaves the queue.
    //
    // This is the measurement the whole line turns on. The same bytes are
    // already logged at placement time, so empty here and full there means the
    // reading happens between the two -- and a window exists that a substitution
    // could fit into. Identical means the read happened before the item was
    // queued, and the hunt moves upstream again.
    static constexpr std::size_t kPointers = 4;
    static constexpr std::size_t kOffsets[kPointers] = {0x10, 0x38, 0x50, 0x68};
    std::uintptr_t pointer[kPointers];
    bool followed[kPointers];
    std::uint8_t head[kPointers][16];
};

Request g_requests[kRequestsLogged]{};
std::atomic<unsigned long long> g_requests_written{0};
std::atomic<unsigned long long> g_requests_read{0};

std::uintptr_t g_module = 0;
std::atomic<std::int32_t> g_watched_slot{-1};
std::atomic<unsigned long long> g_calls{0};

// Nothing touches the log from inside the detour.
//
// deviceprobe learned this the hard way: file I/O on the game's own thread,
// inside a function it calls thousands of times, is not a diagnostic but a
// crash. The detour copies three words and returns.
constexpr std::size_t kRing = 256;

struct Slot {
    std::uintptr_t store;
    std::uintptr_t index;
    std::uintptr_t descriptor;

    // What the descriptor points at, copied while the call is still on the
    // stack. The third argument is the same address on every call -- a slot in
    // the caller's frame -- so it is only meaningful during the call, and
    // reading it from the drain thread would read whatever happened to be there
    // later.
    bool read;
    std::uintptr_t container;
    std::uintptr_t asset;
    std::uint64_t size;
    std::uint8_t head[48];

    // The first bytes of the loaded data itself.
    //
    // This is the question milestone two turns on. A RAGE resource file begins
    // with a recognisable magic; if that magic is here, the block still holds
    // raw file bytes and a substitution belongs exactly at this call. If it is
    // absent, the pages have already been fixed up and the substitution has to
    // happen further upstream, before whoever did that got to them.
    bool data_read;
    std::uint8_t data[32];

    // Who called us.
    //
    // The container is a local in the caller's frame, so the caller is the
    // function that filled it -- and the return address is already sitting on
    // the stack when the detour runs. That is the whole of milestone three: no
    // debugger, no hardware breakpoint, one intrinsic. It was worth stopping to
    // notice before reaching for x32dbg.
    std::uintptr_t caller;
};

Slot g_ring[kRing]{};
std::atomic<unsigned long long> g_written{0};
std::atomic<unsigned long long> g_read{0};
std::atomic<bool> g_draining{false};

// The first few of everything, then only the one that matters.
constexpr unsigned long long kFreeLines = 60;

// Guarded, and inside the detour on purpose.
//
// FUN_7ff76c593C28 reads the descriptor as `*(void **)(*d + 8)`, so the asset
// that ends up in the slot is one dereference plus eight bytes away. Following
// that here is what turns "slot 10 is too late to supply data" from an inference
// off a decompilation into something the log states.
bool peek(std::uintptr_t from, void* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void place_detour(std::uintptr_t store, std::uintptr_t index, std::uintptr_t resource) {
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const unsigned long long call = g_calls.fetch_add(1, std::memory_order_relaxed);
    const std::int32_t watched = g_watched_slot.load(std::memory_order_relaxed);
    if (call < kFreeLines ||
        (watched >= 0 && static_cast<std::int32_t>(index) == watched)) {
        const unsigned long long at = g_written.fetch_add(1, std::memory_order_relaxed) % kRing;
        Slot& out = g_ring[at];
        out.store = store;
        out.index = index;
        out.descriptor = resource;
        out.caller = caller;
        out.read = false;
        out.data_read = false;
        out.container = 0;
        out.asset = 0;
        out.size = 0;
        std::memset(out.head, 0, sizeof(out.head));

        std::uintptr_t container = 0;
        if (peek(resource, &container, sizeof(container)) && container != 0) {
            out.container = container;
            std::uintptr_t asset = 0;
            if (peek(container + 8, &asset, sizeof(asset))) {
                out.asset = asset;
            }
            const std::uintptr_t data_at = out.asset;
            out.read = peek(container, out.head, sizeof(out.head));
            std::uint64_t size = 0;
            if (peek(container + 0x20, &size, sizeof(size))) {
                out.size = size;
            }
            if (data_at != 0) {
                out.data_read = peek(data_at, out.data, sizeof(out.data));
            }
        }
    }
    g_original(store, index, resource);
}

std::uintptr_t pop_detour(std::uintptr_t queue, std::uintptr_t out) {
    const std::uintptr_t item = g_pop_original(queue, out);
    const unsigned long long n = g_pops.fetch_add(1, std::memory_order_relaxed);
    if (n < kRequestsLogged && item != 0) {
        Request& into = g_requests[n];
        into.read = peek(item, into.bytes, sizeof(into.bytes));
        for (std::size_t i = 0; i < Request::kPointers; ++i) {
            into.followed[i] = false;
            into.pointer[i] = 0;
            std::uintptr_t at = 0;
            if (!into.read) {
                continue;
            }
            std::memcpy(&at, into.bytes + Request::kOffsets[i], sizeof(at));
            if (at < 0x10000 || at > 0x7FFFFFFFFFFF) {
                continue;
            }
            into.pointer[i] = at;
            into.followed[i] = peek(at, into.head[i], sizeof(into.head[i]));
        }
        g_requests_written.fetch_add(1, std::memory_order_relaxed);
    }
    return item;
}

// Which archive did this slot's data come from? Read outside the detour.
std::string binding_of(std::uintptr_t store_address, std::uintptr_t index) {
    assetstore::Store store{};
    if (!assetstore::read_store(store_address, &store)) {
        return "<store unreadable>";
    }
    std::uintptr_t table = 0;
    if (!assetstore::read_pointer(g_module + assetstore::kStreamTable, &table) || table == 0) {
        return "<no streaming table>";
    }
    std::uint32_t stream[2]{};
    if (!assetstore::read_stream_entry(table, store.base_index + static_cast<std::uint32_t>(index),
                                       stream)) {
        return "<entry unreadable>";
    }
    const assetstore::Binding binding = assetstore::unpack(stream[0]);
    char text[64]{};
    std::snprintf(text, sizeof(text), "%04X:%03X", binding.image, binding.index);
    return text;
}

DWORD WINAPI drain(LPVOID) {
    // The watched slot is only knowable once the store has filled.
    while (g_draining.load(std::memory_order_relaxed) &&
           g_watched_slot.load(std::memory_order_relaxed) < 0) {
        assetstore::Store store{};
        if (assetstore::read_store(g_module + assetstore::kClipStore, &store)) {
            const std::int32_t slot = assetstore::find_slot(store, assetstore::joaat(kWatched));
            if (slot >= 0) {
                g_watched_slot.store(slot, std::memory_order_relaxed);
                logger::info("assetload: watching ClipStore slot {} for \"{}\"", slot, kWatched);
            }
        }
        Sleep(2000);
    }

    while (g_draining.load(std::memory_order_relaxed)) {
        unsigned long long done = g_requests_read.load(std::memory_order_relaxed);
        const unsigned long long have = g_requests_written.load(std::memory_order_relaxed);
        for (; done < have && done < kRequestsLogged; ++done) {
            const Request& request = g_requests[done];
            if (!request.read) {
                continue;
            }
            std::uint32_t index = 0;
            std::memcpy(&index, request.bytes + 0xC, sizeof(index));
            logger::info("assetload: request {} -- streaming index {}", done, index);
            for (std::size_t i = 0; i < Request::kPointers; ++i) {
                if (!request.followed[i]) {
                    continue;
                }
                std::string hex;
                bool all_zero = true;
                for (std::uint8_t b : request.head[i]) {
                    char pair[4]{};
                    std::snprintf(pair, sizeof(pair), "%02X", b);
                    hex += pair;
                    all_zero = all_zero && b == 0;
                }
                logger::info("assetload:   +0x{:02X} -> 0x{:012X}  {}  {}",
                             Request::kOffsets[i], request.pointer[i], hex,
                             all_zero ? "<-- still empty at pop" : "already holds data at pop");
            }
            for (std::size_t row = 0; row < sizeof(request.bytes); row += 32) {
                std::string hex;
                for (std::size_t i = row; i < row + 32; ++i) {
                    char pair[4]{};
                    std::snprintf(pair, sizeof(pair), "%02X", request.bytes[i]);
                    hex += pair;
                }
                logger::info("assetload:   +0x{:02X}  {}", row, hex);
            }
        }
        g_requests_read.store(done, std::memory_order_relaxed);

        unsigned long long read = g_read.load(std::memory_order_relaxed);
        const unsigned long long written = g_written.load(std::memory_order_relaxed);
        if (written > read + kRing) {
            logger::info("assetload: {} line(s) lost -- the ring drained too slowly",
                         written - read - kRing);
            read = written - kRing;
        }
        for (; read < written; ++read) {
            const Slot& entry = g_ring[read % kRing];
            const bool watched =
                static_cast<std::int32_t>(entry.index) == g_watched_slot.load(std::memory_order_relaxed);
            const std::uintptr_t caller_rva =
                entry.caller > g_module ? entry.caller - g_module : 0;
            logger::info("assetload: {} slot {:5}  from {}  called from RDR2.exe +0x{:X}"
                         "  container 0x{:012X}  asset 0x{:012X}",
                         watched ? "<-- THE SACK CLIP" : "                 ", entry.index,
                         binding_of(entry.store, entry.index), caller_rva, entry.container,
                         entry.asset);
            if (entry.data_read) {
                std::string hex;
                std::string text;
                for (std::uint8_t b : entry.data) {
                    char pair[4]{};
                    std::snprintf(pair, sizeof(pair), "%02X", b);
                    hex += pair;
                    text.push_back(b >= 0x20 && b < 0x7F ? static_cast<char>(b) : '.');
                }
                logger::info("assetload:     {} bytes at 0x{:012X}: {}  |{}|", entry.size,
                             entry.asset, hex, text);
            }
            if (watched && entry.read) {
                std::string hex;
                for (std::uint8_t b : entry.head) {
                    char pair[4]{};
                    std::snprintf(pair, sizeof(pair), "%02X", b);
                    hex += pair;
                }
                logger::info("assetload:     container head  {}", hex);
            }
        }
        g_read.store(read, std::memory_order_relaxed);
        Sleep(500);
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
        logger::info("assetload: RDR2.exe is {} and this address is only known for {}"
                     " -- not hooking",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }
    g_module = module_base;

    auto* target = reinterpret_cast<void*>(module_base + kPlaceResource);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&place_detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("assetload: hooking ClipStore's place-resource at +0x{:X} failed",
                     kPlaceResource);
        return;
    }
    g_draining.store(true, std::memory_order_relaxed);
    if (HANDLE handle = CreateThread(nullptr, 0, drain, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
    logger::info("assetload: ClipStore's place-resource hooked at +0x{:X}", kPlaceResource);

    auto* pop = reinterpret_cast<void*>(module_base + kQueuePop);
    if (MH_CreateHook(pop, reinterpret_cast<void*>(&pop_detour),
                      reinterpret_cast<void**>(&g_pop_original)) == MH_OK &&
        MH_EnableHook(pop) == MH_OK) {
        logger::info("assetload: the streaming queue pop hooked at +0x{:X}", kQueuePop);
    } else {
        logger::info("assetload: hooking the streaming queue pop at +0x{:X} failed", kQueuePop);
    }
#endif
}

}  // namespace assetload
