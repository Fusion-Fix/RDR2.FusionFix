#include "timerfix.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "assetstore.h"
#include "log.h"
#include "mem.h"

namespace timerfix {
namespace {

// MetaDataStore, and everything measured about this asset on 2026-08-30.
constexpr std::uintptr_t kMetaStore = 0x59B3E00;
constexpr const char* kName = "core/countdown_timer";

// What the slot must still read before anything is written. If a future patch
// moves the widget archive, this stops instead of writing a stale answer.
constexpr std::uint32_t kFromImage = 0x0048;
constexpr std::uint32_t kFromIndex = 0x027;

// Where the file goes. `update\` is the name asked for in idea 17; one level
// below the plugin, because `update:` is a mount point in this game and
// `update_4.rpf` sits in the game root, and a log line naming either would be
// ambiguous.
constexpr const wchar_t* kRelative = L"update\\core\\countdown_timer.ymt";

bool g_done = false;

// Our own module, without threading a handle through three call sites for it.
HMODULE self() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&kName), &module);
    return module;
}

std::filesystem::path beside_plugin() {
    wchar_t path[MAX_PATH]{};
    if (self() == nullptr || GetModuleFileNameW(self(), path, MAX_PATH) == 0) {
        return {};
    }
    std::filesystem::path result(path);
    result.remove_filename();
    result /= kRelative;
    return result;
}

std::filesystem::path beside_log() {
    std::filesystem::path result = logger::path();
    if (result.empty()) {
        return {};
    }
    result.remove_filename();
    result /= kRelative;
    return result;
}

bool read_file(const std::filesystem::path& from, std::vector<unsigned char>* out) {
    std::ifstream in(from, std::ios::binary | std::ios::ate);
    if (!in) {
        return false;
    }
    const std::streamoff size = in.tellg();
    if (size <= 0 || size > 4 * 1024 * 1024) {
        return false;
    }
    out->resize(static_cast<std::size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(out->data()), size);
    return static_cast<bool>(in);
}

}  // namespace

bool payload(std::vector<unsigned char>* bytes, std::uint32_t* name_hash) {
    for (const std::filesystem::path& where : {beside_plugin(), beside_log()}) {
        if (where.empty()) {
            continue;
        }
        if (read_file(where, bytes)) {
            *name_hash = assetstore::joaat(kName);
            logger::info("timer: {} ({} bytes) will be filed as \"{}\" (hash 0x{:08X})",
                         where.string(), bytes->size(), kName, *name_hash);
            return true;
        }
        logger::info("timer: no {}", where.string());
    }
    return false;
}

void rebind(std::uintptr_t module_base, std::uint32_t image) {
    if (g_done) {
        return;
    }

    std::uintptr_t table = 0;
    if (!assetstore::read_pointer(module_base + assetstore::kStreamTable, &table) || table == 0) {
        logger::info("timer: the streaming table could not be read");
        return;
    }

    assetstore::Store store{};
    if (!assetstore::read_store(module_base + kMetaStore, &store)) {
        logger::info("timer: MetaDataStore could not be read");
        return;
    }

    const std::int32_t slot = assetstore::find_slot(store, assetstore::joaat(kName));
    if (slot < 0) {
        logger::info("timer: \"{}\" is not registered", kName);
        return;
    }

    std::uint32_t stream[2]{};
    if (!assetstore::read_stream_entry(table, store.base_index + slot, stream)) {
        logger::info("timer: slot {} could not be read", slot);
        return;
    }
    const assetstore::Binding now = assetstore::unpack(stream[0]);
    if (now.image != kFromImage || now.index != kFromIndex) {
        logger::info("timer: slot {} reads {:04X}:{:03X}, expected {:04X}:{:03X} -- leaving it",
                     slot, now.image, now.index, kFromImage, kFromIndex);
        return;
    }

    if ((stream[1] & assetstore::kStateMask) != 0) {
        logger::info("timer: slot {} is loaded right now -- will try again", slot);
        return;
    }

    std::uint8_t bytes[32]{};
    std::uint8_t flag = 0;
    if (!assetstore::read_slot(store, slot, bytes, &flag) ||
        (flag & assetstore::kSlotFree) != 0) {
        logger::info("timer: slot {} is free or unreadable -- leaving it alone", slot);
        return;
    }
    if (*reinterpret_cast<const std::uint32_t*>(bytes + 8) != 0 ||
        *reinterpret_cast<void* const*>(bytes) != nullptr) {
        logger::info("timer: slot {} is referenced right now -- will try again", slot);
        return;
    }

    const assetstore::Binding wanted{image, 0};
    if (!assetstore::write_stream_binding(table, store.base_index + slot, wanted.packed())) {
        logger::info("timer: writing slot {} failed", slot);
        return;
    }
    std::uint32_t after[2]{};
    if (!assetstore::read_stream_entry(table, store.base_index + slot, after) ||
        after[0] != wanted.packed()) {
        logger::info("timer: slot {} did not take the write", slot);
        return;
    }

    g_done = true;
    logger::info("timer: slot {} {:04X}:{:03X} -> {:04X}:{:03X}   the placeholder should be gone",
                 slot, now.image, now.index, wanted.image, wanted.index);
}

}  // namespace timerfix
