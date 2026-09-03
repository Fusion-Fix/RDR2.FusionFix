[![Build](https://github.com/Fusion-Fix/RDR2.FusionFix/actions/workflows/msvc.yml/badge.svg)](https://github.com/Fusion-Fix/RDR2.FusionFix/actions)

<p align="center">
  <a href="https://github.com/Fusion-Fix/RDR2.FusionFix" target="_blank">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.png">
      <img width="600" src="docs/logo.png" alt="fusionFIX for Red Dead Redemption II">
    </picture>
  </a>
  <br />
  <a href="https://patreon.fusionfix.io/" target="_blank">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="https://fusionlegacyinitiative.com/sponsors-progress/sponsors-progress.svg">
      <img width="100%" src="https://fusionlegacyinitiative.com/sponsors-progress/sponsors-progress-light-flat.svg" alt="Fusion Fix sponsors progress">
    </picture>
  </a>
  <br /><br />
  <a href="https://github.com/sponsors/ThirteenAG"><img src="https://raw.githubusercontent.com/ThirteenAG/thirteenag.github.io/refs/heads/master/img/buttons/github.svg" width="250"></a>
  <a href="https://ko-fi.com/thirteenag"><img src="https://raw.githubusercontent.com/ThirteenAG/thirteenag.github.io/refs/heads/master/img/buttons/kofi.svg" width="250"></a>
  <a href="https://paypal.me/SergeyP13"><img src="https://raw.githubusercontent.com/ThirteenAG/thirteenag.github.io/refs/heads/master/img/buttons/paypal.svg" width="250"></a>
  <a href="https://www.patreon.com/ThirteenAG"><img src="https://raw.githubusercontent.com/ThirteenAG/thirteenag.github.io/refs/heads/master/img/buttons/patreon.svg" width="250"></a>
  <a href="https://boosty.to/thirteenag"><img src="https://raw.githubusercontent.com/ThirteenAG/thirteenag.github.io/refs/heads/master/img/buttons/boosty.svg" width="250"></a>
  <br /><br />
  <a href="https://discord.gg/2ckFCS572Z" target="_blank"><img width="200" src="https://raw.githubusercontent.com/ThirteenAG/GTAIV.EFLC.FusionFix/refs/heads/master/installer/discord.svg"></a>
  &nbsp;&nbsp;&nbsp;
  <a href="https://t.me/fusionfix" target="_blank"><img width="200" src="https://raw.githubusercontent.com/ThirteenAG/GTAIV.EFLC.FusionFix/refs/heads/master/installer/telegram.svg"></a>
  &nbsp;&nbsp;&nbsp;
  <a href="https://www.youtube.com/@FusionFix10" target="_blank"><img width="200" src="https://raw.githubusercontent.com/ThirteenAG/GTAIV.EFLC.FusionFix/refs/heads/master/installer/youtube.svg"></a>
  &nbsp;&nbsp;&nbsp;
  <a href="https://x.com/fusionfix10" target="_blank"><img width="200" src="https://raw.githubusercontent.com/ThirteenAG/GTAIV.EFLC.FusionFix/refs/heads/master/installer/x.svg"></a>
</p>

Fixes for Red Dead Redemption 2, applied at runtime. No game files are modified.
Also available for [GTA IV: The Complete Edition](https://github.com/ThirteenAG/GTAIV.EFLC.FusionFix#readme)
and [Max Payne 3](https://github.com/ThirteenAG/MaxPayne3.FusionFix#readme).

Ultrawide support is the bulk of it today; the list below is meant to grow.

## Installation:

> [!NOTE]
> Install Red Dead Redemption 2 (tested with v1.0.1491.50)
>
> **Download**: [RDR2.FusionFix](https://github.com/Fusion-Fix/RDR2.FusionFix/releases/latest/download/RDR2.FusionFix.zip)
>
> Unpack content of the archive to your **Red Dead Redemption 2** root directory.

> [!WARNING]
> Non-Windows users (Proton/Wine) need to perform a [DLL override](https://cookieplmonster.github.io/setup-instructions/#proton-wine).

> [!IMPORTANT]
> This fix was tested only with latest official update and latest [ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/latest/download/Ultimate-ASI-Loader.zip) (included in the archive).

---

## What it fixes

### Ultrawide support

Cutscenes lose their black bars and keep the framing they were shot with. On a
16:9 display nothing here is touched — the bars there are the game as intended.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/comparison-dark.svg">
  <img src="docs/comparison-light.svg" alt="Three 21:9 frames: the game as shipped with bars, a bar-removal-only mod showing extra scene, and this fix showing the original framing across the full screen">
</picture>

Other bar removers stop at the bars, which leaves the camera where it was and
simply shows more of the scene than the shot was composed for. This one narrows
the field of view by exactly the amount that makes the full screen show what the
boxed-in window used to, so the composition stays the one the shot was built
around.

<details>
<summary><b>Black bars in cutscenes</b> — removed, with the original framing kept</summary>

On ultrawide the game boxes cutscenes in on all four sides. At 3440x1440 that is
440 px of side bar and 175 px of top bar, leaving 2560x1090 of the screen in use.

Removing the bars alone would reveal the rest of the frame, which the game
renders but never composed for: the horizontal field of view jumps from 72.7° to
89.4°. Instead the vertical field of view is narrowed by exactly the amount that
makes the full screen show what the boxed-in window used to.

The correction blends in and out with the game's own bar animation, so the
transition follows the bars rather than snapping.
[The derivation and the runtime chain](docs/how-it-works.md)
</details>

<details>
<summary><b>Bars in the pause menu, shops and photo mode</b> — removed</summary>

RDR2 has two separate bar systems, and this is the second one. It ignores
everything that switches the first one off, which is why other fixes reach it
only by disabling the function outright.
[How it was found](docs/how-it-works.md)
</details>

<details>
<summary><b>Bars after the intro video</b> — removed</summary>

The scene following the intro video switches its bars on without any animation,
and every part of the normal letterbox measures innocent there. It turned out to
be the same second system as the menus. [The trail](docs/how-it-works.md)
</details>

<details>
<summary><b>Smearing at the screen edges</b> — fixed</summary>

The intro video and the full-screen photographic overlays are 16:9 images. Once
the bars are gone, the sampler runs out of image and repeats the edge pixels
across the rest of the screen. They are scaled to cover the width instead,
keeping their proportions. [Why cover and not stretch](docs/how-it-works.md)
</details>

<details>
<summary><b>Jumps and flashes at transitions</b> — mostly fixed</summary>

The picture used to hop for a frame as cutscenes began and ended, because the
plugin recognised its own corrections by value and the game hands them back
slightly changed. It now recognises them by where they came from, which is exact.

A single frame can still go uncorrected at a camera cut, most visible when two
shots differ a lot in field of view. [Five attempts, and what finally
worked](docs/how-it-works.md)
</details>

<details>
<summary><b>The cinematic camera</b> — corrected, including the cut into the shot</summary>

The manual cinematic camera in free roam is corrected like any cutscene camera,
and reaches its corrected field of view on the frame it appears rather than one
frame later.
</details>

<details>
<summary><b>32:9 and wider</b> — the composition is kept, and you choose what happens to the rest</summary>

21:9 is almost exactly the 2.35:1 frame cutscenes are composed for, so the
corrected picture fills the screen. 32:9 is wider than the composition itself.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/comparison-32-9-dark.svg">
  <img src="docs/comparison-32-9-light.svg" alt="Three 32:9 frames: the game as shipped with bars on all four sides, the same shot framed by side bars, and the same shot expanded to both edges">
</picture>

```ini
[ULTRAWIDE]
ExpandCutscenesSideways = 0
```

`0` covers the extra width with black bars: you see the shot as it was framed.
`1` shows what is there instead, which is more scene than anyone composed. Copy
`RDR2.FusionFix.ini` next to the plugin to change it; without the
file you get `0`.
</details>

### Startup screens

<details>
<summary><b>Startup logos and the legal screen</b> — skippable, without touching a game file</summary>

```ini
[MAIN]
SkipIntro = 1
```

The Rockstar logo and the legal notice are skipped and the game boots straight
to the menu. Off by default.

Only on game version 1.0.1491.50. On any other build the option does nothing.
[How it works](docs/research/README.md)
</details>

<details>
<summary><b>The main menu</b> — skippable too, straight into the story</summary>

```ini
[MAIN]
SkipMainMenu = 1
```

The game goes to the story without waiting at the menu. The menu is visible for
a moment on the way through, the way it would be if someone confirmed it for
you. Off by default.

Only on game version 1.0.1491.50.

**One limitation, and it is not small.** With this on, going back to the main
menu from inside the game skips it again -- there is no way back to it until the
game is restarted. The setting rewires one step of the startup flow, and the game
keeps that step for the rest of the session. Turn it off if you use the main menu
during play.

</details>

### Performance

<details>
<summary><b>Frame rate limit</b> — capped from inside the game's own loop</summary>

```ini
[FRAMELIMIT]
FpsLimit = 60
```

`0`, the default, leaves the frame rate alone. Any value from 20 to 1000 caps it.
Anything outside that range is refused and written to the log rather than
silently rounded into range.

The cap is applied once per frame from inside the game, not from outside it, so
it paces the game's own loop instead of competing with it. A frame that runs a
little long is paid back by the next one, which is what keeps a cap of 60 at 60
rather than letting it drift down.

Not tied to a game version.
</details>

<details>
<summary><b>Crashes with everything turned up</b> — the main heap can be raised</summary>

```ini
[MEMORY]
HeapSizeMB = 1400
```

The game gives its main heap 692 MiB and does not expose that anywhere. Raising
it is the fix behind `HeapAdjusterRDR2`, and it is one number: the plugin finds
the instruction that carries the size and writes a larger one before the game
reads it.

`0`, the default, leaves the game's own value alone — and that default is
deliberate. On GTA V running this heap out crashes; on Red Dead Redemption 2 it
appears to shift spawn priorities instead, so a bigger heap may change what the
world puts in front of you and not only what it survives. Nobody has measured
that properly, so it is opt-in until somebody has.

The plugin refuses to write unless everything matches: the instruction found
exactly once, the size still the untouched 692 MiB, and the request between 692
and 4096. If another mod already changed it, or the game is a build this was not
made for, it writes nothing and says so in the log. What it wrote is read back
twice — once immediately, once when the game is running.

Only on game version 1.0.1491.50.
</details>

<details>
<summary><b>The countdown timer says "Message"</b> — the placeholder is gone</summary>

Five Finger Fillet and any other timed activity draws the word `Message` above
the clock. It is not a message: it is the placeholder a designer left in the
widget, and a Blood Money update added the label that shows it. The clock itself
is fine in both versions.

The plugin supplies a corrected copy of the widget from an `update` folder beside
the game, in an archive it builds and the game mounts. One text value in the file
is emptied and nothing else changes -- the label and both its bindings stay, so
content that does supply a message still gets one.

Delete `update\core\countdown_timer.ymt` to turn it off. An empty folder does
nothing at all.

Two limits worth knowing. It takes effect about forty-five seconds after the game
starts, because the widget can only be redirected while nothing is using it -- a
countdown inside that window still shows the placeholder. And if a file called
`appdata0.rpf` exists beside the game, the plugin leaves the whole thing alone
rather than answer for a path the game already has; the log says so when it
happens.

Only on game version 1.0.1491.50.
[How it was found](docs/research/README.md)
</details>

### Animations

<details>
<summary><b>Sacks behave strangely while being carried</b> — the original animation is restored</summary>

Carrying a sack during camp chores or at Beecher's Hope looks wrong: the sack
jumps between standing still and moving. The game shipped a working animation and
a later content pack replaced it with one that does not.

Nothing is removed and no file is touched. The pack still loads its archive -- it
is simply pointed at the copy the base game already has, so the original
animation is the one that plays.

No setting. A broken animation is a defect, not a preference.

Only on game version 1.0.1491.50.
[How it was found](docs/research/README.md)
</details>

<details>
<summary><b>Micah's hair looks wrong in cutscenes</b> — the pre-patch version is restored</summary>

In the cutscenes Micah appears in, his hair does not look the way it did at
release. A patch pack replaced the cloth assets for this character, and the
replacements are what the game loads now. All four of them are put back, since
the pack replaced them as a set.

This one could not be fixed the way the sack was. There is no base copy of that
patch archive to point at -- thirteen copies of it exist and every one belongs to
a content pack -- so instead the four assets are pointed back at the base
archive that still holds them, by name, once the game has finished loading and
while nothing is using them. Nothing is removed, no file is touched, and if a
future patch moves these files somewhere else the plugin notices and leaves them
alone rather than guessing.

No setting. A broken asset is a defect, not a preference.

Only on game version 1.0.1491.50.
[How it was found](docs/research/README.md)
</details>

### Input

<details>
<summary><b>Typing lags everywhere while the game is running</b> — fixed</summary>

Alt-tab out of Red Dead Redemption 2 and every keystroke in every other
application arrives late. It is not the game that is slow; it is the whole
machine.

The game installs a keyboard hook that Windows answers system-wide, and it
never takes it back. Anything running in the background gets throttled, so every
keypress everywhere waits for the game to reply. The advice you will find online
— run the benchmark once — does not remove the hook and does not help.

The plugin declines that hook. Nothing else about the game's input changes.

No setting: input lag across the whole system is a defect. This one is not tied
to a game version either.
</details>

## Known limits

A single frame can go uncorrected at a camera cut, most visible when the two
shots differ a lot in field of view.
[What was ruled out, and what is left](docs/how-it-works.md)

**SkipIntro** is tied to game version 1.0.1491.50 and switches itself off on any
other build. Everything else finds its own way in and is not version-bound.

## For the curious

- [How it works](docs/how-it-works.md) — the runtime chain, and every approach
  that failed on the way there
- [Measurements](docs/measurements.md) — the numbers taken out of the running
  game
- [Packing](docs/packing.md) — RDR2.exe is Arxan-packed, so none of this can be
  found in the file on disk
- [Testing](docs/testing.md) — where other bar removers are reported to break,
  and what has been checked here

The plugin writes a log to `%LOCALAPPDATA%\RDR2.FusionFix\`, which
is the first thing to look at if something behaves oddly.

## Building

MSVC, x64. MinHook is the only dependency and premake clones it for you.

```powershell
premake5 vs2026 --with-version=0.6.2
msbuild -m build\RDR2.FusionFix.slnx /property:Configuration=Release /property:Platform=x64
bin\Release\scanner_test.exe
```

`scanner_test` checks the pattern scanner, the framing maths and the image
dumper against known values — 74 assertions, no framework, no game needed. It
is worth running: several of the numbers in [docs/](docs/measurements.md) are
pinned by it.

## How this was built

The code was written by Claude, using the Opus 5 model, from reverse engineering
done together with the maintainer, who directed the work and tested every build
in the running game.

The standard is the same either way: nothing ships on a hunch. Every fix was
measured in the game before and after, and several plausible ones were reverted
because the measurement said they did not help. Those are written up in
[docs/](docs/how-it-works.md) beside the ones that worked, along with the known
limits — so the reasoning can be checked rather than taken on trust.

## Credits

Logo by **Ash_735**.

The two signatures used to locate the letterbox state were lifted from
`RDR2NoBlackBars.asi`, which carries them as plaintext strings in its binary.

## License

GPL-3.0, see [license](license).
