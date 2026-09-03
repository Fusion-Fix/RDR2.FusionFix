#include "provider.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

#include <cctype>

#include "assetstore.h"
#include "log.h"
#include "mem.h"
#include "rpf8.h"

namespace provider {
namespace {

// The four stores this project knows, in the order a name is tried against
// them. A name that exists in two would be ambiguous; none has been seen to, and
// the log names the store that answered so it would show.
struct Store {
    const char* name;
    std::uintptr_t rva;
};

constexpr Store kStores[] = {
    {"clip", assetstore::kClipStore},
    {"meta", 0x59B3E00},
    {"cloth", 0x5A8A810},
    {"expr", 0x5AD9CF0},

    // Derived on 2026-08-31, by a recipe calibrated on two of the four above.
    //
    // A texture supplied through `update` was refused with "is in none of the 4
    // stores", which is the answer that says which gap is next. Every store
    // names itself in the image -- `TxdStore`, `FragmentStore`, once each -- and
    // the constructor that takes the name is reached the same way each time:
    //
    //     the name string -> the one lea rdx that points at it
    //     -> back to the prologue 48 8B C4 53 48 83 EC 40
    //     -> the one E8 that calls it -> the lea rcx just before that call
    //
    // `this` arrives in rcx from the caller, so the instance is the caller's
    // business and that lea is it. Run against ClipStore it produces 0x5A9B830
    // and against ClothStore 0x5A8A810 -- the two addresses this project has
    // been using for months, arrived at independently. That is the calibration.
    {"txd", 0x5A9DC50},
    {"frag", 0x5A8ABE0},

    // The rest of what the same recipe finds, 2026-09-01. Twenty-five names in
    // the image end in "Store" and eleven of them reach a constructor this way;
    // three of those eleven are ClipStore, ClothStore and ExprDictStore at the
    // addresses this project already had, which is now a three-way calibration
    // rather than a two-way one.
    {"anim", 0x5A9B6D0},
    {"maptypes", 0x5A8ACF0},
    {"networkdef", 0x5A8A8E0},
    {"posematcher", 0x5A9D910},
    {"scaleform", 0x5B28DA0},
    {"script", 0x4A5CC50},
};

// Does this look like a store at all?
//
// The two entries above are derived rather than observed, and a wrong address
// would be read as a store made of whatever happens to be there. The lookup
// itself is nearly safe -- find_slot compares hashes exactly, so garbage almost
// never answers -- but "nearly" is not a reason to skip four comparisons.
bool plausible(const assetstore::Store& store) {
    return store.slots != nullptr && store.flags != nullptr && store.stride != 0 &&
           store.stride <= 0x100 && store.modulus != 0 && store.modulus < 0x100000;
}

constexpr const wchar_t* kFolder = L"update";

// Anything much larger than this is not a fix, it is somebody's mod pack, and
// the refusal should be loud rather than a slow crash.
constexpr std::uintmax_t kMaxFile = 8 * 1024 * 1024;
constexpr std::size_t kMaxFiles = 256;

struct Item {
    std::string name;                  // core/countdown_timer
    std::uint32_t hash = 0;
    std::vector<unsigned char> bytes;  // the file, header stripped if a resource
    std::uint32_t index = 0;           // its entry in the archive
    std::uint8_t extension_id = 0;
    bool resource = false;
    std::uint64_t page_flags = 0;
    bool hashed_name = false;  // the file was named 0x…, so the hash is its own
    bool reported = false;  // a refusal is worth saying once, not once a second
};

// What byte 6 should say, from the file's suffix.
std::uint8_t extension_id(const std::filesystem::path& file) {
    std::string suffix = file.extension().string();
    std::transform(suffix.begin(), suffix.end(), suffix.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const rpf8::Extension& known : rpf8::kExtensions) {
        if (suffix == known.suffix) {
            return known.id;
        }
    }
    return 0;
}

// Is this a RAGE resource, and if so what does its header say?
//
// The page flags are copied out of the file rather than computed. What is not
// established is whether the archive stores a resource with its header or
// without: OpenIV writes one when it extracts, which suggests the archive does
// not keep it, and every entry's on-disk size is 16-aligned so the sizes cannot
// settle it either way.
//
// Was stripped, and that was wrong, or at least it is the first thing to change.
//
// 2026-08-31: with it stripped, the texture bound cleanly -- txd slot 46998,
// 0E39:033 -> 0001:001, "2 of 2 file(s) in place" -- and the game died with its
// own Unknown error FFFFFFFF as soon as it read the entry. The chain works and
// the bytes are not acceptable, which narrows the fault to how the payload is
// framed rather than to whether any of this is possible.
//
// The sixteen bytes go back in first because they were the acknowledged guess.
// If it still fails, the next suspects in order are the compressor field, which
// is 0 here while every shipped entry reads 2, and the extension id.
constexpr bool kStripResourceHeader = false;

bool resource_header(std::vector<unsigned char>* bytes, std::uint64_t* flags) {
    if (bytes->size() < rpf8::kResourceHeader) {
        return false;
    }
    std::uint32_t magic = 0;
    std::memcpy(&magic, bytes->data(), sizeof(magic));
    if (magic != rpf8::kResourceMagic) {
        return false;
    }
    std::memcpy(flags, bytes->data() + 8, sizeof(*flags));
    if (kStripResourceHeader) {
        bytes->erase(bytes->begin(), bytes->begin() + rpf8::kResourceHeader);
    }
    return true;
}

std::vector<Item> g_items;
std::vector<unsigned char> g_archive;
bool g_bound = false;
std::size_t g_last_done = static_cast<std::size_t>(-1);

HMODULE self() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&kFolder), &module);
    return module;
}

