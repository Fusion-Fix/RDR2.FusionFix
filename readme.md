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
      <source media="(prefers-color-scheme: dark)" srcset="https://fusionfix.io/credits/supporters.svg">
      <img width="100%" src="https://fusionfix.io/credits/supporters.svg" alt="Fusion Fix sponsors progress">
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

This project aims to fix issues in Red Dead Redemption 2 and add a few options. Also available for [GTA IV: The Complete Edition](https://github.com/ThirteenAG/GTAIV.EFLC.FusionFix#readme) and [Max Payne 3](https://github.com/ThirteenAG/MaxPayne3.FusionFix#readme).

## Installation:

> [!NOTE]
> Install Red Dead Redemption 2 (v1.0.1491.50)
>
> **Download**: [RDR2.FusionFix](https://github.com/Fusion-Fix/RDR2.FusionFix/releases/latest/download/RDR2.FusionFix.zip)
>
> Unpack content of the archive to your **Red Dead Redemption 2** root directory.

> [!WARNING]
> Non-Windows users (Proton/Wine) need to perform a [DLL override](https://cookieplmonster.github.io/setup-instructions/#proton-wine).

> [!IMPORTANT]
> This fix was tested only with latest official update and latest [ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/latest/download/Ultimate-ASI-Loader.zip) (included in the archive). Story Mode only.

---

### Settings

Settings are saved in `plugins/RDR2.FusionFix.cfg`, which is written in full with a comment for every setting when it's missing. Edit it while the game is closed, or change the settings in [FusionFixHub](https://fusionfix.io), also while the game runs. Three presets set everything at once: **Vanilla** (the original game with only its problems fixed), **Recommended** (the defaults) and **Enhanced**.

- **CutsceneBorders**, how cutscenes fill screens that aren't 16:9. **Both** (default) shows the 2.35:1 picture as large as the screen allows, with bars where the screen is wider or taller; **Letterbox** keeps only the bars above and below, **Pillarbox** only the bars at the sides, **Off** fills the whole screen. Applies immediately
- **AnimatedCutsceneBorders**, the bars slide in and out as in the original; off shows them at once
- **FPSLimit**, limits the frame rate: Unlimited, the refresh rate of the display, or 30 to 1000 FPS. Applies immediately
- **SkipIntro**, starts at the loading screen, past the logo movie and the legal screen
- **SkipMenu**, starts Story Mode right away instead of the main menu
- **HeapSize** (advanced, in the cfg and FusionFixHub), the game's main heap in MB for heavily modded games; 0 keeps the game's own 692 MB

### Fixes

- **Cutscenes on ultrawide screens** keep the picture the director framed. The original boxes them in on all four sides of a 21:9 or 32:9 screen; the picture now fills the screen, or on screens wider than 2.35:1 its full height, and shows what the 16:9 picture showed

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/comparison-dark.svg">
  <img src="docs/comparison-light.svg" alt="Three 21:9 frames: the game as shipped with bars on all sides, the bars removed with more scene showing, and this fix with the original framing across the full screen">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/comparison-32-9-dark.svg">
  <img src="docs/comparison-32-9-light.svg" alt="Three 32:9 frames: the game as shipped with bars on all sides, the shot framed by side bars, and the same shot filling the width">
</picture>

- **Black side bars** behind the pause menu, shops and the photo mode on screens wider than 16:9 are gone
- **The intro movie and full-screen picture effects** keep their proportions on wider screens instead of being stretched and smeared at the edges
- **Typing lags in other programs** while the game runs: the game no longer installs a system-wide keyboard hook
- **Mice with high polling rates** (up to 8000 Hz) no longer freeze the game: every mouse move still reaches the camera, so turning stays the same at any polling rate
- **Carrying sacks** at camp and at Beecher's Hope plays the original animation again
- **Micah's hair and coat** in cutscenes look as at release again
- **The countdown timer** (Five Finger Fillet and other timed activities) no longer shows the placeholder word "Message"

## Credits

Logo by **Ash_735**.

## License

GPL-3.0, see [license](license).
