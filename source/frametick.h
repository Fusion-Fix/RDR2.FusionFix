#pragma once

#include <cstdint>
#include <vector>

#include "mem.h"

// The one point in the game's loop that is known to run once a frame.
//
// It is the letterbox update -- the function that recomputes the bar state --
// and it has been hooked since the side bars needed the target aspect set
// before the height was computed from it. The frame timing rides on it too.
//
// That hook used to live inside bars::init_side_bars, which meant everything
// riding on it inherited that function's preconditions: the field-of-view hook
// had to have come up, the mode had to be Corrected, and the drawing signature
// had to match. For the side bars that is exactly right -- without them there is
// nothing to set an aspect for. For a frame rate limiter it is a hidden
// dependency that would make the setting quietly do nothing.
//
// So the hook lives here and anyone who wants a frame registers for one.
//
// Callbacks run in registration order and then the game's own function runs.
// They run on the game's thread, inside its update, so they are subject to the
// rule the whole project follows: no file I/O, nothing that can block for long
// -- with exactly one deliberate exception, which is the limiter, whose entire
// job is to block.
namespace frametick {

using Callback = void (*)();

// Registration is independent of installation: register before or after init,
// the dispatch reads the list as it stands.
void on_frame(Callback callback);

// Needs the executable sections, so it can only run once the code is decrypted
// -- the same precondition every signature here has.
bool init(const std::vector<mem::NamedRegion>& sections);

[[nodiscard]] bool installed();

}  // namespace frametick