// Three places, the game root first, and the log says which one answered.
//
// rschi's choice, 2026-09-02, and the better one. `update\` beside the game is
// where somebody coming from any other mod tool looks, and it reads as belonging
// to the game rather than to one plugin among several. My argument for putting it
// under `plugins\` was tidiness -- everything this project owns in one place --
// which is a maintainer's convenience and not a user's.
//
// The name is crowded there, with `update_1.rpf` through `update_4.rpf` beside it
// and `update:` being one of the game's own mount points, so every log line names
// the folder it actually read in full rather than saying "update".
std::vector<std::filesystem::path> candidates() {
    std::vector<std::filesystem::path> out;

    wchar_t path[MAX_PATH]{};
    if (self() != nullptr && GetModuleFileNameW(self(), path, MAX_PATH) != 0) {
        std::filesystem::path beside(path);
        beside.remove_filename();
        // The game root, one level up from `plugins\`.
        out.push_back(beside.parent_path().parent_path() / kFolder);
        out.push_back(beside / kFolder);
    }
    if (std::filesystem::path log = logger::path(); !log.empty()) {
        log.remove_filename();
        out.push_back(log / kFolder);
    }
    return out;
}

// `core\countdown_timer.ymt` under the folder becomes `core/countdown_timer`.
//
// Forward slashes because that is what the game's own names use, and the
// extension goes because the store's name does not carry one -- which is how
// `core/countdown_timer` hashed to the value the slot was found under, while
// `core/countdown_timer.ymt` hashed to nothing.
std::string asset_name(const std::filesystem::path& root, const std::filesystem::path& file) {
    std::filesystem::path relative = std::filesystem::relative(file, root);
    relative.replace_extension();
    std::string name = relative.string();
    std::replace(name.begin(), name.end(), '\\', '/');
    return name;
}

bool read_file(const std::filesystem::path& from, std::vector<unsigned char>* out) {
    std::ifstream in(from, std::ios::binary | std::ios::ate);
    if (!in) {
        return false;
    }
    const std::streamoff size = in.tellg();
    if (size <= 0) {
        return false;
    }
    out->resize(static_cast<std::size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(out->data()), size);
    return static_cast<bool>(in);
}

