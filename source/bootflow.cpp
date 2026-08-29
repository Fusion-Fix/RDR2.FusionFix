#include "bootflow.h"

#include <windows.h>

#include <MinHook.h>

#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mem.h"

namespace bootflow {
namespace {

// The path parser, at module +0x2C7F9A8.
//
// It takes a target path as a string, splits it on '.', hashes each segment and
// writes the hashes into the caller's array. Everything the flow does with a
// link goes through here, which makes it the one place where a destination can
// be changed without touching data.
//
// A hard offset, which this project otherwise avoids for good reason: RDR2 gets
// updates and the code is Arxan-packed, so an address is a promise about one
// build. The version is checked below and the hook stays out if it does not
// match. A signature would be better and needs the bytes from a second build
// before it can be written honestly.
constexpr std::uintptr_t kParsePath = 0x2C7F9A8;
constexpr const char* kKnownVersion = "1.0.1491.50";

using ParsePathFn = void (*)(void*, const char*);
ParsePathFn g_original = nullptr;

std::atomic<bool> g_log_paths{false};

// What the boot is told instead of what the file says.
//
// Three steps up, not two. The running flow has a sign_in_flow_activity_sentinel
// that boot_launcher_flow.ymt does not, so a path counted from the file lands
// one level short and resolves to nothing -- which shows as a black screen with
// a cursor rather than as an error.
//
// The first entry is the account picker's link to the stinger and it does the
// work: catching it skips the logo video and the legal screen together, landing
// where the legal screen would have gone anyway. The second is the stinger's
// own to_legal, kept for a boot that reaches the video another way.
struct Substitution {
    const char* from;
    const char* to;

