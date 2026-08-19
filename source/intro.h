#pragma once

// Skipping the startup logo videos.
//
// RDR2 plays them through Bink 2 (bink2w64.dll, the files in movies_0.rpf), and
// that is a plain DLL with stable exports -- no Arxan, no signature scan, no
// retry loop. Everything here hangs off GetProcAddress.
//
// The mod people point at for this replaces two .ymt files and a startup.meta,
// which disables Red Dead Online and is reported to soft-lock. Nothing here
// touches a game file.
namespace intro {

// Hooks the Bink entry points. Safe to call before bink2w64.dll is loaded: it
// says so and does nothing, and the worker loop can call it again.
//
// Returns true once the hooks are in place.
bool init(bool enabled);

// Whether the hooks are installed.
[[nodiscard]] bool ready();

// Turns the skip on or off. Off is the default, including when the ini is
// missing: this ships as opt-in until it has been measured in a real startup.
void set_skip(bool on);

}  // namespace intro
