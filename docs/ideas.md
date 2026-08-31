# Candidates for future fixes

A FusionFix is meant to be comprehensive, and this one currently does one family
of things well. This is the list of what else could belong in it, with what is
actually known about each and what the cheapest next step is.

Nothing here is a commitment. The point of writing it down is that the cheap
experiment is usually obvious once the idea is stated, and forgotten otherwise.

## 1. SkipMainMenu -- done

Shipped on 2026-08-23 as one more entry in the boot flow substitution table,
exactly as this entry predicted. The record, including the two failed targets
and the path semantics they finally settled, is in
[research/README.md](research/README.md).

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

**Cheapest next step, and since 2026-08-30 it is one line.** `FpsLimit = 30`
in the ini, then look at the cloth. Gone at 30 and present at 60 confirms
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

## 6. Memory pools -- the heap half is done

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

**The signature and the value are confirmed, and it cost no play session.** The
two unpacked images this project already keeps -- `RDR2.late.1.exe` and
`RDR2.late.2.exe`, dumped from separate runs -- were searched directly on
2026-08-30:

```
module +0x140ED7   imm32 = 725,614,592 = 692.00 MiB      one hit, both dumps
```

One match in a 121 MB image, at the same place in both, holding exactly the
reported vanilla figure. So the signature is unique on 1.0.1491.50 and the
immediate at +9 is the size. Neither had to be taken on trust.

**One constraint decides whether this fits us at all.** The patch has to land
before the allocation happens; the mod does it from `DllMain`. This plugin's
worker retries for up to two minutes waiting for Arxan, which is far too late
for a value the game reads once at startup. So this feature needs an early,
one-shot patch on its own path -- which is the same problem Sergey's `callbacks`
solves, and an argument for settling that question first.

**Measured on 2026-08-30, and it is the good answer.** Both scans found it:

```
heap: at load, before the worker started -- module +0x140ED7, 692 MiB  (14.0 ms)
heap: after Arxan decrypted              -- module +0x140ED7, 692 MiB  (15.4 ms)
```

So the instruction is readable from the moment the plugin exists, and a patch can
land before the game reads the size. `HeapSizeMB` shipped the same day, off by
default, refusing to write unless the instruction matches exactly once and the
size is still the untouched 692 MiB. The write is read back immediately and
again once the game is running, which is how we know Arxan leaves a patched
immediate alone -- it tolerates our detours, but an immediate patched in place
was new.

**What is still not done is the other half of this entry**: the texture streaming
pools that Nexus 1502 raises, and `aiTextureMaxMem_3_Base` from entry 10. Those
are gameconfig values rather than an immediate, and nothing here has touched
them.

**How the timing question was settled, kept because the shape recurs.** It scans at the earliest moment the plugin exists -- from
`InitializeASI`, before the worker thread and before the log is open -- records
what it found, and scans again once the letterbox anchor proves Arxan has
decrypted. Two lines in the log, and the answer is in the comparison:

- found at load, right value: the patch belongs at that moment and is fifteen
  lines
- found only later: the bytes are encrypted at load, and this needs a foothold
  the plugin does not have -- worth knowing before the fifteen lines, not after

Reads only. Behind `--with-probes`, because a diagnostic that ships is a
diagnostic somebody has to explain.

Worth knowing before promising anything: on GTA V, exhausting the heap crashes.
On RDR2 it appears to shift spawn priorities instead, so raising it may change
what spawns rather than only preventing a crash. That wants measuring, not
assuming.

**Licence.** `HeapAdjusterRDR2` is GPL-3 and so is this repository, so there is
no incompatibility to work around. The code should still be written here rather
than pasted -- the signature is a description of the game's bytes, and the rest
is fifteen lines -- and the finding credited either way.

## 7. Refusing an asset a DLC pack overrode -- done, and generalisable

Suggested in the FusionFix Discord by Tomasak, with the corn sack as the case in
point. It shipped on 2026-08-23; the full record of how, including two wrong
turns, is in [research/README.md](research/README.md).

The short version: `dlc_content_extra` overrides the base game's sack carry
animation, and the pack's entry for that archive is now pointed at the base
game's own copy instead. Nothing is removed, nothing is denied, and no file is
touched.

**What generalises.** The hook sits at the one function every DLC filename passes
through, and the redirect table it consults is a list. Adding an entry to that
list is now the whole cost of undoing another override of this shape -- one line,
provided somebody has established which pack actually wins.

**What that costs, and it is the expensive part.** Two things went wrong on the
way, and both were about knowing rather than coding:

- Removing the entry from the list broke the load outright. Something holds
  positions into those arrays. Rewriting the name in place changes nothing
  structural and works.
- The pack that carries a file is not necessarily the pack that wins. Patch packs
  mount after content packs, and only the running game can say which copy is
  last. A file search answers a different question.

## 8. The timer "Message" bug -- solved on 2026-08-31

**Done.** The placeholder is gone and the clock still runs, confirmed on screen.
The chain is: MetaDataStore slot 423 -> an archive this plugin wrote and the game
mounted -> a copy of `core/countdown_timer.ymt` with one text value shortened
from `Message` to nothing. Full account in [research/README.md](research/README.md).