bool collect(const std::filesystem::path& root) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        return false;
    }

    for (std::filesystem::recursive_directory_iterator it(root, ec), end; it != end && !ec;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) {
            continue;
        }
        if (g_items.size() >= kMaxFiles) {
            logger::info("update: more than {} files -- the rest are ignored", kMaxFiles);
            break;
        }
        const std::uintmax_t size = it->file_size(ec);
        if (ec || size == 0 || size > kMaxFile) {
            logger::info("update: {} is {} bytes -- skipped", it->path().string(), size);
            continue;
        }

        Item item;
        item.name = asset_name(root, it->path());
        if (item.name.empty()) {
            continue;
        }
        // The last component decides how the name becomes a hash.
        std::string leaf = it->path().stem().string();
        if (parse_hash_name(leaf.c_str(), &item.hash)) {
            item.hashed_name = true;
        } else {
            item.hash = assetstore::joaat(item.name.c_str());
        }
        if (!read_file(it->path(), &item.bytes)) {
            logger::info("update: {} could not be read", it->path().string());
            continue;
        }

        item.extension_id = extension_id(it->path());
        if (item.extension_id == 0) {
            logger::info("update: {} -- no id is known for that file type, skipped",
                         it->path().string());
            logger::info("update:   two are measured: .ymt is 0x0B and .ytd is 0x05. Guessing a");
            logger::info("update:   third would be a silent wrong answer, so it is refused");
            continue;
        }

        item.resource = resource_header(&item.bytes, &item.page_flags);
        item.index = static_cast<std::uint32_t>(g_items.size());
        if (item.resource) {
            logger::info("update:   \"{}\" hash 0x{:08X}{}, resource, {} bytes, pages"
                         " 0x{:016X} -> entry {}",
                         item.name, item.hash, item.hashed_name ? " (from the name)" : "",
                         item.bytes.size(), item.page_flags, item.index);
        } else {
            logger::info("update:   \"{}\" hash 0x{:08X}{}, {} bytes -> entry {}", item.name,
                         item.hash, item.hashed_name ? " (from the name)" : "", item.bytes.size(),
                         item.index);
        }
        g_items.push_back(std::move(item));
    }
    return !g_items.empty();
}

}  // namespace

std::vector<std::filesystem::path> folders() { return candidates(); }

const char* locate_hash(std::uintptr_t module_base, std::uint32_t hash,
                        std::uint32_t* streaming_index) {
    for (const Store& where : kStores) {
        assetstore::Store store{};
        if (!assetstore::read_store(module_base + where.rva, &store) || !plausible(store)) {
            continue;
        }
        const std::int32_t slot = assetstore::find_slot(store, hash);
        if (slot < 0) {
            continue;
        }
        *streaming_index = store.base_index + static_cast<std::uint32_t>(slot);
        return where.name;
    }
    return nullptr;
}

const char* locate(std::uintptr_t module_base, const char* name, std::uint32_t* streaming_index) {
    return locate_hash(module_base, assetstore::joaat(name), streaming_index);
}

bool prepare() {
    if (!g_archive.empty()) {
        return true;
    }

    for (const std::filesystem::path& root : candidates()) {
        std::error_code ec;
        if (!std::filesystem::is_directory(root, ec)) {
            continue;
        }
        logger::info("update: reading {}", root.string());
        if (collect(root)) {
            break;
        }
        logger::info("update:   nothing usable in it");
    }
    if (g_items.empty()) {
        return false;
    }

    std::vector<rpf8::Item> items;
    items.reserve(g_items.size());
    for (const Item& item : g_items) {
        items.push_back({item.bytes.data(), item.bytes.size(), item.hash, item.extension_id,
                         item.resource, item.page_flags});
    }
    g_archive.resize(rpf8::size_for_all(items.data(), items.size()));
    const std::size_t written = rpf8::build(g_archive.data(), items.data(), items.size());
    g_archive.resize(written);

    logger::info("update: {} file(s) in a {} byte archive", g_items.size(), written);
    return true;
}

