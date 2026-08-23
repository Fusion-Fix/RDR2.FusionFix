# Candidates for future fixes

A FusionFix is meant to be comprehensive, and this one currently does one family
of things well. This is the list of what else could belong in it, with what is
actually known about each and what the cheapest next step is.

Nothing here is a commitment. The point of writing it down is that the cheap
experiment is usually obvious once the idea is stated, and forgotten otherwise.

## 1. SkipMainMenu

Skip the main menu as well as the startup screens, landing in story mode.

**Why it is close.** The reference mods (*Intro and Main Menu Screens Skip*,
*Main and Legal Menu Skip*) replace `boot_launcher_flow.ymt`, exactly like the
SkipIntro reference did. This plugin does not replace the file -- it hooks the
path parser and substitutes the target of a link, and the table currently holds
two entries. The main menu is another node in the same flow. If a link leads to
it, a third entry is the whole feature.

**What is missing.** The node's name. The research notes follow the flow as far
as `wait_for_profile` and stop there.

**Cheapest next step.** `bootflow.cpp` already has the instrument: the
`log_paths` mode prints every path the parser sees. One start with it on, played
through to the main menu, and the names are in the log.

**Known trap.** The reference mod's own description says the screen stays black
after the skip until Social Club finishes signing in. This project hit that
black screen twice while SkipIntro was being built. It is a known shape, not a
new mystery.

## 2. Framerate-dependent physics

Reported: some physics, cloth in particular, breaks above 30 FPS and jumps
between the rest state and the moving state.

**Why it is plausible.** RDR2 is RAGE, and both `GTAIV.EFLC.FusionFix` and
`MaxPayne3.FusionFix` carry a `frameratevigilante` module for exactly this class
of bug -- the same class name, the same core arithmetic, ported between two
games a decade apart:

```cpp
value * (CTimer::fTimeStep / (1.0f / 30.0f))
```

Three techniques live in that module, and all three fit a cloth solver:

- **Timestep scaling.** A delta tuned for 33.3 ms, rescaled to the real step.
  One hook, one multiplication. The cheap case.
- **A 30 Hz gate with interpolation.** Logic that assumes 30 Hz runs at 30 Hz,
  and the visual result is interpolated between logical steps. Built for spring
  simulations and impulse accumulators, which is what a cloth solver is.
- **Timestep flooring**, described there as preventing overshoot at high frame
  rates -- which is what "jumping between two states" sounds like.

**What does not transfer.** The patterns. Different compiler, different
architecture, and Arxan on top. GTA IV's version is 1304 lines and stands on
fifteen years of public reverse engineering: `CTimer`, `CPedIntelligence` and
`CCamFollowVehicle` are named classes there with known layouts. None of that
exists for RDR2.

**Cheapest next step, and it costs five minutes.** Cap the frame rate at 30 in
the driver or RTSS and look at the cloth. Gone at 30 and present at 60 confirms
the whole direction. Present at 30 as well kills the idea before anyone writes a
line.

## 3. DLSS and FSR

Three things are documented:

1. The DLSS DLL shipped with the game is old.
2. DLSS sharpening cannot be fully disabled -- setting it to 0 in the menu still
   leaves sharpening in the render path.
3. The official FSR 2.0 integration is less temporally stable than the community
   FSR mod on thin geometry such as power lines.

**Point 1 is not what it first looks like.** The obstacle is not that the DLL is
old, it is that the Rockstar Games Launcher **overwrites `nvngx_dlss.dll` on
every launch** with its own copy, so a user who swaps in a newer one loses it
again. That is why DLSS Swapper does not work with Rockstar Launcher titles at
all, and why the existing answers are a watcher process (`RDR2_DLSS_Replacer`)
or DLSSTweaks' DLL override pointing at a file kept outside the game folder.

Shipping a DLL stays out of scope -- this repository ships no game files. But
**redirecting the load to one the user supplies**, from a path the launcher
cannot reach, does not ship anything. That is one ini line, `DlssOverride`, and
it is squarely the kind of thing a FusionFix does.

Suggested in the FusionFix Discord by El Dorado, who says ThirteenAG has already
solved this with Ultimate ASI Loader. Nothing in UAL's sources answers to
`dlss` or `nvngx` by name, so **ask him how before building anything** -- the
mechanism exists and reinventing it would be waste.

