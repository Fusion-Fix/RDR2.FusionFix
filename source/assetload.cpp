#include "assetload.h"

#include <windows.h>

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
    std::uintptr_t resource;
};

Slot g_ring[kRing]{};
std::atomic<unsigned long long> g_written{0};
std::atomic<unsigned long long> g_read{0};
std::atomic<bool> g_draining{false};

// The first few of everything, then only the one that matters.
constexpr unsigned long long kFreeLines = 60;

void place_detour(std::uintptr_t store, std::uintptr_t index, std::uintptr_t resource) {
    const unsigned long long call = g_calls.fetch_add(1, std::memory_order_relaxed);
    const std::int32_t watched = g_watched_slot.load(std::memory_order_relaxed);
    if (call < kFreeLines ||
        (watched >= 0 && static_cast<std::int32_t>(index) == watched)) {
        const unsigned long long at = g_written.fetch_add(1, std::memory_order_relaxed) % kRing;
        g_ring[at].store = store;
        g_ring[at].index = index;
        g_ring[at].resource = resource;
    }
    g_original(store, index, resource);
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
            logger::info("assetload: {} store 0x{:012X}  slot {:5}  resource 0x{:012X}  from {}",
                         watched ? "<-- THE SACK CLIP" : "                 ", entry.store,
                         entry.index, entry.resource, binding_of(entry.store, entry.index));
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
#endif
}

}  // namespace assetload