std::size_t entry_count() { return g_items.size(); }

const std::vector<unsigned char>& archive() { return g_archive; }

bool bind(std::uintptr_t module_base, std::uint32_t image) {
    if (g_bound || g_items.empty()) {
        return true;
    }

    std::uintptr_t table = 0;
    if (!assetstore::read_pointer(module_base + assetstore::kStreamTable, &table) || table == 0) {
        logger::info("update: the streaming table could not be read");
        return false;
    }

    std::size_t done = 0;
    for (Item& item : g_items) {
        bool placed = false;
        for (const Store& where : kStores) {
            assetstore::Store store{};
            if (!assetstore::read_store(module_base + where.rva, &store) || !plausible(store)) {
                continue;
            }
            const std::int32_t slot = assetstore::find_slot(store, item.hash);
            if (slot < 0) {
                continue;
            }

            std::uint32_t stream[2]{};
            if (!assetstore::read_stream_entry(table, store.base_index + slot, stream)) {
                logger::info("update: \"{}\" {} slot {} could not be read", item.name, where.name,
                             slot);
                placed = true;  // found it, cannot use it; do not try the next store
                break;
            }
            const assetstore::Binding now = assetstore::unpack(stream[0]);
            if (now.image == image) {
                placed = true;
                ++done;
                break;  // already ours from an earlier pass
            }

            if ((stream[1] & assetstore::kStateMask) != 0) {
                if (!item.reported) {
                    item.reported = true;
                    logger::info("update: \"{}\" is loaded right now -- will try again", item.name);
                }
                placed = true;
                break;
            }

            std::uint8_t bytes[32]{};
            std::uint8_t flag = 0;
            if (!assetstore::read_slot(store, slot, bytes, &flag) ||
                (flag & assetstore::kSlotFree) != 0) {
                logger::info("update: \"{}\" {} slot {} is free -- leaving it alone", item.name,
                             where.name, slot);
                placed = true;
                break;
            }
            if (*reinterpret_cast<const std::uint32_t*>(bytes + 8) != 0 ||
                *reinterpret_cast<void* const*>(bytes) != nullptr) {
                if (!item.reported) {
                    item.reported = true;
                    logger::info("update: \"{}\" is referenced right now -- will try again", item.name);
                }
                placed = true;
                break;
            }

            const assetstore::Binding wanted{image, item.index};
            if (!assetstore::write_stream_binding(table, store.base_index + slot,
                                                  wanted.packed())) {
                logger::info("update: writing \"{}\" failed", item.name);
                placed = true;
                break;
            }
            std::uint32_t after[2]{};
            if (!assetstore::read_stream_entry(table, store.base_index + slot, after) ||
                after[0] != wanted.packed()) {
                logger::info("update: \"{}\" did not take the write", item.name);
                placed = true;
                break;
            }

            ++done;
            placed = true;
            logger::info("update: \"{}\" {} slot {}, {:04X}:{:03X} -> {:04X}:{:03X}", item.name,
                         where.name, slot, now.image, now.index, wanted.image, wanted.index);
            break;
        }
        if (!placed) {
            logger::info("update: \"{}\" (hash 0x{:08X}) is in none of the {} store(s) -- check",
                         item.name, item.hash, sizeof(kStores) / sizeof(kStores[0]));
            logger::info("update:   the name: it comes from the path under the folder, without");
            logger::info("update:   its extension");
        }
    }

    if (done != g_last_done || done == g_items.size()) {
        g_last_done = done;
        logger::info("update: {} of {} file(s) in place", done, g_items.size());
    }
    if (done == g_items.size()) {
        g_bound = true;
    }
    return g_bound;
}

}  // namespace provider