Three things still stand between that and a shipping fix: it rides on a probe's
path substitution rather than mounting properly, it lives behind `--with-probes`,
and the payload is a modified Rockstar asset whose distribution is a separate
question from whether the mechanism works.

The account below is what it took to get there, and most of it is wrong turns.

Suggested by Tomasak, after the sack animation worked. The Nexus mod *Timer
'Message' Bug Fix* repairs something a Blood Money update broke, and the file is
`core/countdown_timer.ymt` in `data/ui/widgets.rpf`.

**The mechanism is not the one the sack fix uses.** `update_4.rpf` is not a DLC
pack with a `content.xml` listing individual files -- it is a patch archive laid
over the base file system, and nothing about `widgets.rpf` passes through the
resolver this plugin hooks. A full memory dump of every content source in one
boot contains no mention of it. Nor is there an anchor to work from:
`countdown_timer`, `widgets` and `data/ui/widgets` do not exist as text anywhere
in `RDR2.exe`.

**Update, 2026-08-25 night.** The literal was found in memory after all -- three
searches had missed it only because all three looked in a window measured from
the loaded asset, and it sits in an allocation of its own. Template, a narrow
live copy and a wide one were all overwritten while a countdown was on screen,
and the screen did not change. So the drawn text is not read from a string at
draw time, and the next step is the parsed widget structure rather than any
further searching. Full account in [research](research/README.md).

**And the archive cannot be swapped wholesale.** Both copies were extracted and
compared on 2026-08-23:

| | `data_0.rpf` | `update_4.rpf` |
|---|---|---|
| files | 401 | 457 |
| in common | 320, of which **202 differ** | |
| only on one side | 81 | 137 |

The update is a rework of the entire widget set -- weapon wheels, satchel, pause
menu, shops, settings, leaderboards -- plus 137 files the base game does not have
at all. Pointing the archive at the base copy would revert 202 files and delete
137. The claim that only `countdown_timer.ymt` differs was wrong by two orders of
magnitude, and checking it cost five minutes.

**One more idea was tried, and measured out.** If an archive's table of contents
exists in memory once mounted, hiding a single entry there might let the lookup
fall through to the copy below -- the same kind of edit the sack fix already
makes, rather than a redirect on the hot path. Four diagnostic runs answered it:

- RDR2's archives are RPF8 (magic `8FPR`) and their TOC is encrypted on disk, so
  it can only be looked for in memory.
- Searching for four widget names -- `countdown_timer` plus three the game cannot
  avoid loading -- covered 2000 MB of private committed memory in 38 seconds and
  found six hits.
- The interesting one appears twice, identically: names inline at a 32-byte
  stride, `countdown_timer` at +0, `money_ammo` at +64, `reticle` at +96.
  Nothing in the region points into it, and `joaat("countdown_timer")` =
  `0x75A48961` is not present anywhere in it.

That is a small registry of loaded widgets, not the archive's file table: no
paths, no extensions, a handful of entries where a TOC would carry 457. Hiding an
entry there removes a finished widget, not the file that produced it.

**Then a different question reopened it: what is actually broken?** Four
diagnostic runs had gone into swapping the file, and nobody had looked at what
the update changed. Exported as XML through OpenIV, the two versions answer it in
one glance.

The update adds a second text element the base game does not have:

```xml
<Item type="UIText">
  <Name>TXT_Message</Name>
  <RawText>Message</RawText>            <!-- the editor's placeholder -->
  <MemberBindings>
    <Item>
      <MemberName>RawText</MemberName>
      <Setup><Path>timerMessageString</Path></Setup>
    </Item>
  </MemberBindings>
</Item>
```

`Message` is a design-time placeholder, exactly like the `12:34` sitting in the
timer beside it. At runtime the binding to `timerMessageString` is supposed to
replace it, and outside the content it was written for it evidently never does.
The word players see is the placeholder.

So Rockstar did not break the timer. They added a label for Blood Money content
and left it showing its own placeholder when there is nothing to label -- the
timer itself is bound identically in both versions.

**That makes a runtime fix small.** The file does not need swapping: emptying
that one element's text after the widget is parsed is enough, and with
`CONTENT_MODE_AUTO` an empty label takes no space. It is the same move as the
sack redirect -- correct the parsed structure, leave the input alone -- and it
keeps the label working for the content that does supply a message, which
restoring the old file would throw away.

**Reopened once more, from the other side.** Two things were wrong with closing
it. The scan skips regions above 8 MB and anything not `MEM_PRIVATE` -- a cap
introduced so it would finish at all -- so "not in memory" only ever meant "not
in private committed regions up to 8 MB". And every attempt so far had been a
search, when a hook was available all along: the generic parser found while
following `setup2.xml`,

```c
parse(context, path, 0, typeDescriptor, out, 1)      // module +0x25DD50C
```

takes the path and the object it is about to fill. If widget `.ymt` go through
it -- and in RAGE they normally do -- that hands over the moment, the filter and
the object as an argument rather than as a search result.

**What eight runs of searching established** is worth keeping either way.

What was established, and is worth keeping:

