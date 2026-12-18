module;

#include <common.hxx>

export module assets;

import common;

// Assets that later updates broke, put back as the game shipped them or corrected
namespace
{
    // Name hash of the game's assets: lowercase, one at a time
    constexpr uint32_t Joaat(std::string_view text)
    {
        uint32_t hash = 0;
        for (char c : text)
        {
            hash += uint8_t(c >= 'A' && c <= 'Z' ? c + 32 : c);
            hash += hash << 10;
            hash ^= hash >> 6;
        }
        hash += hash << 3;
        hash ^= hash >> 11;
        hash += hash << 15;
        return hash;
    }

    // RAGE string: text, then its length
    struct AtString
    {
        char* data;
        uint16_t length;
        uint16_t capacity;
    };

    // Carrying sacks at camp: an extra content pack brings its own copy of the ambient walk clips, with a sack carry that
    // floats in front of Arthur. Its line in the pack's file list is pointed at the base game's copy of the same archive,
    // as the paths are filled in.
    constexpr std::string_view PackClips = "dlc_content_extra_platform:/anim/ingame/clip_amb_wander.rpf";
    constexpr std::string_view BaseClips = "platform:/anim/ingame/clip_amb_wander.rpf";

    SafetyHookInline ResolveDeviceHook{};
    int64_t ResolveDevice(AtString* path, const char* device, const char* folder, const char* name)
    {
        const auto result = ResolveDeviceHook.unsafe_call<int64_t>(path, device, folder, name);
        if (path->data && std::string_view(path->data) == PackClips)
        {
            // The game keeps the resolved path in a zero-filled buffer of fixed length; the shorter path fits where
            // the pack's was, and the rest of that is cleared the same way
            std::memcpy(path->data, BaseClips.data(), BaseClips.size());
            std::memset(path->data + BaseClips.size(), 0, PackClips.size() - BaseClips.size());
        }
        return result;
    }

    // Micah's hair and coat in cutscenes: the first patch pack's model archive brings its own copies of his cutscene
    // cloth, which tear and float. A later archive registering one of these names replaces the base game's copy, so
    // their first registration is kept.
    constexpr uint32_t MicahCloth[] =
    {
        Joaat("cs_micahbell_ms1_coat_000"),
        Joaat("cs_micahbell_ms1_hair_000"),
        Joaat("cs_micahbell_ms1_hair_001"),
        Joaat("cs_micahbell_ms1_hair_002"),
    };
    constexpr uint32_t NoArchive = 0xFFFFFFFF;
    std::atomic<uint32_t> MicahClothArchive[std::size(MicahCloth)]{ NoArchive, NoArchive, NoArchive, NoArchive };

    void** StreamingModules = nullptr;
    void* ClothStoreVtable = nullptr;
    SafetyHookMid RegisterFileHook{};

    // The countdown timer of Five Finger Fillet and other timed activities: an update gave it a second line whose text
    // is the designer's placeholder, "Message". The game reads the corrected widget from the plugin's folder instead.
    constexpr uint32_t CountdownTimer = Joaat("core/countdown_timer");
    std::vector<uint8_t> CountdownTimerFile;
    SafetyHookMid LoadMetadataHook{};
    SafetyHookMid PlaceMetadataHook{};

    // The data and size the store is about to parse, for its slot
    void ReplaceMetadata(SafetyHookContext& ctx, void* store, uint32_t slot)
    {
        // The store's own lookup: name hash to slot
        using FindSlot = int32_t* (*)(void*, int32_t*, uint32_t);
        int32_t countdownSlot = -1;
        (*reinterpret_cast<FindSlot**>(store))[5](store, &countdownSlot, CountdownTimer);
        if (countdownSlot >= 0 && uint32_t(countdownSlot) == slot)
        {
            ctx.r8 = uintptr_t(CountdownTimerFile.data());
            ctx.r9 = CountdownTimerFile.size();
        }
    }
}

