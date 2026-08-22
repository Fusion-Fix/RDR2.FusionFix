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

**Point 1 is out of scope.** Swapping the DLL means shipping game files, and
this repository ships none.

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

## Deliberately not on this list

**The Vulkan + Resizable BAR video memory leak** and **pipeline cache stutter**
(worked around with `-ignorepipelinecache`). Both are real and both are widely
reported, but they live at the driver and launcher level. An ASI plugin is the
wrong instrument, and reaching for it anyway is how a focused fix turns into a
pile of workarounds.
