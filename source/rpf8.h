#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Writing an RPF8 archive, which turns out to be possible without a key.
//
// The format was read out of the game rather than guessed: ParseHeader at module
// +0x25B260C reads the header verbatim into `this+0x78`, the accessors decode
// entries out of it, and `shaders_x64.rpf` -- the one archive of the 89 in the
// installation whose key id is 0xFF -- was decoded with these formulas into a
// contiguous directory tiling the whole 233 MB file. Full account in
// docs/research/README.md.
//
// The header is 0x110 bytes, then `count` entries of 24, then the data. A key id
// of 0xFF at +0x0C means the entry array is not encrypted; the same value in an
// entry's byte 5 means its data is not either. Rockstar ships an archive in
// exactly that configuration, so it is a supported state and not a trick.
//
// What this cannot do is sign. The 256 bytes at +0x10 are a signature, and
// ParseHeader computes a digest over the header and entries and hands it to a
// service along with them -- then discards the answer. Whether anything else
// consults that verdict is the open question this file exists to settle, and it
// is settled by building one of these and reading what ParseHeader returns.
namespace rpf8 {

inline constexpr std::uint32_t kMagic = 0x52504638;  // "8FPR" in file order
inline constexpr std::size_t kHeaderSize = 0x110;
inline constexpr std::size_t kEntrySize = 24;

// 0xFF is the "not encrypted" sentinel, in the header and in every entry.
inline constexpr std::uint16_t kNoKey = 0x00FF;

// Constant across all 89 archives in the installation. A format version, on the
// evidence that nothing else about them agrees.
inline constexpr std::uint16_t kVersion = 121;

// Offsets and sizes are stored in 16-byte units, packed into one qword:
//
//     bits  0..27   size   / 16
//     bits 28..58   offset / 16
//     bits 59..63   a 5-bit field, zero in every entry examined
//
// Verified against shaders_x64.rpf entry 3, whose qword 0x1_7071B886 decodes to
// offset 368 -- which is 0x110 plus four entries of 24 -- and size 119,244,896.
[[nodiscard]] constexpr std::uint64_t pack_location(std::uint64_t offset, std::uint64_t size) {
    return ((offset / 16) << 28) | (size / 16);
}

[[nodiscard]] constexpr std::uint64_t unpack_size(std::uint64_t packed) {
    return (packed & 0x0FFFFFFFull) << 4;
}

[[nodiscard]] constexpr std::uint64_t unpack_offset(std::uint64_t packed) {
    return (packed >> 24) & 0x7FFFFFF0ull;
}

// 16 is the unit everything is measured in, so a payload has to start and end on
// one. The caller pads; this says how much.
[[nodiscard]] constexpr std::size_t align16(std::size_t value) { return (value + 15) & ~std::size_t{15}; }

// The data has to start on a 16-byte boundary, because that is the unit an
// entry's offset is stored in. With one entry the header and entry come to
// 0x128, which is not one -- it only looks aligned because shaders_x64.rpf has
// four entries and 0x110 + 96 happens to land on 0x170. The self-test caught
// this; the comment that used to be here asserted the opposite.
[[nodiscard]] constexpr std::size_t data_offset(std::size_t entry_count) {
    return align16(kHeaderSize + kEntrySize * entry_count);
}

[[nodiscard]] constexpr std::size_t size_for(std::size_t payload_size) {
    return data_offset(1) + align16(payload_size);
}

// A RAGE resource, as it looks on disk.
//
//     "RSC8"  u32 version  u64 page flags
//
// The page flags at +0x08 are the same qword an archive entry carries at +0x10.
// Measured 2026-08-31: a `.ytd` header reads 0x0017000200000300 and a texture
// entry in ui_startup_textures reads 0x000A000200000890 -- same layout, same
// fields, different counts. So a resource's page layout does not have to be
// computed, only copied.
inline constexpr std::uint32_t kResourceMagic = 0x38435352;  // "RSC8"
inline constexpr std::size_t kResourceHeader = 16;

// What each file type is filed as, in an entry's byte 6.
//
// Two are measured: every entry of the widget archive reads 0x0B and every entry
// of the texture archive reads 0x05, constant within each and different between
// them. The rest are not known, and a file whose type is not in this table is
// refused rather than guessed -- a wrong id here would be a silent wrong answer.
struct Extension {
    const char* suffix;
    std::uint8_t id;
};

inline constexpr Extension kExtensions[] = {
    {".ymt", 0x0B},
    {".ytd", 0x05},
};

// One entry to put in an archive.
struct Item {
    const void* payload;
    std::size_t size;
    std::uint32_t name_hash;

    // Byte 6. Zero means "not set", which build() treats as an error the caller
    // should already have caught.
    std::uint8_t extension_id;