**Points 2 and 3 are in scope**, and are the same kind of intervention as
`NoBloomColorShift` in the GTA IV fix: correct a render parameter the game sets
badly. Three settings would follow:

- force the residual DLSS sharpening to zero
- select a DLSS preset through the NGX API, the way DLSSTweaks does, without
  touching any file
- expose the FSR quality level that sits behind `kSettingLevel_`

Start with the sharpening: it is the best documented and verifiable from a pair
of screenshots.

## 4. HDR in borderless windowed

HDR works in exclusive fullscreen and not in borderless windowed.

**It is not an inherent limitation.** Windows supports HDR in a borderless
window through a flip-model swapchain: an `R10G10B10A2_UNORM` or
`R16G16B16A16_FLOAT` backbuffer plus an explicit
`IDXGISwapChain3::SetColorSpace1` to `DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020`.
Under D3D12 the flip model is mandatory, so the mechanism is there whatever the
game does with it. The likely cause is that RDR2 only sets the colour space, or
only picks an HDR backbuffer format, in exclusive fullscreen.

**What it would take.** Hooking swapchain creation and `SetColorSpace1` -- which
this plugin does not do today, and which puts it in the same chain as ReShade
and any other D3D12 wrapper the user has installed. That is the real cost here,
not the HDR part.

**Cheapest next step.** Confirm the diagnosis before the work: log the backbuffer
format and colour space in both modes and see whether they differ.

## 5. Delays and waiting

`SkipIntro` is the first member of a family that the GTA IV fix fills out --
`MenuEnteringDelay`, `MenuExitingDelay`, `MenuAccessDelayOnStartup`,
`RadarZoomDelay`, all defaulting to zero there. RDR2 has its own: the press-any-
key screen, the pause menu fades. Cheap individually, and they accumulate into
the thing people actually notice about a fix.

## 6. Memory pools

Crashes when the settings are maxed out, reported especially in Saint Denis and
in certain missions there. Suggested in the FusionFix Discord by Tomasak.

**Two mods cover this, and they are the same family.** `HeapAdjusterRDR2` raises
the game heap; Nexus mod 1502, *Stutter fix*, raises the memory pools used for
texture streaming.

**The heap side is fifteen lines of real work.** The whole mod is one signature,
one read, one write:

```
75 ? 41 B1 01 45 33 C0 BA ? ? ? ? 49 8B CE      + 9  ->  the imm32 of `mov edx, size`
```

It reads the value there, and writes a larger one. The vanilla figure is
**692 MiB on 1.0.1491.50** -- the exact build this project targets -- and the mod
defaults to 1400 MiB.

**One constraint decides whether this fits us at all.** The patch has to land
before the allocation happens; the mod does it from `DllMain`. This plugin's
worker retries for up to two minutes waiting for Arxan, which is far too late
for a value the game reads once at startup. So this feature needs an early,
one-shot patch on its own path -- which is the same problem Sergey's `callbacks`
solves, and an argument for settling that question first.

Worth knowing before promising anything: on GTA V, exhausting the heap crashes.
On RDR2 it appears to shift spawn priorities instead, so raising it may change
what spawns rather than only preventing a crash. That wants measuring, not
assuming.

**Licence.** `HeapAdjusterRDR2` is GPL-3 and so is this repository, so there is
no incompatibility to work around. The code should still be written here rather
than pasted -- the signature is a description of the game's bytes, and the rest
is fifteen lines -- and the finding credited either way.

## 7. Refusing an asset from update.rpf or a DLC pack

Suggested in the FusionFix Discord by Tomasak, with the corn sack as the case in
point.

**The mechanism is real.** In RAGE the later packfile shadows the earlier one, so
an asset shipped in a title update replaces the one from the base game. If the
update's version is the broken one, refusing to register that single entry hands
the original back, and nothing on disk changes.

**The case, and it is already located.** The asset is an animation clip
dictionary, not physics -- what the Nexus page calls sacks defying physics is the
carry animation. Tomasak found it in OpenIV, present twice:

