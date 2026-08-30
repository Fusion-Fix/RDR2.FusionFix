#pragma once

#include <cstdint>

// What is behind MetaDataStore slot 423 while a countdown is on screen?
//
// The timer's placeholder, entry 8 in docs/ideas.md, and the one route that
// entry proposed and could never take: "emptying that one element's text after
// the widget is parsed is enough, and with CONTENT_MODE_AUTO an empty label
// takes no space."
//
// It could not be taken because there was no handle on the parsed widget. Eight
// runs of searching memory for `countdown_timer` went into finding one, and the
// entry closed with the parsed structure listed as the remaining route and no
// way in.
//
// The handle turned up on 2026-08-30 from a different direction. The asset is in
// MetaDataStore under `core/countdown_timer` -- a spelling nobody had tried --
// at slot 423, and a store slot holds a pointer to the loaded asset. Idle it
// reads zero; with a countdown running it points at the parsed widget.
//
// So this waits for that pointer and then looks, in the one place worth looking,
// instead of across two gigabytes. What it reports:
//
//   the moment the slot loads and unloads, with the pointer
//   the first bytes of the asset, hex and text
//   where `TXT_Message` sits relative to it, if it is nearby
//   any 32-byte string record holding "Message" on its own
//
// That last one is the question. August searched all of memory for the
// placeholder and found it only inside the longer identifier -- but that search
// skipped regions over 8 MB and everything not MEM_PRIVATE, so "not in memory"
// meant less than it sounded. This looks where the asset actually is.
//
// Reads only. Nothing is written, and the slot is not touched.
//
// Compiles to nothing without RDR2FF_PROBES.
namespace widgetprobe {

void init(std::uintptr_t module_base);

}  // namespace widgetprobe