- **Parsed widgets keep names as text.** `TXT_Message`, `timerMessageString`,
  `isTimerMessageLow` and `PAN_TextfieldWrapper` are all in memory verbatim while
  a countdown is on screen.
- **Strings in this engine are 32-byte records with a small-string
  optimisation**: text inline when it fits, a pointer when it does not, length at
  +16 and capacity at +24. `TXT_Message` sat inline with 11 and 15 beside it;
  `timerMessageString`, at eighteen characters, had a pointer and a capacity of
  31.
- **Bindings are held by something.** One owner of `timerMessageString` was
  found, with `isTimerMessageLow` 64 bytes further on -- binding records at a
  stride of 64, exactly the two `MemberBindings` the XML gives `TXT_Message`.
- **The placeholder is not in memory.** Searched byte for byte in both spellings,
  ASCII and UTF-16, across 2 GB. The only ASCII hit was `Message` inside
  `TXT_Message`; the two UTF-16 hits belong to the graphics driver's API string
  list. The text on screen is resolved some other way -- through the text system
  by hash, or in a form no byte comparison reaches.

So the remaining route is unchanged and unattractive: a general file redirect on
the path every file open takes, for a cosmetic bug an existing LML mod already
fixes.

**Four routes are now closed, each by measurement rather than by giving up:**

| route | how it ended |
|---|---|
| hide an entry in the archive's table of contents | the TOC is not in memory as text; what is there is a small registry of loaded widgets |
| reach the parsed widget through its element name | nothing points at `TXT_Message`; the name is source data |
| catch it in RAGE's metadata parser | widget `.ymt` never pass through it -- only `.xml`, `.meta` and three UI `.ymt`, and not one call in the two minutes a countdown was on screen |
| find the placeholder text or its hash | a complete pass over 10.9 GB finds "Message" only inside longer identifiers and in Windows' own audio strings; the two aligned hash candidates were zeroed with the timer visible and the word stayed |

The last of those is worth the detail. Rather than a ninth scan, the two candidate
objects -- module pointer at +0, small count at +8, `joaat("Message")` at +16 --
were simply written to while a countdown was on screen. Both writes succeeded and
nothing changed, which settles in one second what more searching could not.

**What the eight runs are actually worth** is the structural knowledge above,
none of which was known when this started, and a memory probe that works: bounded
regions, a time budget, a hotkey instead of a clock, search terms assembled at
runtime, and the process's own stack and allocations excluded by address. The
first version of it scanned everything for four long strings and never finished a
round. Three separate times a scan found its own output before that was fixed.

The diagnostic itself is worth keeping in mind: the first version scanned every
committed region for four long strings and never finished a round. Bounding it to
private allocations of at most 8 MB, assembling the search terms at runtime so it
stops finding its own log, and giving it a time budget turned a silence into a
result.

## 9. Keyboard input lag while tabbed out -- done

Reported by rschi from his own play, and fixed the same evening. Alt-tabbing out
of the game made typing lag in every application on the machine.

`RDR2.exe` installs `WH_KEYBOARD_LL` with thread 0 -- global -- one second into
startup and never removes it. Windows answers a low-level keyboard hook
synchronously in the installing process, and a backgrounded game is throttled by
design, so every keystroke everywhere waits on it.

The plugin declines that one hook and hands back a handle that looks valid. The
lag is gone; menus, text entry, alt-tab and the Social Club overlay were all
checked and behave.

**The explanation circulating for this bug does not survive measurement.** The
Nexus fix blames `UpdateConnectionState` calling
`INetworkListManager::GetConnectivity` during keyboard processing. That interface
really is created, and the call really is slow -- 1.3 to 6.8 milliseconds, which
is a lot for COM. But hooking slot 13 of its vtable and counting shows it arrives
on a timer, not on keystrokes:

```
after 10 s   1 call
after 20 s   3
after 30 s   5
after 40 s   7
```

Two every ten seconds, evenly, while the player typed an uneven number of keys.
Keystrokes are never that regular. So the poll is a five-second timer and cannot
account for lag on every keypress.

**Which resolves a worry rather than raising one.** Declining the hook looked as
if it might cost Red Dead Online its connectivity notifications, since that is
the path the Nexus description puts them on. The measurement says the poll runs
independently of the keyboard hook, so removing the hook takes nothing away from
it.

What still is not known is *why* the callback is slow enough to stall the system.
The fix does not depend on knowing: it removes the delivery, and the lag is
measurably gone.

**Two things worth carrying forward.** The workaround the internet gives for this
-- run the benchmark once -- unhooks nothing at all, which the log showed
directly; it treats a symptom that was never removed. And this is the first fix
here that hooks a Windows API rather than a game address, so it needs no
signature, no offset and no version gate. Where a bug can be reached that way, it
should be.

## 10. Town stutter -- the usual explanation does not survive measurement

Two mods address it. Nexus 1502 raises texture streaming pools; Nexus 5280
raises one gameconfig value, `aiTextureMaxMem_3_Base`, from 2500 to 90000. Its
author tested the tweaks one at a time and kept only what changed anything --
better work than most of what circulates about this game. The symptom, as
described, is the game dumping 3 to 5 GB and reloading it.

