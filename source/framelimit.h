#pragma once

// A frame rate cap from inside the process, the way GTAIV.EFLC.FusionFix does it.
//
// An external limiter caps frames from outside and knows nothing about what the
// game is doing. One in the process paces the game's own loop, which is the
// difference between a cap and two schedulers fighting over the same frame.
//
// It rides on frametick, so it needs no signature of its own and inherits
// nothing from the ultrawide fix. Off unless the ini asks for a rate.
//
// **What is honestly not known yet** is whether the function frametick hooks is
// the one that also presents. If it is not -- if it runs on a thread the
// presentation is decoupled from -- sleeping here produces a hitch rather than a
// cap. That is measurable rather than arguable: a clean cap means the achieved
// average sits on the target and the pacing count sits near 100%, and the
// summary below prints both. One session answers it.
namespace framelimit {

// When may the next frame begin, given that this one began at `now`?
//
// The whole of the pacing, and the only part with arithmetic worth getting
// wrong, so it is a pure function and the self-test checks it rather than a play
// session. Three cases:
//
//   early    the frame arrived before its slot -- wait, then advance by exactly
//            one period, so a cap of 60 stays at 60.000 instead of drifting down
//            by however long each wait overshot
//   late     a little over -- advance by one period anyway, so the next frame
//            gets what is left of this one's budget and the average holds
//   adrift   more than a whole period late: a loading screen, an alt-tab, a
//            breakpoint. Paying that back would mean running uncapped for as
//            long as the interruption lasted, so the schedule restarts from now
//
// `deadline` is what to wait for -- equal to `now` when there is nothing to wait
// for -- and `next` is the slot after that.
struct Schedule {
    long long deadline;
    long long next;
};

[[nodiscard]] constexpr Schedule schedule(long long now, long long next, long long period) {
    if (now < next) {
        return {next, next + period};
    }
    if (now - next > period) {
        return {now, now + period};
    }
    return {now, next + period};
}

// `fps` of 0 switches it off, which is the default. Anything outside 20..1000 is
// refused and logged rather than clamped silently: a number that far out is a
// typo, and honouring half of it would hide the typo.
void init(int fps);

// Once a frame, from frametick.
void tick();

[[nodiscard]] bool active();

}  // namespace framelimit
