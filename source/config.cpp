#include "config.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <string>
#include <string_view>

#include "log.h"

namespace config {
namespace {

constexpr const wchar_t* kFileName = L"RDR2.FusionFix.ini";

Settings g_settings;

std::string trim(std::string_view text) {
    const auto not_space = [](unsigned char c) { return std::isspace(c) == 0; };
    auto begin = std::find_if(text.begin(), text.end(), not_space);
    auto end = std::find_if(text.rbegin(), text.rend(), not_space).base();
    return begin < end ? std::string(begin, end) : std::string();
}

std::string lowered(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Accepts what people actually write, not just what a parser would prefer.
bool parse_bool(std::string_view value, bool& out) {
    const std::string v = lowered(trim(value));
    if (v == "true" || v == "1" || v == "yes" || v == "on") {
        out = true;
        return true;
    }
    if (v == "false" || v == "0" || v == "no" || v == "off") {
        out = false;
        return true;
    }
    return false;
}

// Whole numbers only, and the whole string has to be one.
//
// `std::stoi` would read "60fps" as 60 and throw on "sixty", which is two
// different kinds of wrong for a file people edit by hand -- and it throws, in a
// plugin that otherwise never does. from_chars neither throws nor stops early
// without saying so, so a typo is reported rather than half-honoured.
bool parse_int(std::string_view value, int& out) {
    const std::string v = trim(value);
    if (v.empty()) {
        return false;
    }
    int parsed = 0;
    const auto* first = v.data();
    const auto* last = v.data() + v.size();
    const auto [stopped, error] = std::from_chars(first, last, parsed);
    if (error != std::errc{} || stopped != last) {
        return false;
    }
    out = parsed;
    return true;
}

std::filesystem::path next_to_plugin(HMODULE self) {
    wchar_t path[MAX_PATH]{};
    if (GetModuleFileNameW(self, path, MAX_PATH) == 0) {
        return {};
    }
    std::filesystem::path result(path);
    result.replace_filename(kFileName);
    return result;
}

std::filesystem::path next_to_log() {
    std::filesystem::path result = logger::path();
    if (result.empty()) {
        return {};
    }
    result.replace_filename(kFileName);
    return result;
}

bool read_from(const std::filesystem::path& file, Settings& settings) {
    std::ifstream input(file);
    if (!input) {
        return false;
    }

    logger::info("config: reading {}", file.string());

    std::string line;
    int line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;

        // Comments and section headers.
        //
        // `//` as well as `;` and `#`, because that is what the FusionFix inis
        // use and someone editing one of ours will have seen those first.
        auto comment = line.find_first_of(";#");
        if (const auto slashes = line.find("//");
            slashes != std::string::npos && (comment == std::string::npos || slashes < comment)) {
            comment = slashes;
        }
        if (comment != std::string::npos) {
            line.erase(comment);
        }
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed.front() == '[') {
            continue;
        }

        const auto equals = trimmed.find('=');
        if (equals == std::string::npos) {
            logger::info("config:   line {}: no '=', ignored: {}", line_number, trimmed);
            continue;
        }

        const std::string key = lowered(trim(std::string_view(trimmed).substr(0, equals)));
        const std::string value = trim(std::string_view(trimmed).substr(equals + 1));

        if (key == "expandcutscenessideways") {
            bool parsed = false;
            if (parse_bool(value, parsed)) {
                settings.expand_cutscenes_sideways = parsed;
                logger::info("config:   ExpandCutscenesSideways = {}", parsed ? "true" : "false");
            } else {
                logger::info("config:   line {}: '{}' is not true or false, keeping the default",
                             line_number, value);
            }
        } else if (key == "skipintro") {
            bool parsed = false;
            if (parse_bool(value, parsed)) {
                settings.skip_intro = parsed;
                logger::info("config:   SkipIntro = {}", parsed ? "true" : "false");
            }
        } else if (key == "fpslimit" || key == "frameratelimit") {
            // The second spelling was the key's name for one afternoon before
            // the ini was brought in line with GTAIV.EFLC.FusionFix. It is
            // honoured and says so, rather than being silently ignored by a file
            // that looks like it should work.
            int parsed = 0;
            if (parse_int(value, parsed)) {
                settings.fps_limit = parsed;
                logger::info("config:   FpsLimit = {}{}", parsed,
                             parsed == 0 ? " (uncapped)" : "");
                if (key == "frameratelimit") {
                    logger::info("config:     read from FrameRateLimit -- the key is called"
                                 " FpsLimit now, under [FRAMELIMIT]");
                }
            } else {
                logger::info("config:   line {}: '{}' is not a whole number, leaving the frame",
                             line_number, value);
                logger::info("config:     rate uncapped");
            }
        } else if (key == "heapsizemb") {
            int parsed = 0;
            if (parse_int(value, parsed)) {
                settings.heap_size_mb = parsed;
                logger::info("config:   HeapSizeMB = {}{}", parsed,
                             parsed == 0 ? " (the game's own 692 MiB)" : "");
            } else {
                logger::info("config:   line {}: '{}' is not a whole number, leaving the heap",
                             line_number, value);
                logger::info("config:     at the game's own size");
            }
        } else if (key == "skipmainmenu") {
            bool parsed = false;
            if (parse_bool(value, parsed)) {
                settings.skip_main_menu = parsed;
                logger::info("config:   SkipMainMenu = {}", parsed ? "true" : "false");
            }
        } else if (key == "datafileredirects") {
            bool parsed = false;
            if (parse_bool(value, parsed)) {
                settings.datafile_redirects = parsed;
                logger::info("config:   DataFileRedirects = {}{}", parsed ? "true" : "false",
                             parsed ? "" : "   <-- a fix is switched OFF");
            }
        } else if (key == "dumpbootflow") {
            bool parsed = false;
            if (parse_bool(value, parsed)) {
                settings.dump_boot_flow = parsed;
                logger::info("config:   DumpBootFlow = {}", parsed ? "true" : "false");
            } else {
                logger::info("config:   line {}: '{}' is not true or false, keeping the default",
                             line_number, value);
            }
        } else {
            logger::info("config:   line {}: unknown setting '{}', ignored", line_number, key);
        }
    }
    return true;
}

}  // namespace

Settings load(HMODULE self) {
    Settings settings;  // defaults are the recommended values

    const std::filesystem::path beside_plugin = next_to_plugin(self);
    if (!beside_plugin.empty() && read_from(beside_plugin, settings)) {
        g_settings = settings;
        return settings;
    }
    if (!beside_plugin.empty()) {
        logger::info("config: no file at {}", beside_plugin.string());
    }

    const std::filesystem::path beside_log = next_to_log();
    if (!beside_log.empty() && read_from(beside_log, settings)) {
        g_settings = settings;
        return settings;
    }
    if (!beside_log.empty()) {
        logger::info("config: no file at {}", beside_log.string());
    }

    logger::info("config: no ini found -- using the recommended defaults");
    logger::info("config:   ExpandCutscenesSideways = false");
    g_settings = settings;
    return settings;
}

const Settings& current() { return g_settings; }

}  // namespace config
