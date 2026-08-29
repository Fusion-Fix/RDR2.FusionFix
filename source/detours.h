#pragma once

#include <cstdint>

// Which of the game's own functions has somebody redirected, and to where.
//
// Asked because of a narrow question -- what does Lenny's Mod Loader hook to
// serve a file from disk -- and answered without reading its code. A detour is
// a jump written over the first bytes of a function, so the game's own exception
// table names every candidate and the jump target names the culprit. Both facts
// belong to RDR2 rather than to whoever installed the hook.
//
// That distinction is the whole reason this exists in this form. LML's licence
// forbids reverse engineering it, and this does not: it observes a running
// process, reports addresses in RDR2.exe, and never looks inside anyone else's
// module. What comes out is "the loader redirects these Rockstar functions",
// which is the same kind of fact as "the letterbox weight lives at this offset".
//
// It also catches our own hooks, and says so. A tool that quietly excluded its
// author's work would be worth less, not more.
//
// Compiles to nothing without RDR2FF_PROBES. Reads only.
namespace detours {

// Scans on its own thread, more than once.
//
// The first version ran straight from init, which would have measured the
// process before anyone else had finished hooking it -- the same
// too-early mistake that cost three runs elsewhere this week. Hooks are
// installed at load, and some only when the thing they hook is first used.
void init(std::uintptr_t module_base);

}  // namespace detours