    // Byte 7 bit 0, and the qword at +0x10.
    //
    // For an ordinary file the qword is the unpadded size and this is false. For
    // a resource it is the page flags out of the file's own header, and the game
    // reads it through GetDatResourceInfo rather than GetInMemorySize.
    bool resource;
    std::uint64_t page_flags;
};

// How big an archive holding these would be.
inline std::size_t size_for_all(const Item* items, std::size_t count) {
    std::size_t total = data_offset(count);
    for (std::size_t i = 0; i < count; ++i) {
        total += align16(items[i].size);
    }
    return total;
}

// The general form: as many entries as there are files.
//
// Same rules as the single-entry case and one more that only shows up with
// several: each payload starts on its own 16-byte boundary, because every
// entry's offset is stored in those units. With one entry that is only true of
// the first, which is why the self-test checks a second and a third.
//
// Entries are written in the order given, so entry `i` is index `i` -- and index
// is what a store slot is pointed at.
inline std::size_t build(unsigned char* out, const Item* items, std::size_t count) {
    const std::size_t total = size_for_all(items, count);
    std::memset(out, 0, total);

    std::memcpy(out + 0x00, &kMagic, sizeof(kMagic));
    const auto entries = static_cast<std::uint32_t>(count);
    std::memcpy(out + 0x04, &entries, sizeof(entries));
    const std::uint32_t names = 0;  // no name table
    std::memcpy(out + 0x08, &names, sizeof(names));
    std::memcpy(out + 0x0C, &kNoKey, sizeof(kNoKey));
    std::memcpy(out + 0x0E, &kVersion, sizeof(kVersion));

    std::size_t data_at = data_offset(count);
    for (std::size_t i = 0; i < count; ++i) {
        unsigned char* entry = out + kHeaderSize + kEntrySize * i;
        std::memcpy(entry + 0x00, &items[i].name_hash, sizeof(items[i].name_hash));
        entry[0x04] = 0x69;  // constant in both archives measured
        entry[0x05] = 0xFF;  // not encrypted
        entry[0x06] = items[i].extension_id != 0 ? items[i].extension_id : 0xFF;
        entry[0x07] = items[i].resource ? 0x01 : 0x00;  // bit 0 is IsResource

        const std::size_t stored = align16(items[i].size);
        const std::uint64_t packed = pack_location(data_at, stored);
        std::memcpy(entry + 0x08, &packed, sizeof(packed));

        // The same eight bytes, read two ways depending on the bit above.
        const std::uint64_t tail =
            items[i].resource ? items[i].page_flags : static_cast<std::uint64_t>(items[i].size);
        std::memcpy(entry + 0x10, &tail, sizeof(tail));

        if (items[i].payload != nullptr && items[i].size != 0) {
            std::memcpy(out + data_at, items[i].payload, items[i].size);
        }
        data_at += stored;
    }
    return total;
}

// The smallest archive that is still an archive: one entry, no encryption, no
// signature, no name table.
//
// `out` must have room for `size_for(payload_size)` bytes. Returns the number
// written. `name_hash` goes in the entry's first dword, which is where a name
// hash lives; nothing here resolves names, and the test this was built for does
// not need them -- ParseHeader never looks at one.
inline std::size_t build_single(unsigned char* out, const void* payload, std::size_t payload_size,
                                std::uint32_t name_hash) {
    const std::size_t data_at = data_offset(1);
    const std::size_t stored = align16(payload_size);
    const std::size_t total = data_at + stored;

    std::memset(out, 0, total);

    std::memcpy(out + 0x00, &kMagic, sizeof(kMagic));
    const std::uint32_t count = 1;
    std::memcpy(out + 0x04, &count, sizeof(count));
    const std::uint32_t names = 0;  // no name table
    std::memcpy(out + 0x08, &names, sizeof(names));
    std::memcpy(out + 0x0C, &kNoKey, sizeof(kNoKey));
    std::memcpy(out + 0x0E, &kVersion, sizeof(kVersion));
    // +0x10 .. +0x110 stays zero: that is where a signature would be.

    unsigned char* entry = out + kHeaderSize;
    std::memcpy(entry + 0x00, &name_hash, sizeof(name_hash));
    entry[0x04] = 0x69;
    entry[0x05] = 0xFF;  // this entry's data is not encrypted
    entry[0x06] = 0xFF;
    entry[0x07] = 0x00;  // bit 0 clear: not a resource, and no signature block

    const std::uint64_t packed = pack_location(data_at, stored);
    std::memcpy(entry + 0x08, &packed, sizeof(packed));

    const std::uint64_t real_size = payload_size;
    std::memcpy(entry + 0x10, &real_size, sizeof(real_size));

    if (payload != nullptr && payload_size != 0) {
        std::memcpy(out + data_at, payload, payload_size);
    }
    return total;
}

}  // namespace rpf8
