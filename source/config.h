#pragma once

#include <windows.h>

#include <filesystem>

// Settings read from RDR2.FusionFix.ini.
//
// The scope differs per setting, and the file says so for each one.
// ExpandCutscenesSideways is consulted only above framing::kUltrawideThreshold;
// RemoveAllBlackBars applies to every resolution. That was worth stating in
// three places, because until the second setting arrived "this file is for wide
// displays only" was true of the whole file and read like a guarantee.
//
// A missing or malformed file is still harmless: the defaults are the
// conservative behaviour in both cases.
namespace config {

struct Settings {
    // Behaviour for aspect ratios wider than 21:9.
    //
    // false (the recommended default): black bars on the left and right, the
    // intended composition kept intact.
    //
    // true: expand the cutscene sideways instead, which shows scene the shot was
    // never framed to include.
    bool expand_cutscenes_sideways = false;

    // Diagnostic: walk the boot UI flow once and write it to the log.
    //
    // Reads only, and calls into the game to do it. Not something to have on
    // while playing, and off unless the ini says otherwise.
    bool skip_main_menu = false;
    bool dump_boot_flow = false;

    // Diagnostic: turn the data-file redirects off.
    //
    // True is the shipped behaviour and the only one anybody should play with;
    // this exists so a session can be recorded without them, to see what the
    // streaming table looks like when the patch archive wins. It is the one
    // setting here that switches a *fix* off rather than on, which is why it
    // says so in the log every time it is false.
    bool datafile_redirects = true;

    // FpsLimit, in the [FRAMELIMIT] section: frames per second, or 0 for no cap,
    // which is the default. Named after GTAIV.EFLC.FusionFix's key of the same
    // name, since a user coming from that one should not have to learn a second
    // vocabulary for the same setting.
    //
    // Not a boolean, and the first setting here that is not. Anything outside
    // 20..1000 is refused rather than clamped: a number that far out is a typo,
    // and honouring half of a typo hides it.
    int fps_limit = 0;

    // HeapSizeMB, in the [MEMORY] section: the size of the game's main heap, or
    // 0 to leave the game's own 692 MiB alone, which is the default.
    //
    // Off by default on purpose and not out of timidity. On GTA V exhausting
    // this heap crashes; on RDR2 it appears to shift spawn priorities instead,
    // so raising it may change what the world puts in front of you rather than
    // only preventing a crash. That wants measuring, and until it has been
    // measured the honest default is the game's own value.
    int heap_size_mb = 0;

    // Skip the legal screen on startup.
    //
    // Redirects one link in the boot UI flow, in memory, the way the .ymt mods
    // do it on disk. No game file is touched.
    bool skip_intro = false;
};

// Looks next to the plugin first, because that is where people expect a mod's
// ini to be, and falls back to the log directory, which the game process can
// certainly read. A missing file is not an error: the defaults are the
// recommended settings.
//
// Logs the path it used, every setting it understood, and every line it did not.
// After the fov.txt episode -- where a file appeared to exist, was looked for in
// the right place, and still could not be found because it had been written into
// a sandbox -- nothing here is assumed to work silently.
Settings load(HMODULE self);

[[nodiscard]] const Settings& current();

}  // namespace config