**Measured on 2026-08-23, riding in and out of Valentine, with the stutters
timed to the minute by the player:**

```
                          RAM working    VRAM used / budget
17:09:58  before town     2739 MB        1927 / 7378
17:10:29  in, stutter     3809           3566 / 7378
17:10:59  in, stutter     4313           5014 / 7378
17:11:59  out, quiet      4524           5607 / 6870
17:12:59  out, quiet      4629           5915 / 6874
17:13:59  in, stutter     4769           6075 / 6874
```

Nothing ever falls. The only drop in the whole session was 279 MB during
loading, and VRAM never dropped at all. **Neither the RAM dump nor a VRAM
eviction happens here**, so the explanation behind both mods is wrong on this
machine.

What does line up is the *climb*: VRAM rises by a gigabyte and a half a minute
while riding in, flattens while riding away, and rises again on the way back --
streaming under pressure, ending at 88% of a budget Windows had meanwhile cut by
500 MB.

**That correlation came from summaries thirty seconds apart, which is too coarse
to claim.** So the frames themselves are being timed now, from the letterbox
update the game already calls once a frame: every frame over 50 ms is logged,
and every ten seconds a count of frames, average, and how many fell below 30 fps.

**Timed with a relative threshold, the town is measurably rougher -- but there is
no stutter.** Riding out, in and out again, every spike over twice the recent
average fell inside the loading screen. After that, three minutes without one.
What does move is the slowest one percent of frames, alongside the VRAM climb:

```
17:28:21   1% low 12.5 ms (80 fps)    VRAM 4658 MB
17:28:41   1% low 14.6 ms (68 fps)    VRAM 5058
17:29:21   1% low 15.9 ms (63 fps)    VRAM 5206
17:30:11   1% low 15.9 ms (63 fps)    VRAM 5781
17:31:01   1% low 12.5 ms (80 fps)    (out again)
```

A floor dropping from 80 to 63 fps and coming back, which is exactly what the
player described -- "rougher", not "it hitches". The mods describe a second at 30
fps caused by a dump. Neither the dump nor the second exists here.

One run and ten-second windows, so this is consistent rather than proven. Two or
three repetitions of the same shape would settle it.

**The fix could still work for a different reason than its author gives.** If
`aiTextureMaxMem` sizes a staging pool on the CPU side, one too small would mean
the same textures being uploaded again and again -- which is exactly this
hitching, and would show up in neither counter. That is a hypothesis, not a
measurement, and the frame timing is the first step toward testing it.

## 11. Crackling audio, per session

Noticed by rschi: sometimes the game's sound crackles, and it is decided for the
whole session -- either broken from launch until restart, or fine throughout.
Never seen to change mid-session.

That shape is the useful part of the report. Something chosen once at startup
behaves differently: a device format, a buffer size, an audio endpoint picked
from whatever was default at launch. It is not load-dependent, or it would come
and go.

**And it starts in the menu.** Confirmed on 2026-08-26: when a session is going
to crackle, it crackles from the menu onwards. That removes the one confound
worth worrying about -- there is no load in the menu, so it cannot be the frame
hitches heard from the other side.

**Step one is measurement and needs no hook.** `audioinfo` asks Windows, not the
game: which render endpoint is default, its id, its mix format, and the default
and minimum device periods it will grant, plus the names of every active
endpoint. Two sessions with a note on whether they crackled make that a
comparison instead of an impression, and if the numbers differ the cause is
found without touching the game at all. It ships, because the comparison then
collects itself during ordinary play.

### The readings, one line per session

| session | crackled | endpoint | mix | period default / minimum |
|---|---|---|---|---|
| 2026-08-27 11:31 | no | Lautsprecher (ASUS Xonar Essence STX) | 48000 Hz, 2 ch, 32 bit float | 10.00 ms / 3.00 ms |
| 2026-08-30 18:29 | **yes**, from the loading screen | Lautsprecher (ASUS Xonar Essence STX) | 48000 Hz, 2 ch, 32 bit float | 10.00 ms / 3.00 ms |

Two active endpoints on this machine, the speakers and an S/PDIF pass-through,
which is worth noting: a session that crackled because the pass-through had
become default would show up in this table and nowhere else.

**The first row that says yes arrived on 2026-08-30, and it is identical to the
row that says no.** Same endpoint, same id, same mix format, same default and
minimum period, both endpoints present in both sessions. Nothing on the Windows
side distinguishes a session that crackles from one that does not.

That closes step one with a negative, which is worth more than another six rows
of the same. The device format, the endpoint choice and the period the system
grants are all eliminated, and with them the tempting explanation that the
S/PDIF pass-through had become default. Whatever is decided once at startup is
decided inside the game, not in front of it.

So the question moves to step two as written below: what the game *asks* for.
`IAudioClient::Initialize` carries the share mode, the requested buffer duration
and the format, and `GetBufferSize` reports what was actually granted. Two
sessions of that, one of each kind, and the comparison is on the same footing as
this one -- except one layer down, where the difference has to be.

### Step two, the readings

What the game asks `IAudioClient::Initialize` for, and what it was granted. One
`Initialize` call per session, which makes this a short table.

