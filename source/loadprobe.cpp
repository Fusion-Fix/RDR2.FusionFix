#include "loadprobe.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "log.h"
#include "mem.h"

namespace loadprobe {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// The store load method LML hooks. One class's virtual: it has exactly two
// references in the image, one in .pdata and one inside .rdata, which is a vtable
// slot.
constexpr std::uintptr_t kLoad = 0x2BAB690;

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
LoadFn g_original = nullptr;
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
std::uintptr_t detour(std::uintptr_t store, std::uintptr_t slot, std::uintptr_t request) {
    const unsigned long long call = g_calls.fetch_add(1, std::memory_order_relaxed);
    if (call < kRing) {
        Captured& out = g_ring[call % kRing];
        std::memset(&out, 0, sizeof(out));
        out.store = store;
        out.slot = static_cast<std::uint32_t>(slot);
        out.base_read = peek(store + 8, &out.base_index, sizeof(out.base_index));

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
                    h.index = c.base_read ? c.base_index + c.slot : 0;
                    h.written_back = poke(c.record[0].second, h.bytes, size);
                    h.ready.store(true, std::memory_order_release);
                }
            }
        }
    }

    const std::uintptr_t result = g_original(store, slot, request);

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

DWORD WINAPI drain(LPVOID) {
    for (;;) {
        Sleep(2000);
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
                     version.empty() ? "<unknown>" : version, kLoad, kKnownVersion);
        return;
    }

    g_module_base = module_base;
    auto* target = reinterpret_cast<void*>(module_base + kLoad);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("load: hooking +0x{:X} failed", kLoad);
        return;
    }
    for (Harvest& h : g_harvest) {
        h.bytes = static_cast<std::uint8_t*>(
            VirtualAlloc(nullptr, kHarvestMax, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    }

    logger::info("load: watching the store load at +0x{:X} -- {} request(s) will be printed", kLoad,
                 kRing);
    logger::info("load:   and the first {} single-page ones are harvested and written back", kHarvest);

    if (HANDLE handle = CreateThread(nullptr, 0, drain, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
#endif
}

}  // namespace loadprobe