    // Fire only the first time this path is seen.
    bool once = false;
};

constexpr Substitution kIntroSubstitutions[] = {
    {"^.^.legal_screen_activity_sentinel.stinger",
     "^.^.^.profile_flow_activity_sentinel.wait_for_profile"},
    {"^.legal_screen", "^.^.^.profile_flow_activity_sentinel.wait_for_profile"},
};

// Straight past the main menu into the story.
//
// The flow logged on 2026-08-23 reaches the menu as `landing_page_mp_or_sp`,
// dresses it with `landing_camera_fader.landing_main.landing_filter`, settles on
// `sp_menu`, and a click on Story parses `launch_sp`.
//
// `landing_page_mp_or_sp` -> `launch_sp` was the first attempt and it black
// screened: the substitution fired and the log ends there, so the name does not
// resolve from that node. A bare name means "relative to wherever the flow is
// standing", and between those two the flow moves -- up two levels and down
// four into `landing_camera_fader`, two more into `set_feedback_context`, then
// one into `sp_menu`.
//
// `sp_menu` -> `launch_sp` black screened too, but differently: the menu's tab
// bar drew and the rest stayed empty, so the landing page had run and only the
// transition out of it failed. That is what finally pinned the path semantics
// down.
//
// A bare name is a *child* of the current node, not a sibling. In the run that
// worked, `sp_menu` was followed and `launch_sp` was parsed afterwards -- from
// inside `sp_menu`. Seen from the node that asks for `sp_menu`, the target is
// therefore one level further down. The dotted paths agree: `^.^.x.y.z.w` goes
// up two and down four, `set_feedback_context.from_...` goes down two.
// Once, and only on the way in.
//
// rschi, 2026-08-28: leaving a game back to the main menu skipped it again, so
// there was no way back to the menu at all. The substitution fired every time
// `sp_menu` was parsed, and the boot flow parses it whenever the menu is
// entered -- not only at startup.
//
// "Skip the main menu" means the one at startup. Returning to it is a thing the
// player asked for, and a fix that overrides a deliberate action is not a fix.
// Rewire a node the way back never visits.
//
// The one-shot was the wrong fix for the right complaint, and the boot-flow log
// of 2026-08-29 says why. Leaving a game parses five paths --
//
//     exitgame, exitgame_event, camera_fade_out_to_exit, exit_to_game,
//     input_context_switch.can_access_sp_check
//
// -- and then nothing at all. `sp_menu` is never resolved a second time, so the
// substitution never had a chance to fire twice and declining to repeat it
// changed nothing. What happens instead is that the game keeps the transition it
// was given: parsed once, the edge points at `launch_sp` from then on, and the
// menu is skipped forever after by a graph this plugin rewired.
//
// So the substitution moves to the node before it. At startup the flow runs
//
//     ^.can_access_sp_check
//     landing_page_mp_or_sp
//     ^.^.landing_camera_fader.landing_main.landing_filter.priority_feed_decision_sp
//     set_feedback_context.from_priority_feed_decision_sp_can_access_sp
//     sp_menu
//
// and on the way back only the first of those appears. Rewiring the
// second-to-last therefore edits an edge that exists solely on the startup path,
// and `sp_menu` keeps pointing where the game meant it to.
//
// This is an experiment and may black-screen, which is how the first two
// attempts at this setting failed in August -- a bare name is a *child* of the
// current node, so a target that resolves from one node need not resolve from
// its neighbour. If it does, `SkipMainMenu = 0` restores everything and the next
// candidate is `landing_page_mp_or_sp`.
constexpr Substitution kMenuSubstitutions[] = {
    {"set_feedback_context.from_priority_feed_decision_sp_can_access_sp",
     "set_feedback_context.from_priority_feed_decision_sp_can_access_sp.sp_menu.launch_sp", true},
};

// What is actually active, assembled from the settings.
std::vector<Substitution> g_substitutions;

// Which one-shot substitutions have already fired.
std::atomic<unsigned> g_fired{0};

bool already_fired(std::size_t index) {
    return (g_fired.load(std::memory_order_relaxed) & (1u << index)) != 0;
}

void mark_fired(std::size_t index) {
    g_fired.fetch_or(1u << index, std::memory_order_relaxed);
}

void parse_detour(void* out, const char* path) {
    if (path != nullptr) {
        __try {
            {
                for (std::size_t i = 0; i < g_substitutions.size() && i < 32; ++i) {
                    const auto& s = g_substitutions[i];
                    if (std::strcmp(path, s.from) != 0) {
                        continue;
                    }
                    if (s.once && already_fired(i)) {
                        logger::info("intro: \"{}\" seen again -- leaving it alone", s.from);
                        break;
                    }
                    if (s.once) {
                        mark_fired(i);
                    }
                    logger::info("intro: \"{}\" -> \"{}\"", s.from, s.to);
                    g_original(out, s.to);
                    return;
                }
            }
            if (g_log_paths.load(std::memory_order_relaxed)) {
                logger::info("intro:   parse \"{}\"", path);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_original(out, path);
}

}  // namespace

void init(std::uintptr_t module_base, bool skip_intro, bool skip_main_menu, bool log_paths) {
    g_substitutions.clear();
    if (skip_intro) {
        g_substitutions.insert(g_substitutions.end(), std::begin(kIntroSubstitutions),
                               std::end(kIntroSubstitutions));
    }
    if (skip_main_menu) {
        g_substitutions.insert(g_substitutions.end(), std::begin(kMenuSubstitutions),
                               std::end(kMenuSubstitutions));
    }
    g_log_paths.store(log_paths, std::memory_order_relaxed);
    if (g_substitutions.empty() && !log_paths) {
        return;
    }

    const std::string version = mem::main_module_version();
    if (version != kKnownVersion) {
        logger::info("intro: RDR2.exe is {} and the path parser's address is only known for {}"
                     " -- not hooking",
                     version.empty() ? "<unknown>" : version, kKnownVersion);
        return;
    }

    auto* target = reinterpret_cast<void*>(module_base + kParsePath);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&parse_detour),
                      reinterpret_cast<void**>(&g_original)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("intro: hooking the path parser failed");
        return;
    }
    logger::info("intro: path parser hooked, {} substitution(s){}", g_substitutions.size(),
                 log_paths ? ", logging every path" : "");
    for (const Substitution& s : g_substitutions) {
        logger::info("intro:   \"{}\" -> \"{}\"", s.from, s.to);
    }
}

}  // namespace bootflow