| session | crackled | share mode | asked | granted |
|---|---|---|---|---|
| 2026-08-30 18:38 | no | shared, flags 0 | 10.00 ms, 48000 Hz, 2 ch, 32 bit float | 1056 frames = 22.00 ms |

The asked-for figure is the game's, the granted one is Windows'. Both belong in
the table because either could be what differs: the game could ask for something
else on a bad run, or ask for the same thing and be given something else.

22 ms against a 10 ms request is not itself suspicious -- shared mode grants what
the engine's own period allows, and 1056 frames is what this endpoint gives. It
becomes interesting only if a crackling session reports a different number.

**Step two, if the Windows side agrees between a good run and a bad one:** the
question moves to what the game asks for. RAGE uses XAudio2 over WASAPI, and
`IAudioClient::Initialize` carries the share mode, the requested buffer duration
and the format, with `GetBufferSize` reporting what was actually granted. Same
method, one layer down.

**Step three, if it is the buffer:** raise the requested duration before the game
asks for a short one. That is setting an input rather than overriding a result,
which is the same shape as the sack fix and the safe half of what this plugin
does.

## 12. Dead Eye fire rate slowing down the more you shoot

Reported by RecklessGlue540: firing in Dead Eye gets progressively slower the
longer you keep shooting. They place it at game version 1.14, went looking
through the files themselves, and found nothing to point at.

**Two details in that report are worth keeping.** First, 1.14 is roughly where
the PC version came in, so a PC player has never seen the behaviour before the
change -- there is no "it used to be fine here" to compare against, and a file
search across PC versions cannot show a difference that predates all of them.
Second, they recall Red Dead Online getting a fire-rate change around the same
time, which would make this the familiar shape: a multiplayer balance decision
landing in shared code and reaching single player.

That last part is a recollection and should be treated as one. It is also
testable, which is the useful thing about it.

**How it would be approached.** Not by searching files. A rate that degrades with
continued fire is a value being scaled per shot or per unit of time in Dead Eye,
so the measurement comes first: time the interval between shots across a long
Dead Eye burst and see whether it grows, by how much, and whether it resets. A
curve makes the thing to look for concrete -- a multiplier, a counter, or a
timer -- where "it feels slower" does not.

Nothing measured yet, and nothing should be claimed until it is. The stutter
entry above is the example to follow: three mods and a widely repeated
explanation, and the measurement agreed with none of them.

## 14. A frame rate limiter in the ini -- done

Requested by rschi on 2026-08-27, after the one in `GTAIV.EFLC.FusionFix`, and
built on 2026-08-30 as `FpsLimit`, under `[FRAMELIMIT]` and named after the GTA IV fix's own key. Off by default, 20 to 1000 otherwise,
and a value outside that range is refused with a log line rather than clamped.

**Why it belongs here rather than in a general-purpose tool.** An external
limiter caps frames from outside and knows nothing about what the game is doing;
one inside the process can cap where the game itself decides to present, which is
the difference between a smooth cap and a cap that fights the game's own pacing.
The GTA IV fix does it that way, so the shape is known and does not have to be
invented.

**And it touches something already measured.** Fredster_a's list opens with
"capping the framerate causes flickering visual glitches", so a limiter here has
to be tested against exactly that -- if the game's own cap causes it, an
external one may too, and ours would have to not. The frame timing this plugin
already records is what would show it.

**Where it sleeps, and what that cost.** Once a frame, from the letterbox update
-- the same function the frame timing already rode on, so no new signature and no
new hook. That hook lived inside `bars::init_side_bars`, which meant everything
riding on it inherited the ultrawide fix's preconditions: the field-of-view hook
had to have come up, the mode had to be Corrected, and a second signature had to
match. Fine for side bars, wrong for a frame cap -- a setting that silently does
nothing on a 16:9 display because an unrelated signature missed is a trap, not a
feature. So the hook moved into `frametick`, which owns it and hands out a turn;
bars, the frame timing and the limiter are now three callers of equal standing.

**The pacing is drift-free and the self-test says so.** The slot advances by
exactly one period rather than from when the sleep actually returned, so a cap of
60 stays at 60.000 instead of settling at 59.4 -- a failure that is invisible
while playing, which is why it is nine checks in `scanner_test` rather than a
thing to watch for. Sleeping is a high-resolution waitable timer plus a short
spin, deliberately not `timeBeginPeriod`: that raises the timer resolution for
the whole machine and its behaviour has depended on which process asked since
Windows 10 2004.

**Measured the same day, and it holds.** Four consecutive summaries read
`30.0 fps against a cap of 30, paced 100% of them`, 901 frames per thirty
seconds, and `frametick` never saw a second thread. So the function it hooks is
called exactly once per frame on the thread that presents -- the one thing that
was open when it was built.

**And the field of view survives being run at 30.** That was the other open
question, and it came back a false alarm: the jumps and the swimming depth of
field seen in the first 30 fps session were two copies of the plugin installed at
once, not the cap. Retested with one copy and the picture is right -- which is
what makes `FpsLimit = 30` usable as an instrument for entry 2 rather than a
suspect of its own.

## 15. The meat-eating animation -- structure mapped, the name still missing

