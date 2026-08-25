#pragma once

// Blanks the countdown widget's design-time placeholder.
//
// `core/countdown_timer.ymt` gained a message field in a patch. Its text is
// bound to `timerMessageString`, and when that yields nothing the widget keeps
// what the file authored -- the literal word "Message" -- and draws it over the
// timer.
//
// Three searches for that literal failed because all three looked in the same
// place: a window from the loaded asset, a bigger window, and absolute pointers
// out of it. It is not there. It sits in a private allocation of its own, in a
// block that still reads like the source file, element and value names intact.
//
// So this sweeps the address space for it, anchored on the one string in that
// block that is unambiguous. `Message` alone occurs at least five times in the
// process; `timerMessageString` occurs where this widget's binding is.
//
// Compiles to nothing without RDR2FF_PROBES -- the write is a single byte and
// every step of the search is bounded, but nobody has yet watched it change
// anything on screen.
namespace timermessage {

void init();

// Ask for a pass now. The store probe calls this the moment the countdown
// widget goes resident, which is the only moment that lands before it is drawn.
void sweep_now();

}  // namespace timermessage