| | path |
|---|---|
| original | `anim_0.rpf\anim\ingame\clip_amb_wander.rpf` |
| override | `x64\dlcpacks\dlc_content_extra\dlc.rpf\x64\anim\ingame\clip_amb_wander.rpf` |

Both hold `amb_wander@code_human_sack_wander@male_a@walk.ycd`, both 16 KB, both
resource version 58. DLC packs mount later, so the second one wins.

**Checked on 2026-08-23, and the premise holds.** The two files are not the same:

| | size | sha256 |
|---|---|---|
| `anim_0.rpf` | 16704 | `ffb36cbffc9811a2…` |
| `dlc_content_extra` | 16544 | `dc59853d8575d9d3…` |

Both are `RSC8` resources of version `0x3A` (58, which is what OpenIV reports),
and their page-layout flags differ as well -- `18 e0 b3 61` against
`1b e0 f3 60`. So this is not one file compressed twice, it is different content
with a different memory layout.

The payloads were not unpacked. They are Oodle-compressed, and knowing *how* the
two animations differ would not change any decision that follows.

**The DLC's `clip_amb_wander.rpf` holds only this one clip.** That collapses the
awkward case: declining the whole nested archive and declining the single entry
have the same effect, so the intervention can sit at the coarser and much more
findable level -- the mount of one nested archive -- instead of needing per-asset
registration.

Name hashes, for whatever ends up doing the declining:

```
amb_wander@code_human_sack_wander@male_a@walk  ->  0xE5C896F0
clip_amb_wander                                ->  0xF0C3C096
dlc_content_extra                              ->  0xF9D7DA87
```

**The pack says how it mounts, and it is friendlier than expected.** From
`setup2.xml` and `content.xml` inside `dlc_content_extra`:

```
setup2.xml   group INIT_LEVEL_WITH_MAP_UNLOADED
               -> change set DLC_CONTENT_EXTRA_ANIM
content.xml  DLC_CONTENT_EXTRA_ANIM / filesToEnable
               -> dlc_content_extra:/%PLATFORM%/anim/ingame/clip_amb_wander.rpf
                  (RPF_FILE, overlay=true, persistent=true, CONTENTS_ANIMATION)
```

`%PLATFORM%` resolves to `x64` at runtime. `overlay=true` confirms it lays over
the base file rather than adding anything new.

The part that matters: **every `<Item>` in `content.xml` is declared
`<disabled value="true"/>`**, and a change set switches it on afterwards through
`filesToEnable`. Disabled is the shipped state of every one of these files. So
the intervention is not "deny the game a resource it expects" -- it is
"don't perform one of the twenty enables in this change set", leaving that file
in the state the data itself declares by default. Its nineteen siblings are
unaffected, and the base game's `anim_0.rpf` copy stays authoritative because
nothing overlays it.

That is a considerably smaller thing than blocking a mount, and it is the same
shape as the intercept SkipIntro already uses: catch a name on its way through,
and answer differently.

Hashes the runtime is likely to work with:

```
dlc_content_extra:/x64/anim/ingame/clip_amb_wander.rpf   ->  0xE782EC27
dlc_content_extra:/%PLATFORM%/anim/ingame/clip_amb_wander.rpf -> 0xDFF05327
DLC_CONTENT_EXTRA_ANIM                                   ->  0xE4662408
INIT_LEVEL_WITH_MAP_UNLOADED                             ->  0xCAF1A0FB
```

Blocking the change set itself would be wrong: it carries twenty animation
files, and only one of them is in question.

**Why it would be worth more than one sack.** The feature is not "fix the corn
sack", it is "decline an asset a title update introduced". Every regression of
that shape becomes revertible at runtime, which is this project's whole approach
applied to data instead of code.

**What it would take.** Hooking asset registration in the streaming system and
dropping entries by name or hash. Known territory in RAGE modding, unexplored
here, and it would want a list in the ini rather than a hardcoded name.

## Deliberately not on this list

**The Vulkan + Resizable BAR video memory leak** and **pipeline cache stutter**
(worked around with `-ignorepipelinecache`). Both are real and both are widely
reported, but they live at the driver and launcher level. An ASI plugin is the
wrong instrument, and reaching for it anyway is how a focused fix turns into a
pile of workarounds.