From Fredster_a's list: since 1.00 the unique animations for eating meat do not
play and Arthur uses the candy one instead.

**It reads like the corn sack and it is not.** *Catalogue Improvements* by
iAbokai and Suika restores it, and its author describes the defect exactly --
cooked meats play the same short animation as candy, where 1.00 had a longer one
where the food is visibly chewed. Reading that mod settles what kind of fix it
is, and the answer is: not ours.

```
2328 files:  1562 .ydd   537 .ytd   85 .yld   22 .ymt
               8 .yas     8 .xml     4 .asi    3 .yed
```

**Not one `.ycd`.** No clip dictionary is replaced anywhere in the mod, so the
animation is not broken -- the *choice* of animation is. The eight `.yas` are
cutscene anim scenes for John's epilogue missions and nothing to do with food.

Where it is not, checked rather than assumed: `shop_items.ymt` ships with the
author's own readable XML beside it and is wardrobe from end to end, drawables
and tints, 8,467 items and no consumables. `expression_sets.xml` matches "eat"
only inside "Weathers". The four `.asi` carry no such strings at all. And none of
`catalog_sp`, `shop_items`, `quickselectitems`, `scriptpardata`, `settings_main`
or `pickups` is in MetaDataStore's 43,436 names under any obvious spelling.

So it is in one of the binary PSO `.ymt` files -- `catalog_sp.ymt` at 13.7 MB
being the obvious candidate -- whose field names are hashed exactly like RPF8's,
which is why nothing readable turned up.

**What that means for this plugin.** The pre-patch behaviour is not a file
sitting in the installation waiting to be pointed at, the way the sack's was. It
is data the mod authors reconstructed, delivered through LML. Both of this
plugin's mechanisms need something already present and already mounted, and
neither applies.

**If it is picked up again**, the next step is naming the file rather than
guessing at it: extract the game's own `catalog_sp.ymt` and diff it against the
mod's. That says which file carries the change, and only then is it worth asking
whether a base twin of it is mounted.

### The archive survey, which still stands on its own

Done before the mod was read, and worth keeping even though it turned out to be
the wrong tree: eating from the satchel lives in `clip_mech_inventory.rpf`, and
that archive exists seven times over.

```
085B  platform:                          464 dictionaries
0C22  dlc_patchPack001:                   26 overridden
0CDE  dlc_patchPack002:                   12
0D53  dlc_patchpack003:                   31
0D9E  dlc_patchpack004:                    2
0DE7  dlc_patchpack005:                    1
0F19  dlc_patchpack007:                    1
```

Seventy-three of the base archive's dictionaries are overridden by patch packs.
The animation in question is very probably one of them, and if it is, the fix is
the sack's: one line pointing the name back at `085B`.

**The naming convention is confirmed and the name is not.** Brute-forcing 3,920
candidate names against the 27,499 hashes in `clipstore-map.txt` found exactly
two, `mech_inventory@item` and `mech_inventory@herb`, and neither is overridden.
So the shape is `mech_inventory@<noun>` and the noun is not one of the forty
tried.

**Guessing is the wrong tool and this is the second time.** Seven guesses missed
on the sack and it was solved by a real filename pulled out of the archive. The
same move is available and much cheaper here, because the patch packs' copies are
short: twenty-six entries in `patchPack001`, twelve in `patchPack002`, thirty-one
in `patchpack003`. Those lists *are* the candidates -- every dictionary a patch
replaced in that archive, by name.

Opening `dlc_patchPack001/x64/anim/ingame/clip_mech_inventory.rpf` in OpenIV and
reading the names is the next step, and it does not need the game running.

## 16. The serving spoon -- the sack's shape, and one small thing missing

From Fredster_a's list, and confirmed by others: since a patch, Arthur drops the
serving spoon after taking stew, where the 1.0 release had him put it back on the
rack. *Serving Spoon Fix* (Nexus 2206) restores it, and it sits beside *Corn Sack
Fix* in the same search results -- the mod this project's first data-file
redirect was modelled on.

**The structure is the sack's, and this time it was checked before being
claimed.** Camp animations live in `clip_amb_camp.rpf`, which exists four times:

```
0830  platform:            1675 dictionaries
0C18  dlc_patchPack001:      62 overridden
0D98  dlc_patchpack004:       8
0DE0  dlc_patchpack005:       3
```

Seventy-three overrides, and **seventy-one of them have a recoverable base
index** -- their two neighbours bracket exactly one missing index of `0830`, which
is the same evidence that gave Micah's cloth its target:

```
slot 2252  now 0C18:000  -> base would be 0830:02A
slot 2257  now 0C18:001  -> base would be 0830:02F
slot 2282  now 0C18:002  -> base would be 0830:048
```

So the mechanism is ready. What is missing is only *which of the seventy-one*.

### Settled: no twin, and rschi was at camp for it

Run of 2026-08-28. The serving spoon and its broken animation were on screen
during the session, so the camp scenes were mounted -- and `archives.txt` still
lists exactly one:

```
0804  platform:/anim/animscenes/scenario@amb_camp.rpf
```

No twin in any layer, with the scene demonstrably in use. So the doubt recorded
below is answered: this is the second kind, the base file itself was replaced,
and neither mechanism here can reach it. Closed.

