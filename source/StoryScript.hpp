#pragma once
#ifdef ASI_OVERLAY
#include <bit>
#include <optional>

namespace StoryDebug::Script
{
    // Script arguments and vector result components each occupy an eight-byte slot.
    struct Context
    {
        uint64_t* result;
        uint64_t count;
        uint64_t* args;
        uint64_t scratch[32]{};
    };

    struct Native
    {
        using Handler = void(*)(Context*);
        Handler handler{};
        uint64_t hash;
        Native* next;
        static inline Native* first{};

        explicit Native(uint64_t id) : hash(id), next(first) { first = this; }

        void Resolve()
        {
            // lea rdx, handler / mov rcx, native hash / call register
            std::string pattern = "48 8D 15 ? ? ? ? 48 B9";
            for (auto byte : std::bit_cast<std::array<uint8_t, 8>>(hash))
            {
                char hex[4];
                snprintf(hex, sizeof(hex), " %02X", byte);
                pattern += hex;
            }
            auto entry = hook::pattern(pattern + " E8").get_first<uint8_t>();
            handler = reinterpret_cast<Handler>(entry + 7 + *reinterpret_cast<int32_t*>(entry + 3));
        }

        static uint64_t Slot(float value) { return std::bit_cast<uint32_t>(value); }
        template<class T> static uint64_t Slot(T value) { return uint64_t(value); }

        template<class... T> auto Call(T... values) const
        {
            std::array<uint64_t, 3> result{};
            uint64_t args[16]{ Slot(values)... };
            Context context{ result.data(), sizeof...(T), args };
            handler(&context);
            return result;
        }

        template<class... T> int operator()(T... values) const { return int(Call(values...)[0]); }
    };

    Native PlayerId{ 0x217E9DC48139933D };
    Native PlayerPedId{ 0x096275889B8E0EE0 };
    Native GetEntityCoords{ 0xA86D5F069399F44D };
    Native SetEntityCoordsNoOffset{ 0x239A3351AC1DA385 };
    Native GetMount{ 0xE7E11B8DCBED1058 };
    Native IsPedOnMount{ 0x460BC76A0E10655E };
    Native IsPedInAnyVehicle{ 0x997ABD671D25CA0B };
    Native GetClockHours{ 0xC82CF208C2B19199 };
    Native GetClockMinutes{ 0x4E162231B823DBBF };
    Native SetClockTime{ 0x3A52C59FFB2DEED8 };
    Native PauseClock{ 0x4D1A590C92BF377E };
    Native GetCurrWeatherState{ 0x0AC679B2342F14F2 };
    Native SetWeatherType{ 0x59174F1AFE095B5A };
    Native SetTimeScale{ 0x9682AF6050854856 };
    Native GetEntityHealth{ 0x82368787EA73C0F7 };
    Native GetEntityMaxHealth{ 0x15D757606D170C3C };
    Native SetEntityHealth{ 0xAC2767ED8BDFAB15 };
    Native RestorePlayerStamina{ 0xC41F4B6E23FE6A4A };
    Native SetPlayerInvincible{ 0xFEBEEBC9CBDF4B12 };
    Native GetPlayerInvincible{ 0x0CBBCB2CCFA7DC4E };
    Native ClearBounty{ 0xC76F252371150D9A };
    Native GetCurrentPedWeapon{ 0x3A87E44BB9A01D54 };
    Native GiveWeaponToPed{ 0x5E3BDDBCB83F3D84 };
    Native IsPauseMenuActive{ 0x535384D6067BA42E };
    Native NetworkIsGameInProgress{ 0x10FAB35428CCC9D7 };
    Native IsPlayerControlOn{ 0x7964097FCE4C244B };
    Native MoneyGetCashBalance{ 0x0C02DABFA3B98176 };
    Native MoneyIncrementCashBalance{ 0xBC3422DC91667621 };
    Native AddAmmoToPed{ 0xB190BCA3F4042F95 };
    Native SetAttributeCoreValue{ 0xC6258F41D86676E0 };
    Native GetAttributeCoreValue{ 0x36731AC041289BB1 };
    Native DisableAllControlActions{ 0x5F4B6931816E599B };
    Native ResetWantedForNewIncident{ 0x2728C77FBC4B9796 };
    Native GetBounty{ 0x54310AAB97B92816 };

