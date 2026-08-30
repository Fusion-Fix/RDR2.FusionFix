#include "widgetprobe.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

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

// How far around the asset to look.
//
// Bounded on purpose. The memory probe this replaces started by scanning every
// committed region for four long strings and never finished a round; the lesson
// written down at the time was that a search needs a budget. A parsed widget and
// its strings are neighbours in one allocation, so a window this size either
// contains them or the assumption is wrong.
constexpr std::size_t kWindow = 0x20000;  // 128 KB either side
constexpr std::size_t kChunk = 0x1000;

constexpr std::size_t kDumpBytes = 256;

// A RAGE string record, from what August established: 32 bytes, text inline when
// it fits, a pointer when it does not, length at +16 and capacity at +24.
constexpr std::size_t kStringRecord = 32;
constexpr std::size_t kStringLength = 16;
constexpr std::size_t kStringCapacity = 24;
constexpr std::size_t kInlineCapacity = 15;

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

// Is there a 32-byte string record here whose inline text is exactly `text`?
//
// Inline only. A record whose text lives behind a pointer is a different shape,
// and the two words this is looking for are short enough to be inline: "Message"
// is seven characters against a capacity of fifteen.
bool inline_string_here(const std::uint8_t* window, std::size_t at, std::size_t size,
                        const char* text, std::size_t length) {
    if (at + kStringRecord > size) {
        return false;
    }
    const std::uint8_t* record = window + at;
    if (std::memcmp(record, text, length) != 0 || record[length] != 0) {
        return false;
    }
    std::uint64_t stored_length = 0;
    std::uint64_t capacity = 0;
    std::memcpy(&stored_length, record + kStringLength, sizeof(stored_length));
    std::memcpy(&capacity, record + kStringCapacity, sizeof(capacity));
    return stored_length == length && capacity == kInlineCapacity;
}

void look_around(std::uintptr_t asset) {
    const std::uintptr_t begin = asset > kWindow ? asset - kWindow : 0;
    const std::uintptr_t end = asset + kWindow;

    std::uint8_t chunk[kChunk]{};
    unsigned found_name = 0;
    unsigned found_placeholder = 0;
    unsigned readable = 0;

    for (std::uintptr_t at = begin; at + kChunk <= end; at += kChunk) {
        if (!peek(at, chunk, sizeof(chunk))) {
            continue;
        }
        ++readable;
        for (std::size_t i = 0; i + kStringRecord <= sizeof(chunk); ++i) {
            // The element's name, which August found in memory verbatim. Its
            // presence is the check that this window is the right one.
            if (found_name < 4 && inline_string_here(chunk, i, sizeof(chunk), "TXT_Message", 11)) {
                ++found_name;
                logger::info("widget:   \"TXT_Message\" as a string record at 0x{:016X} ({:+})",
                             at + i, static_cast<std::intptr_t>(at + i - asset));
            }
            // The placeholder itself, which is the whole question.
            if (found_placeholder < 8 &&
                inline_string_here(chunk, i, sizeof(chunk), "Message", 7)) {
                ++found_placeholder;
                logger::info("widget:   \"Message\" ALONE as a string record at 0x{:016X} ({:+})",
                             at + i, static_cast<std::intptr_t>(at + i - asset));
            }
        }
    }

    logger::info("widget:   {} KB readable around the asset, {} name record(s), {} placeholder(s)",
                 readable * kChunk / 1024, found_name, found_placeholder);
    if (found_name == 0) {
        logger::info("widget:   no TXT_Message nearby, so the strings are not neighbours of the");
        logger::info("widget:   asset and this window is the wrong shape of guess");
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