### The mod names it, and the name changes the diagnosis

*Serving Spoon Fix* by iAbokai ships exactly one asset, through LML:

```
scenario@amb_camp@prop_camp_player_serve_stew_ground@player@pl.yas   199,765 bytes
```

A `.yas`, an animation scene -- not a `.ycd`. Which is why the ClipStore hunt
above found nothing: wrong store entirely. And the archive that holds it,
`platform:/anim/animscenes/scenario@amb_camp.rpf` at `0804`, has **no twin in any
other layer**, where 141 of the 469 mounted animscene archives do.

### The distinction this makes, which is worth more than the fix

`platform:` is not the 1.0 game. It is whatever the *current* installation's base
archives contain, and a patch rewrites those on disk. So there are two quite
different things that both get described as "a patch broke it":

**A later layer overrode a still-good earlier one.** The base file is present and
mounted, the override sits on top, and pointing the name back at the base copy
restores it. The corn sack is this. Micah's cloth is this. Both are fixed, and
both were fixed with one line.

**The patch replaced the base file itself.** Nothing in the installation holds
the old data any more. What the mod ships is not a redirect but a *copy*, kept
from an older install or rebuilt. The meat animation is this. The serving spoon
looks like this, on the evidence that its archive exists in one layer only.

Neither of this plugin's mechanisms can reach the second kind, and no amount of
cleverness changes that: they both point a name at data that is already there,
and in the second kind it is not there. Distributing the data instead is what a
mod loader does, which this project has ruled out on purpose.

**One check could still overturn it.** `archives.txt` came from a session that
never visited camp, and camp scenes mount on demand, so a twin of
`scenario@amb_camp.rpf` might exist and simply not have been present. A research
run at camp would say. Worth doing before the entry is closed, and worth doing
anyway because the same question will come up for every animscene case.

### The cheap way to name them, which is not guessing

Guessing has now missed on three separate hunts, so it is worth writing down what
replaces it. The patch pack's indices run without gaps -- `0C18:000` through
`0C18:03D` -- which means its archive holds those 62 dictionaries **in that
order**. A file listing of
`dlc_patchPack001/x64/anim/ingame/clip_amb_camp.rpf` therefore maps name to index
by position alone, and index to slot is already in the table above.

Sixty-two names, read once, name every dictionary that pack overrode. The same
trick works for any other archive in the same shape, which is most of them: 379
of the 740 mounted anim archives exist in more than one pack.

## 13. A community list, triaged against what this plugin can actually do

Posted by Fredster_a and passed on by rschi on 2026-08-27. Nineteen items off the
top of someone's head, which makes it a good sample of what players notice and a
poor sample of what is measurable -- so this is triage from descriptions, not
findings, and nothing here is established until it is read out of a log.

What makes it worth writing down is that the toolkit is now specific enough to
sort by mechanism rather than by how annoying something sounds.

### Three of them are already answered, which is the useful part

| item | status |
|---|---|
| keyboard input lag after a Social Club update | **fixed** -- entry 9. An independent report of the same bug, arrived at without the NexusMods explanation about `GetConnectivity`, which measurement had already ruled out |
| corn sack physics broke after a patch | **fixed** -- entry 7, the first use of the data-file rewrite |
| Dead Eye speed broke, probably Red Dead Online balance | entry 12, and this is a **second, independent** account naming the same cause |

Two people describing the same defect and the same suspected cause, with no
contact between them, is the closest a report gets to corroboration.

### The ones that fit the mechanisms this plugin has

**Unique meat-eating animations gone since 1.00, replaced by the candy
animation.** This is the corn sack again, in one sentence: an animation a patch
replaced with the wrong one. Same store, same shape, and the fix is one line if
the base copy is still mounted. The most promising item on the list.

**The serving spoon broke after a patch.** Same family, same test.

**The mod *Extended Player Animations* "has already addressed most of these".**
That mod is a catalogue: whatever it replaces is a list of animations a patch
broke, each one already identified by someone else. Reading that list is cheaper
than finding them one at a time.

**The 1.00 ambient occlusion can be restored by editing `system.xml`, and it
would be nicer in the settings.** Different in kind and the most interesting for
it: the behaviour already exists and is already reachable, it is a configuration
value the game reads and the menu does not expose. Nothing has to be reverse
engineered about *what* to change, only where the value lands in memory.

### The ones that need work this plugin has not done

**A frame-rate cap causes flickering, most visible when skinning and when
flipping through shop catalogues.** Worth a measurement rather than a guess:
both are moments with an animation and a UI layer at once, and the frame timing
is already logged. No idea yet whether it is ours to fix.

**Wrong weapon icons on John's Cattleman, Rare Rolling Block and Rare Shotgun**,
and **missing spurring lines for 1907 John although the lines are in the
files**. Both read like mapping rather than assets -- a name pointing at the
wrong entry -- which is the layer this plugin now understands best. Worth a look,
without a promise.

**Cowhand outfit cannot be stored on the horse**, **missing subtitles in
*Fleeting Joy***, **Sadie's name becoming "Stranger" on a replay**, **1907 John
using Arthur's vomit sound**. Data or script defects. Possibly reachable, none of
them cheap, and none of them measurable from here without a lot of groundwork.