    constexpr uint32_t Hash(const char* text)
    {
        uint32_t h{};
        while (*text)
        {
            h += *text++;
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        return h + (h << 15);
    }

    struct Item { const char* name; uint32_t hash; };
    constexpr Item weatherTypes[]{
        { "Sunny", Hash("sunny") }, { "Clear", Hash("highpressure") }, { "Clouds", Hash("clouds") },
        { "Overcast", Hash("overcast") }, { "Mist", Hash("misty") }, { "Fog", Hash("fog") },
        { "Drizzle", Hash("drizzle") }, { "Rain", Hash("rain") }, { "Thunderstorm", Hash("thunderstorm") },
        { "Snow", Hash("snow") }, { "Blizzard", Hash("blizzard") }, { "Sandstorm", Hash("sandstorm") }
    };
    constexpr Item weapons[]{
        { "Cattleman revolver", Hash("weapon_revolver_cattleman") },
        { "Schofield revolver", Hash("weapon_revolver_schofield") },
        { "Carbine repeater", Hash("weapon_repeater_carbine") },
        { "Springfield rifle", Hash("weapon_rifle_springfield") },
        { "Pump-action shotgun", Hash("weapon_shotgun_pump") },
        { "Bow", Hash("weapon_bow") }
    };

    struct Snapshot
    {
        int ped{}, health{}, stamina{}, deadEye{}, cash{}, bounty{}, weather{ -1 };
        bool invincible{}, frozen{}, movable{}, mounted{};
        Vec position{};
        float hours{}, speed{ 1 };
    };

    struct Requests
    {
        std::optional<Vec> move;
        std::optional<int> minutes, weather, weapon;
        std::optional<bool> freeze, invincible;
        std::optional<float> speed;
        bool heal{}, stamina{}, deadEye{}, clear{}, cash{}, ammo{}, horse{};
    };

    Snapshot state;
    Requests pending;
    std::mutex mutex;
    std::atomic<DWORD> gameThread{};
    std::atomic<bool> due{};
    SafetyHookInline playerHook;

    void Reset()
    {
        std::lock_guard lock(mutex);
        state = {};
        pending = {};
        due = false;
    }

    void Tick(int ped)
    {
        if (IsPauseMenuActive()) return;
        if (!ped || NetworkIsGameInProgress())
        {
            Reset();
            return;
        }
        if (Blocked()) DisableAllControlActions(0);
        auto player = PlayerId();
        auto maximum = GetEntityMaxHealth(ped, false);
        if (maximum <= 0 || GetEntityHealth(ped) <= 0 || !IsPlayerControlOn(player))
        {
            std::lock_guard lock(mutex);
            pending = {};
            state.ped = 0;
            state.movable = false;
            return;
        }

        Snapshot s;
        Requests r;
        {
            std::lock_guard lock(mutex);
            if (state.ped == ped || !state.ped)
            {
                s = state;
                if (state.ped) r = pending;
            }
            pending = {};
        }
        s.ped = ped;
        s.mounted = IsPedOnMount(ped) != 0;
        int target = s.mounted ? GetMount(ped) : ped;
        s.movable = target && !IsPedInAnyVehicle(ped, true);
        if (r.move && s.movable)
        {
            auto v = *r.move;
            if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z))
                SetEntityCoordsNoOffset(target, v.x, v.y, v.z, false, false, false);
        }
        if (r.minutes) SetClockTime(*r.minutes / 60, *r.minutes % 60, 0);
        if (r.freeze) PauseClock(s.frozen = *r.freeze, false);
        if (r.weather) SetWeatherType(weatherTypes[*r.weather].hash, true, true, false, 0.0f, false);
        if (r.speed) SetTimeScale(s.speed = *r.speed);
        if (r.invincible) SetPlayerInvincible(player, *r.invincible);
        if (r.heal)
        {
            SetEntityHealth(ped, maximum, 0);
            SetAttributeCoreValue(ped, 0, 100);
        }
        if (r.stamina)
        {
            SetAttributeCoreValue(ped, 1, 100);
            RestorePlayerStamina(player, 1.0f);
        }
        if (r.deadEye) SetAttributeCoreValue(ped, 2, 100);
        if (r.horse && s.mounted && target && GetEntityMaxHealth(target, false) > 0)
        {
            SetEntityHealth(target, GetEntityMaxHealth(target, false), 0);
            SetAttributeCoreValue(target, 0, 100);
            SetAttributeCoreValue(target, 1, 100);
        }
        if (r.clear)
        {
            ResetWantedForNewIncident(player);
            ClearBounty(player);
        }
        constexpr auto reason = Hash("add_reason_default");
        if (r.cash) MoneyIncrementCashBalance(10000, reason);
        if (r.weapon)
            GiveWeaponToPed(ped, weapons[*r.weapon].hash, 30, true, false, 0, false, 1.0f, 1.0f, reason, false, 0.0f, false);
        uint32_t weapon{};
        if (r.ammo && GetCurrentPedWeapon(ped, &weapon, true, 0, false) && weapon != Hash("weapon_unarmed"))
            AddAmmoToPed(ped, weapon, 30, reason);

