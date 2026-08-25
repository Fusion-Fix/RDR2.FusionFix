#pragma once

#include <windows.h>

#include <cstdint>
#include <cstring>

// RAGE's asset stores, as far as they have been measured.
//
// One store per asset type. Each holds a pool of fixed-size slots and a chained
// hash map from a joaat of the asset's name to a slot index, and each slot's
// binding to an archive lives one layer down, in a global streaming table shared
// by every store. The full derivation is in docs/research/README.md; the short
// version is that a name resolves like this:
//
//     joaat(name) -> map -> slot -> stream[baseIndex + slot] -> archive:file
//
// Every read here is guarded. The store is being written by the game while this
// runs, and a torn pointer is a crash rather than a wrong answer. Guarded
// functions hold no C++ objects, because MSVC refuses __try in a function that
// also needs unwinding.
//
// Addresses are for RDR2.exe 1.0.1491.50 and callers are expected to have
// checked that.
namespace assetstore {

constexpr std::uintptr_t kClipStore = 0x5A9B830;    // the global ClipStore instance
constexpr std::uintptr_t kStreamTable = 0x5A85400;  // pointer to the global asset table

constexpr std::size_t kBaseIndex = 0x08;
constexpr std::size_t kSlotArray = 0x40;
constexpr std::size_t kSlotFlags = 0x48;
constexpr std::size_t kSlotStride = 0x54;
constexpr std::size_t kMapEntries = 0x78;
constexpr std::size_t kMapBuckets = 0x80;
constexpr std::size_t kMapModulus = 0x88;

constexpr std::uint32_t kNoEntry = 0xFFFFFFFF;

// A slot is free when this bit is set in its byte of the parallel flag array.
constexpr std::uint8_t kSlotFree = 0x80;

// stream[i] is two words: the binding, and a state word whose low two bits say
// whether the asset is resident.
constexpr std::uint32_t kFileIndexMask = 0x7FF;
constexpr std::uint32_t kStateMask = 3;
constexpr std::uint32_t kResident = 1;

struct Entry {
    std::uint32_t hash;
    std::int32_t slot;
    std::uint32_t next;
};

struct Store {
    std::uint32_t base_index;
    const std::uint8_t* slots;
    const std::uint8_t* flags;
    std::uint32_t stride;
    const Entry* entries;
    const std::uint32_t* buckets;
    std::uint32_t modulus;
};

// A binding, unpacked. Packed it is (image << 16) | index, and bits 11..15 are
// never set in any of the 27,499 entries measured.
struct Binding {
    std::uint32_t image;
    std::uint32_t index;

    [[nodiscard]] std::uint32_t packed() const { return (image << 16) | (index & kFileIndexMask); }
    [[nodiscard]] bool follows(const Binding& previous) const {
        return image == previous.image && index == previous.index + 1;
    }
};

inline Binding unpack(std::uint32_t stream0) {
    return Binding{stream0 >> 16, stream0 & kFileIndexMask};
}

// RAGE's joaat: lowercased, no length prefix.
inline std::uint32_t joaat(const char* text) {
    std::uint32_t hash = 0;
    for (; *text != 0; ++text) {
        unsigned char c = static_cast<unsigned char>(*text);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c + 32);
        }
        hash += c;
        hash += hash << 10;
        hash ^= hash >> 6;
    }
    hash += hash << 3;
    hash ^= hash >> 11;
    hash += hash << 15;
    return hash;
}

inline bool read_store(std::uintptr_t address, Store* out) {
    __try {
        const auto* store = reinterpret_cast<const std::uint8_t*>(address);
        out->base_index = *reinterpret_cast<const std::uint32_t*>(store + kBaseIndex);
        out->slots = *reinterpret_cast<const std::uint8_t* const*>(store + kSlotArray);
        out->flags = *reinterpret_cast<const std::uint8_t* const*>(store + kSlotFlags);
        out->stride = *reinterpret_cast<const std::uint32_t*>(store + kSlotStride);
        out->entries = *reinterpret_cast<const Entry* const*>(store + kMapEntries);
        out->buckets = *reinterpret_cast<const std::uint32_t* const*>(store + kMapBuckets);
        out->modulus = *reinterpret_cast<const std::uint32_t*>(store + kMapModulus);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool read_bucket(const Store& store, std::uint32_t index, std::uint32_t* out) {
    __try {
        *out = store.buckets[index];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool read_entry(const Store& store, std::uint32_t index, Entry* out) {
    __try {
        *out = store.entries[index];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool read_slot(const Store& store, std::int32_t index, std::uint8_t* out, std::uint8_t* flag) {
    __try {
        *flag = store.flags[index];
        std::memcpy(out, store.slots + static_cast<std::size_t>(store.stride) * index, 32);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool read_stream_entry(std::uintptr_t table, std::uint32_t index, std::uint32_t* out) {
    __try {
        const auto* base = reinterpret_cast<const std::uint32_t*>(table);
        out[0] = base[index * 2];
        out[1] = base[index * 2 + 1];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool write_stream_binding(std::uintptr_t table, std::uint32_t index, std::uint32_t value) {
    __try {
        auto* base = reinterpret_cast<std::uint32_t*>(table);
        base[index * 2] = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool read_pointer(std::uintptr_t address, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uintptr_t*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The store's own lookup, walked rather than called.
//
// Calling the game's `GetSlotIndexByHash` through vtable slot 5 would work and
// would be shorter, but it re-enters the engine from a thread the engine does
// not know about. Four pointer reads cannot.
inline std::int32_t find_slot(const Store& store, std::uint32_t hash) {
    if (store.entries == nullptr || store.buckets == nullptr || store.modulus == 0) {
        return -1;
    }
    std::uint32_t index = 0;
    if (!read_bucket(store, hash % store.modulus, &index)) {
        return -1;
    }
    for (int guard = 0; index != kNoEntry && guard < 64; ++guard) {
        Entry entry{};
        if (!read_entry(store, index, &entry)) {
            return -1;
        }
        if (entry.hash == hash) {
            return entry.slot;
        }
        index = entry.next;
    }
    return -1;
}

// Has anything been registered yet? ClipStore is empty in the main menu and
// fills when a save loads, so this is the signal to wait on.
inline bool populated(std::uintptr_t module_base) {
    Store store{};
    if (!read_store(module_base + kClipStore, &store)) {
        return false;
    }
    if (store.entries == nullptr || store.buckets == nullptr || store.modulus == 0) {
        return false;
    }
    for (std::uint32_t bucket = 0; bucket < store.modulus; ++bucket) {
        std::uint32_t index = 0;
        if (!read_bucket(store, bucket, &index)) {
            return false;
        }
        if (index != kNoEntry) {
            return true;
        }
    }
    return false;
}

}  // namespace assetstore
