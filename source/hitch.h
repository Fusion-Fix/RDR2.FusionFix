#pragma once

// Turns "it stutters sometimes" into a measurement.
//
// The memory watcher showed what the stutter is *not*: neither RAM nor VRAM ever
// falls, in a session with stutters the player could name to the minute. What it
// showed instead was VRAM climbing hard while riding into town and flattening
// out when riding away -- streaming under pressure rather than anything being
// dumped.
//
// That correlation came out of summaries thirty seconds apart, which is far too
// coarse to claim it. This measures the frames themselves: how long each one
// took, how many were slow, and when.
//
// Driven from the letterbox update, which the game calls once a frame, so
// nothing new has to be hooked.
namespace hitch {

// Called once per frame.
void tick();

void init();

}  // namespace hitch
