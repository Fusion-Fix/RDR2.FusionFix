#include "widgetprobe.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "assetstore.h"
#include "log.h"
#include "mem.h"

namespace widgetprobe {
namespace {

constexpr const char* kKnownVersion = "1.0.1491.50";

// MetaDataStore, and the slot storeprobe found `core/countdown_timer` in.
constexpr std::uintptr_t kMetaStore = 0x59B3E00;
constexpr std::int32_t kSlot = 423;

// The asset pointer is the first field of a slot; storeprobe reads it the same
// way and the run of 2026-08-30 showed it as zero with nothing on screen.
constexpr std::size_t kAssetPointerOffset = 0;

// Follow, do not search.
//
// The first version scanned 256 KB around the asset and found nothing -- not
// even `TXT_Message`, which was the control. The dump said why: the asset is a
// page table, sizes and pointers, with `Asset` inline. The data is behind those
// pointers and can be anywhere.
//
// That is the same lesson the file-provider line kept learning: the descriptor
// leads there, the window guesses. Reading in chunks so that one unreadable page
// costs the tail of a block rather than the whole probe.
constexpr std::size_t kChunk = 0x1000;

constexpr std::size_t kDumpBytes = 256;

bool peek(std::uintptr_t from, void* to, std::size_t count) {
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string printable(const std::uint8_t* bytes, std::size_t count) {
    std::string out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t b = bytes[i];
        out += (b >= 0x20 && b < 0x7F) ? static_cast<char>(b) : '.';
    }
    return out;
}

void dump(std::uintptr_t at) {
    std::uint8_t bytes[kDumpBytes]{};
    if (!peek(at, bytes, sizeof(bytes))) {
        logger::info("widget:   the asset could not be read");
        return;
    }
    for (std::size_t row = 0; row < kDumpBytes; row += 32) {
        std::string hex;
        for (std::size_t i = row; i < row + 32; ++i) {
            char pair[4]{};
            std::snprintf(pair, sizeof(pair), "%02X", bytes[i]);
            hex += pair;
            if ((i % 8) == 7) {
                hex += ' ';
            }
        }
        logger::info("widget:   +0x{:03X}  {} {}", row, hex, printable(bytes + row, 32));
    }
}

// What to look for, as raw bytes rather than as a shape.
//
// The first version required a 32-byte string record with the length at +16 and
// the capacity at +24, which is what August established for this engine. That
// requirement is itself a way to produce a false negative: if the placeholder is
// held any other way -- inside a larger structure, as a plain char array, behind
// a pointer -- a record-shaped search walks straight past it. So this searches
// for the bytes and reports what it finds around them.
struct Wanted {
    const char* text;
    std::size_t length;
    const char* why;
};

constexpr Wanted kWanted[] = {
    {"TXT_Message", 11, "the element -- its presence says the block is the right one"},
    {"timerMessageString", 18, "the binding the placeholder is supposed to be replaced from"},
    {"Message", 7, "the placeholder itself, which is the question"},
};

// A candidate block: somewhere the asset points at.
struct Block {
    std::uintptr_t at;
    std::size_t size;
    const char* how;
};

constexpr std::size_t kMaxBlocks = 64;
constexpr std::size_t kMaxBlockBytes = 0x20000;
constexpr std::size_t kDefaultBlockBytes = 0x4000;

// Does this look like a heap pointer rather than a size, a flag or a hash?
bool plausible_pointer(std::uintptr_t value) {
    return value >= 0x10000 && value < 0x00007FFF00000000ull && (value & 7) == 0;
}

// The page table the first dump showed, read as it appeared:
//
//     +0x00  size (u32)   0x336 (u32)
//     +0x08  flags
//     +0x10  zero
//     +0x18  pointer
//
// Used as a hint and not as a requirement. Every plausible qword in the first
// kilobyte is taken as a candidate too, because this layout has been read off a
// single dump and the last two times I read a structure off one dump I was
// wrong.
void collect(std::uintptr_t asset, Block* blocks, std::size_t* count) {
    std::uint8_t head[0x400]{};
    if (!peek(asset, head, sizeof(head))) {
        return;
    }

    for (std::size_t at = 0x40; at + 32 <= sizeof(head) && *count < kMaxBlocks; at += 32) {
        std::uint32_t size = 0;
        std::uintptr_t pointer = 0;
        std::memcpy(&size, head + at, sizeof(size));
        std::memcpy(&pointer, head + at + 24, sizeof(pointer));
        if (size < 16 || size > kMaxBlockBytes || !plausible_pointer(pointer)) {
            continue;
        }
        blocks[(*count)++] = {pointer, size, "page table"};
    }

    for (std::size_t at = 0; at + 8 <= sizeof(head) && *count < kMaxBlocks; at += 8) {
        std::uintptr_t pointer = 0;
        std::memcpy(&pointer, head + at, sizeof(pointer));
        if (!plausible_pointer(pointer)) {
            continue;
        }
        bool already = false;
        for (std::size_t i = 0; i < *count; ++i) {
            if (blocks[i].at == pointer) {
                already = true;
                break;
            }
        }
        if (!already) {
            blocks[(*count)++] = {pointer, kDefaultBlockBytes, "loose pointer"};
        }
    }
}

void scan_block(const Block& block, std::uintptr_t asset, unsigned* hits) {
    std::vector<std::uint8_t> bytes(block.size);
    std::size_t got = 0;
    for (; got + kChunk <= block.size; got += kChunk) {
        if (!peek(block.at + got, bytes.data() + got, kChunk)) {
            break;
        }
    }
    if (got == 0) {
        return;
    }

    for (const Wanted& want : kWanted) {
        for (std::size_t i = 0; i + want.length + 1 <= got; ++i) {
            if (std::memcmp(bytes.data() + i, want.text, want.length) != 0) {
                continue;
            }
            // A whole token, not the tail of a longer identifier. "Message"
            // inside "TXT_Message" is what every search in August came back
            // with, and reporting it again would be reporting nothing.
            const std::uint8_t before = i == 0 ? 0 : bytes[i - 1];
            const std::uint8_t after = bytes[i + want.length];
            const bool word_before = (before >= 'A' && before <= 'z') || before == '_';
            const bool word_after = (after >= 'A' && after <= 'z') || after == '_';
            if (word_before || word_after) {
                continue;
            }
            ++hits[0];
            logger::info("widget:   \"{}\" at 0x{:016X}  (block 0x{:016X} +0x{:X}, {}, asset {:+})",
                         want.text, block.at + i, block.at, i, block.how,
                         static_cast<std::intptr_t>(block.at + i - asset));
            logger::info("widget:     around it: {}",
                         printable(bytes.data() + (i > 24 ? i - 24 : 0), 72));
            break;  // one report per string per block is enough to find it
        }
    }
}

void look_around(std::uintptr_t asset) {
    Block blocks[kMaxBlocks]{};
    std::size_t count = 0;
    collect(asset, blocks, &count);

    if (count == 0) {
        logger::info("widget:   nothing in the first kilobyte looks like a pointer");
        return;
    }

    unsigned hits = 0;
    std::size_t bytes = 0;
    for (std::size_t i = 0; i < count; ++i) {
        bytes += blocks[i].size;
        scan_block(blocks[i], asset, &hits);
    }
    logger::info("widget:   followed {} block(s), {} KB, {} hit(s)", count, bytes / 1024, hits);
    if (hits == 0) {
        logger::info("widget:   so the strings are not behind the asset's own pointers either --");
        logger::info("widget:   the text is not held as text anywhere this can reach");
    }
}

DWORD WINAPI run(LPVOID parameter) {
    const auto module_base = reinterpret_cast<std::uintptr_t>(parameter);

    while (!assetstore::populated(module_base)) {
        Sleep(5000);
    }

    logger::info("widget: watching MetaDataStore slot {} -- run a countdown", kSlot);

    std::uintptr_t previous = 0;
    unsigned looks = 0;
    for (;;) {
        Sleep(2000);

        assetstore::Store store{};
        if (!assetstore::read_store(module_base + kMetaStore, &store)) {
            continue;
        }
        std::uint8_t bytes[32]{};
        std::uint8_t flag = 0;
        if (!assetstore::read_slot(store, kSlot, bytes, &flag)) {
            continue;
        }
        std::uintptr_t asset = 0;
        std::memcpy(&asset, bytes + kAssetPointerOffset, sizeof(asset));

        if (asset == previous) {
            continue;
        }
        previous = asset;

        if (asset == 0) {
            logger::info("widget: slot {} unloaded", kSlot);
            continue;
        }

        logger::info("");
        logger::info("widget: slot {} loaded -- asset at 0x{:016X}, flag 0x{:02X}", kSlot, asset,
                     flag);
        dump(asset);

        // Once is the finding; a second time would only repeat it, and this runs
        // on the game's clock rather than ours.
        if (looks < 2) {
            ++looks;
            look_around(asset);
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
        logger::info("widget: RDR2.exe is {} and slot {} is only known for {}",
                     version.empty() ? "<unknown>" : version, kSlot, kKnownVersion);
        return;
    }
    if (HANDLE handle =
            CreateThread(nullptr, 0, run, reinterpret_cast<LPVOID>(module_base), 0, nullptr)) {
        CloseHandle(handle);
    }
#endif
}

}  // namespace widgetprobe