**The Five Finger Fillet countdown timer has not worked since 2021.** Filed
beside entry 8 rather than under it: that entry is about a placeholder drawn over
the timer, and this is about the timer not functioning. They may share a widget
and they are not the same complaint.

### The ones this plugin should not take

**The TAA looks bad** and **rain particles look wrong against strong light**.
Both are real and both are matters of taste as much as defect. A fix would mean
changing how the game renders rather than restoring how it rendered, which is a
different project with a different name.

**Ultrawide support is wonky** -- that is this plugin's own subject, and the part
rschi cares about is finished.

## 17. A file provider for bundled fixes -- the mounting half is proved

Decided on 2026-08-29 after the loader measurement. Not a mod loader, not a
replacement for LML, and nothing a user installs mods into: a way for *this
plugin's own* fixes to deliver the handful of files they need, for the category
measured to be otherwise unreachable -- where a patch replaced a base file rather
than overriding it. The meat animation, the serving spoon and the bandolier are
all that category.

**The folder.** rschi asked for one called `update`. That word is taken twice
over in this game -- `update:` is a mount point and `update_4.rpf` sits in the
game root -- so the same name goes one level down, as `RDR2.FusionFix\update\`.
Same idea, no ambiguity in a log.

### Proved on 2026-08-30: the game mounts an archive we wrote

Four questions were open when this entry was written. Three are answered.

| question | answer |
|---|---|
| can the format be written without a key? | yes -- key id `0xFF` in the header and in each entry means no encryption, and Rockstar ships `shaders_x64.rpf` in exactly that state |
| is the signature enforced? | no -- `ParseHeader` returned 1 for an archive with 256 zero bytes where the signature belongs |
| does the game mount it? | yes -- `ours is mounted as image 0001`, with the `packcache:` mount point and a hundred seconds of ordinary play after it |
| can an entry be loaded from it? | **yes** -- `core/countdown_timer` loaded out of ours and drew, 2026-08-31 |

All four are answered. What remains is not about the engine: mounting without
substituting somebody else's path, moving the code out of the probes, and
deciding whether the payload is a delivered file or a patch applied to the game's
own bytes.

The full account, including two runs spent looking for a mistake in the wrong
place and one path chosen without a baseline, is in
[research/README.md](research/README.md).

### Where it hooks -- corrected on 2026-08-30, and it is not where four probes looked

`RageOpenRDR2` (Chiheb-Bacha, GPL-3), found by rschi on a Nexus page, redirects
RPF lookups at RAGE's **file device layer**: `OpenBulk`, `GetFileSize`,
`GetFileTime` and `GetAttributes`, all four taking a plain `const char*` path.
Redirecting is calling the original with a different string. The full account,
including what it means that the redirect is by path, is in
[research/README.md](research/README.md).

The section below is what four probes established about the *streaming* layer.
It is kept because it is all true and the layout knowledge is reusable -- but it
was the wrong subsystem, and that is worth leaving visible rather than tidying
away.

### What the streaming probes found, which was the wrong end

The loader hooks vtable **slot 10** of a store -- the per-store virtual that
takes a loaded resource and places it in a slot. The base class leaves that slot
as a bare `ret` and every store fills it in, which is why ClipStore's copy at
`+0x2BAB380` showed up in the vtable diff weeks ago without meaning anything at
the time.

```
+0x2BAB690   slot 10 of the store whose object is at +0x5A89F40
+0x2BAB784   its sibling
+0x25F6314   path to device -- the file layer
+0x25F64A4
```

Both store hooks end the same way: prepare the resource, then register it under
`base index + slot`. That is the moment an asset exists, and the last moment
before the game believes it.

### The milestones, in the order they answer something

**One: be there.** Hook slot 10 for one store, log store, slot and resource, and
confirm the target asset is seen loading. Reads only, and it either sees the sack
clip arrive or the whole idea is wrong.

**Two: find where the bytes came from.** Slot 10 receives a resource, not a file.
Something upstream read it, and that is the function a substitution has to reach.
Tracing it is the real work and the point at which the format questions --
per-entry compression, resource page fixups -- become answerable instead of
speculative.

**Three: substitute one file**, with the fix already proven by other means so the
result is checkable: the sack, whose correct and incorrect states are both known.

**Four: refuse everything else.** Version gate, a file that must match what is
expected, and a log line for every substitution. The same shape the cloth rebind
already has.

### What it costs, said in advance

A format dependency that wants re-checking at every game update, roughly a
thousand lines against the three hundred that the three shipped fixes total, and
a change in what this project is: from patching behaviour and redirecting to data
already present, to delivering data. Worth deciding once, deliberately, rather
than arriving at by accident -- which is why it is written down before a line is
written.

## Deliberately not on this list

**The Vulkan + Resizable BAR video memory leak** and **pipeline cache stutter**
(worked around with `-ignorepipelinecache`). Both are real and both are widely
reported, but they live at the driver and launcher level. An ASI plugin is the
wrong instrument, and reaching for it anyway is how a focused fix turns into a
pile of workarounds.
