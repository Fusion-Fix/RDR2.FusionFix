#pragma once

// Writes down what Windows offers the game as an audio device, once at startup.
//
// rschi's report is the whole reason this is worth doing and the whole reason it
// can be this small: the crackling is decided per session. It is either there
// from the menu onwards or absent for the entire run, and it never appears or
// stops in between. Something negotiated once at startup differs between runs --
// a device, a mix format, a buffer period. Nothing load-dependent behaves that
// way, and the menu rules out the frame hitches as well, since there is no load
// there to hitch on.
//
// So this asks Windows rather than the game: which endpoint is default, what
// format it runs at, and what periods it will grant. Two sessions with a note on
// whether they crackled are then a comparison rather than an impression, and if
// the numbers differ the cause is found without a single hook.
//
// Passive. No hooks, nothing patched, four lines in the log. It ships because
// the comparison collects itself during ordinary play, and it should come out
// again once the question is answered.
namespace audioinfo {

void init();

}  // namespace audioinfo