class Assets
{
public:
    Assets()
    {
        FusionFix::onInitEvent() += []()
        {
            // Fills in the device of a path from a content pack's file list
            auto pattern = hook::pattern("48 8B C4 48 89 58 08 48 89 70 10 48 89 78 18 55 41 56 41 57 48 8D A8 B8 FA FF FF 48 81 EC 30 06 00 00 49 8B F8 48 8B DA");
            ResolveDeviceHook = safetyhook::create_inline(pattern.get_first(), ResolveDevice);

            // Every streaming module, by index
            pattern = hook::pattern("3D FF 00 00 00 74 ? 48 98 4C 8D 35 ? ? ? ?");
            StreamingModules = injector::GetAbsoluteOffset(*pattern.get_first<int32_t>(12), pattern.get_first<uint8_t>(16)).get<void*>();

            // ClothStore's constructor, and the vtable it sets
            pattern = hook::pattern("48 8B C4 53 48 83 EC 40 C7 40 F0 0B 00 00 00 48 8D 15 ? ? ? ? C6 40 E8 00 41 B9 01 00 00 00 C6 40 E0 00 48 8B D9 C7 40 D8 00 01 00 00 45 8D 41 43");
            ClothStoreVtable = injector::GetAbsoluteOffset(*pattern.get_first<int32_t>(58), pattern.get_first<uint8_t>(62)).get<void>();

            // An archive registering its files: name hash in r8d, module index in r9d, archive in r15d. The hook sits on
            // the last argument store, ahead of the call: the called code checks where it was called from.
            pattern = hook::pattern("8A 4F 75 48 8D 94 24 ? ? ? ? 88 4C 24 40 44 8B C8 C6 44 24 38 00 48 8D 0D ? ? ? ? C6 44 24 30 01 44 8B C3");
            static const auto registerCall = pattern.get_first<uint8_t>(0x30);
            RegisterFileHook = safetyhook::create_mid(pattern.get_first(0x26), [](SafetyHookContext& ctx)
            {
                const auto hash = uint32_t(ctx.r8);
                const auto it = std::find(std::begin(MicahCloth), std::end(MicahCloth), hash);
                if (it == std::end(MicahCloth))
                    return;

                void* module = StreamingModules[uint32_t(ctx.r9)];
                if (!module || *reinterpret_cast<void**>(module) != ClothStoreVtable)
                    return;

                auto& first = MicahClothArchive[it - std::begin(MicahCloth)];
                const auto archive = uint32_t(ctx.r15);
                uint32_t expected = NoArchive;
                if (first.compare_exchange_strong(expected, archive) || expected == archive)
                    return;

                // Skips the registration call
                ctx.rip = uintptr_t(registerCall + 5);
            });

            std::ifstream file(GetThisModulePath() / "RDR2.FusionFix" / "countdown_timer.ymt", std::ios::binary);
            if (!file)
                return;
            CountdownTimerFile.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());

            // MetaDataStore parsing a file it streamed in: data in r8, size in r9d, slot in ebx
            pattern = hook::pattern("48 8B 06 48 8D 54 24 70 48 89 44 24 28 48 8D 4C 24 30 48 8D 05 ? ? ? ? 44 8B CD 4D 8B C6 48 89 44 24 20 E8");
            LoadMetadataHook = safetyhook::create_mid(pattern.get_first(0x24), [](SafetyHookContext& ctx)
            {
                ReplaceMetadata(ctx, reinterpret_cast<void*>(ctx.rdi), uint32_t(ctx.rbx));
            });

            // The same for a file streamed in as a resource
            pattern = hook::pattern("48 8D 05 ? ? ? ? 44 8B CA 48 8D 55 20 48 89 44 24 20 E8");
            PlaceMetadataHook = safetyhook::create_mid(pattern.get_first(0x13), [](SafetyHookContext& ctx)
            {
                ReplaceMetadata(ctx, reinterpret_cast<void*>(ctx.r14), uint32_t(ctx.rbx));
            });
        };
    }
} Assets;