        auto pos = GetEntityCoords.Call(target ? target : ped, true, false);
        auto component = [](uint64_t slot) { return std::bit_cast<float>(uint32_t(slot)); };
        s.position = { component(pos[0]), component(pos[1]), component(pos[2]) };
        s.health = std::clamp(int(std::lround(100.0f * GetEntityHealth(ped) / maximum)), 0, 100);
        s.stamina = GetAttributeCoreValue(ped, 1);
        s.deadEye = GetAttributeCoreValue(ped, 2);
        s.invincible = GetPlayerInvincible(player) != 0;
        s.cash = MoneyGetCashBalance();
        s.bounty = GetBounty(player);
        s.hours = GetClockHours() + GetClockMinutes() / 60.0f;
        uint32_t from{}, to{};
        float blend{};
        GetCurrWeatherState(&from, &to, &blend);
        s.weather = -1;
        for (int i = 0; i < int(std::size(weatherTypes)); ++i)
            if (weatherTypes[i].hash == (blend >= 0.5f ? to : from)) s.weather = i;
        std::lock_guard lock(mutex);
        state = s;
    }

    // Borrow the active Story script context once per game frame.
    void ReadPlayer(Context* context)
    {
        playerHook.unsafe_call(context);
        if (playing && GetCurrentThreadId() == gameThread && due.exchange(false))
            Tick(int(*context->result));
    }

    std::string Dollars(int cents)
    {
        char text[32];
        snprintf(text, sizeof(text), "$%.2f", cents / 100.0);
        return text;
    }

    template<size_t N> std::vector<std::string> Names(const Item (&items)[N])
    {
        std::vector<std::string> names;
        for (auto& item : items) names.emplace_back(item.name);
        return names;
    }

    void Providers(bool available);

    void Draw(asi_overlay::OverlayUI& ui)
    {
        std::lock_guard lock(mutex);
        static bool available{};
        if (available != bool(state.ped))
        {
            available = state.ped != 0;
            Providers(available);
        }
        asi_debug::DrawMenu(ui);
        if (state.ped)
        {
            if (ui.Section("Player"))
            {
                ui.Value("Health", std::to_string(state.health) + "%");
                if (ui.Button("Health and core", nullptr, "Restore")) pending.heal = true;
                ui.Value("Stamina core", std::to_string(state.stamina) + "%");
                if (ui.Button("Stamina and core", nullptr, "Restore")) pending.stamina = true;
                ui.Value("Dead Eye core", std::to_string(state.deadEye) + "%");
                if (ui.Button("Dead Eye core refill", nullptr, "Refill")) pending.deadEye = true;
                bool on = state.invincible;
                if (ui.Toggle("Invincibility", on)) pending.invincible = on;
                ui.Value("Bounty", Dollars(state.bounty));
                if (ui.Button("Wanted status and bounty", nullptr, "Clear")) pending.clear = true;
                ui.Value("Cash", Dollars(state.cash));
                if (ui.Button("$100", nullptr, "Add")) pending.cash = true;
                if (state.mounted && ui.Button("Horse health and cores", nullptr, "Restore")) pending.horse = true;
            }
            if (ui.Section("Weapons"))
            {
                static int selectedWeapon{};
                static const auto names = Names(weapons);
                ui.Combo("Weapon", selectedWeapon, names);
                if (ui.Button("Selected weapon", nullptr, "Give")) pending.weapon = selectedWeapon;
                if (ui.Button("30 rounds for equipped weapon", nullptr, "Add")) pending.ammo = true;
            }
        }
        else
        {
            ui.Value("Story controls", "Waiting for player control");
        }
    }

    void Init()
    {
        for (auto native = Native::first; native; native = native->next) native->Resolve();
        playerHook = safetyhook::create_inline(PlayerPedId.handler, ReadPlayer);
    }

    // DrawMenu holds the snapshot lock for the entire page.
    void Providers(bool available)
    {
        using Menu = asi_debug::Menu;
        if (!available)
        {
            Menu::SetTime({});
            Menu::SetWeather({});
            Menu::SetTeleport({});
            Menu::SetSpeed({});
            return;
        }
        Menu::SetTime({ [] { return state.hours; }, [](float h) { pending.minutes = int(h * 60) % 1440; },
            [] { return state.frozen; }, [](bool on) { pending.freeze = on; } });
        Menu::SetWeather({ Names(weatherTypes), [] { return state.weather; }, [](int i)
        {
            if (i >= 0 && i < int(std::size(weatherTypes))) pending.weather = i;
        } });
        Menu::SetTeleport({ [](Vec& v) { v = state.position; return state.movable; },
            [](const Vec& v) { pending.move = v; } });
        Menu::SetSpeed({ [] { return state.speed; }, [](float v) { pending.speed = std::min(v, 1.0f); }, 0.05f });
    }
}
#endif
