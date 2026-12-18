#pragma once
#include <asi_settings/asi_settings.hpp>

// The fix's settings: the description and texts embedded by resources/Settings.rc, values from the .cfg next to the
// plugin (written in full on first start). Values stay valid; menus and editors update them while the game runs.
inline asi_settings::Plugin& FixSettings()
{
    static asi_settings::Plugin plugin;
    static bool loaded = plugin.Load();
    (void)loaded;
    return plugin;
}
