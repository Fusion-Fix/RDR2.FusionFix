# Reverse-engineering notes

Store durable technical findings here (not only in chat):

- signatures and pattern alternatives
- struct/class field maps
- hook points and call flow notes
- per-build/version quirks

Use dated files, for example:

- `2026-08-15-rdr2-entity-pool.md`

---

# 2026-08-19 - the boot UI flow, from Ghidra

Static analysis after memory scanning failed (see how-it-works.md). All offsets
are from the image base; the session's base was 0x7FF6750A0000.

## What confirmed the ground

`FUN_7FF67736AA60` is the predicate "is boot_flow currently on legal_screen",
and it spells both hashes out:

```c
key = 0xBAAB6434;                       // joaat("boot_flow")
if (flow_exists(mgr, &key)) {
    register_hash_name(8, 0x43CB056E, "legal_screen");
    key = 0xBAAB6434;
    current_activity(mgr, &out, &key);
    if (out == 0x43CB056E && DAT_7FF678F38B60 != 0) return 1;   // joaat("legal_screen")
}
```

Both constants match what the plugin computed independently, so the hashing is
plain joaat and the names from the mod's .ymt are the ones the game uses.

## The addresses

| Offset | What |
|---|---|
| `+0x3EC3FD0` | the flow manager, a static global |
| `+0x0186CC0` | its accessor (takes the global above) |
| `+0x0450210` | map lookup, hash to value |
| `+0x2CF8284` | `flow_exists(mgr, &hash)` |
| `+0x2CEEE58` | `current_activity(mgr, &out, &hash)` |
| `+0x2CEEEC8` | activity id out of a state stack |
| `+0x22CAA60` | the predicate above |
| `+0x33A00F8` | string `"boot_flow/boot_launcher_flow"` |
| `+0x35B2670` | string `"legal_screen"` |

## The layout, as far as it is read

From `current_activity`:

```
mgr + 0x10        hash map: flow-name-hash -> flow object
flow              polymorphic; vtable[+8] returns the state stack
```

From the activity-id reader:

```
stack + 0x10      pointer to an array of node pointers
stack + 0x18      u16 depth
top node          array[depth - 1]
node + 0x08       the state's id hash        <- e.g. joaat("stinger")
stack + 0x38      fallback id when the stack is empty
```

## Where this leaves the skip

The mod redirects one link: the stinger state's `to_legal`
(joaat = 0xF3F78F30) from `legal_screen` to the stinger itself, so the legal
state is never entered.

The node layout above gets us to a live node by address rather than by
searching -- manager, map lookup on joaat("boot_flow"), state stack, node with
id 0x5C23AF9B. What is still unknown is where a node keeps its links. Finding
that is now a targeted read of a hundred bytes at a known address during the
boot, which is a different proposition from the multi-gigabyte scans that
failed: no hunting, one dump of one node.

Not yet attempted, and the reason to be careful: this is a live state machine.
Redirecting a link it is about to follow is exactly the class of change that
closed the game four times when the same thing was tried a layer lower.

## The walk worked, and the links are strings

Confirmed in the game. Everything above holds, and the predicate needed 3.0
seconds and twelve faulted attempts before it would answer -- Arxan, not wrong
offsets. That distinction cost a startup: one fault is not evidence of a bad
address in a packed binary.

Live values from that run (module at 0x7FF664FA0000):

```
manager global   0x7FF668326F58        (zero until the manager is built)
manager          0x7FF668E93998
flow             0x7FF668E98F80
state stack      0x7FF668E98F90        depth 2, fallback id joaat("boot_flow")
node 0           id 0x3E5F366F         not a name from the flow file
node 1           id 0x43CB056E         legal_screen
```

The node layout, read off node 1:

```
+0x00   vtable
+0x08   id hash
+0x10   pointer back to the state stack
+0x40   a hash, 0xA1F39E22, not any name from the flow file
+0x58   the link target, as text
```

And the text at +0x58 was, verbatim:

```
^.^.profile_flow_activity_sentinel.wait_for_profile
```

which is exactly the `next` target the flow file gives `legal_screen`. So links
are stored as their target path in characters, not as hashes, and the edit the
.ymt mods make -- redirecting the stinger's `to_legal` from `legal_screen` to
`^.stinger` -- is a string of the same shape sitting in a node.

That makes the runtime version a text overwrite rather than pointer surgery,
which is the mildest kind of patch available and a long way from what was tried
at the Bink layer.

Still needed: the stinger's node. The first walk arrived after the flow had
already moved on, so the next build dumps on every change of activity instead
of waiting for the legal screen.

## Why the stinger never shows up, and where this stops

Dumping on every change of activity gave a complete picture of the boot:

```
0xBAAB6434                      no state active
0x43CB056E   legal_screen       14:02:03.177
0xBAAB6434                      14:02:22.580     -> 19.4 s on the legal screen
```

The stinger is never reported. The flow file explains it: `stinger` and
`legal_screen` are both states inside `legal_screen_activity_sentinel`, and the
activity is the sentinel's ActivityID, so both report as `legal_screen`. As a
state the stinger is short enough that the stack had already moved past it.

That closes the door on copying the mod exactly. Its edit redirects the
stinger's `to_legal` before the legal state is entered, and we cannot get a
handle on the stinger in time.

The better runtime move is the opposite one: the legal_screen node carries its
own `next` link to `wait_for_profile` in text, so firing that link early ends
the screen instead of preventing it. What is missing is the engine call that
follows a link. It is not reachable by string search -- the link paths live in
the loaded .ymt on the heap, not in the exe -- so it needs the flow engine's
classes worked out from the state vtable at RVA +0x368DE70, whose constructor
is FUN_7FF677D7A6D8 and which allocates 0x18 bytes.

That is a Ghidra session, not a series of game restarts, which is the argument
for doing it that way round next time.

## The flow object, and where the quick wins end

Following the vtable from the dump gave the class rather than the graph.

The object the walk calls "the stack" is a sub-object of the flow at `+0x10` --
which is why the two addresses in the dump were 0x10 apart. Its constructor is
`FUN_7FF675528F30`: it chains a base constructor (`FUN_7FF677D7C240`, size
0x48), installs the vtable at `+0x33A3818`, clears `+0x108` to `+0x128`, and
writes `0x17F031CD` at `+0x148`. The class runs to about 0x160 bytes.

Its own state lives just past the middle:

```
+0xA8   int, must be 0 for the flow to count as settled
+0xAC   bit flags, bits 0 and 1 tested together
+0xB0   int phase; 2 means running, and "does this flow exist" is really
        "is its phase greater than 1"
```

What this rules out: the manager's API is read-only. All three of its methods --
exists, current activity, and the two predicates beside them -- do the same map
lookup and then read. Nothing there changes a flow, so a transition cannot be
requested from outside; it lives in the flow object's own machinery.

Which is where the cheap route ends. Finding the call that follows a link means
working through the vtable at `+0x33A3818` method by method, and the link paths
cannot help narrow it down because they are heap data from the .ymt rather than
strings in the exe.

That is a session of its own, and an honest estimate is hours rather than
minutes. Everything needed to start one is above: the class, its constructor,
its layout, the live addresses, and the fact that a node keeps its link target
as text at `+0x58`.

## The link paths, in the game's own spelling

The enumeration worked and the method is the one to keep: search for `^.`,
which every target in the flow file starts with, and let the game supply the
spelling instead of guessing it. Eighteen paths were resident, clustered in
about 16 KB:

```
^.^.profile_flow_activity_sentinel.wait_for_profile
^.^.^.^.^.^.^.^.^.input_context_switch.rtp_patch_check
^.^.^.^.^.to_bink_trailer_event_dispatcher.watch_bink_trailer
^.^.^.^.^.^.^.^.^.input_context_switch.boot_flow_sign_out
^.settings_menu_data_sentinel.host_settings_menu
^.SV_Options.SP_OptionsList.Navigable.FocusY          (and more of the same)
```

So the boot flow's paths are there, including ones the .ymt never showed us.
What is not there is the stinger's `to_legal`.

The timings say why, and they are the real obstacle:

```
+3.2 s   the predicate becomes callable at all   (Arxan finishes decrypting)
+3.6 s   activity = boot_flow, meaning the state stack is empty
+4.4 s   activity = legal_screen
```

The stinger runs in the first seconds, which is exactly the window where the
game's own flow functions cannot be called because their bodies are still
encrypted. By the time anything can be asked, the stinger is over. This is a
sampling problem rather than a structural one -- five samples at 250 ms across
the only 1.2 seconds available -- so the poll now runs at 30 ms once the code
answers, and stays lazy while it does not.

If that still misses it, the conclusion is not "try harder": it would mean the
stinger is entirely inside the encrypted window, and reaching it needs
something that does not depend on calling the game -- reading the paths out of
the heap directly, anchored on one of the strings above rather than on a node.

### And it is not a sampling problem after all

Polling at 30 ms changed nothing:

```
+5.8 s   the predicate becomes callable   (later than the run before)
+6.0 s   the state stack is empty
+6.8 s   legal_screen
```

The stinger is never observed, at any rate, because there is no rate that
helps: it runs while every function that could answer is still encrypted. The
window in which we may ask begins after the window we want to see.

That closes the runtime route as it was being attempted. What remains is not a
better poll but a different footing, and there are only three honest options:

1. **Ship the two data files.** The mod's own approach. Two kilobytes, works
   today, and both files are new rather than replacements. Costs the line in the
   README that says no game files are modified, and carries whatever risk loose
   files carry for Red Dead Online -- the file-replacing mods disable Online by
   their own description.
2. **Reach the heap without calling the game.** Reading memory needs no
   decrypted code, so the strings are readable during the stinger even though
   the functions are not. The obstacle is finding them: a full scan runs at
   50-80 MB/s against gigabytes. It would need the region narrowed first, which
   is possible -- the paths cluster in about 16 KB and sit among other UI
   strings -- but it is a hunt, and hunts have cost this feature a lot already.
3. **Leave it.** Everything above is written down; the ultrawide work is
   unaffected and shipping.

The measurement that would decide between 1 and 2 has not been made, and making
it means more startups.

## The link can be redirected. Redirecting it is not enough.

The runtime route reached its end, and it reached it with the mechanism working
rather than failing, which is worth stating precisely.

What works, measured:

- The stinger's `to_legal` target is the string `^.legal_screen`, found in the
  game's own spelling by scanning the heap in rounds on four threads -- no game
  function called, so Arxan's decryption schedule does not apply.
- Exactly one pointer holds its address, and redirecting that pointer to a
  string of ours succeeds, in time, without a crash.

What does not work is any target we can name:

| Target | Result |
|---|---|
| `^.stinger` (what the .ymt mods write) | the intro video loops forever, and nothing is learned about the legal screen |
| `^.^.profile_flow_activity_sentinel.wait_for_profile` (where the legal screen goes) | black screen with only the game's cursor |

The first row said "the legal screen never appears" until rschi pointed out that
it cannot have: the legal screen comes *after* the intro video, and the loop
means the boot never got that far. The observation is silent on the question it
was supposed to answer, and reading it as a partial success was wrong. All that
run established is that a link pointing at its own state loops, which is
arithmetic rather than a bug. The .ymt mods can write it because they replace the entire flow, and
whatever ends the stinger in their version lives in the parts of the file we are
not reproducing. The second arrives at the profile flow before the boot has done
what that state expects.

So the lever is real, the correct setting for it is not known, and one of the
two experiments produced no evidence at all rather than negative evidence. Finding it
means understanding what the sentinel needs in order to complete -- the rest of
the flow graph, not one more string. That is a project, not a step.

The option ships disarmed: it reports the address and writes nothing, so turning
it on cannot break a startup.

## The original flow, from the game's own RPF

rschi extracted `data_0.rpf/data/ui/startup_data.rpf` and with it
`boot_flow/boot_launcher_flow.ymt` -- the file the mod replaces. It is RBF,
Rockstar's binary XML, so the game accepts both that and the plain XML the mod
ships.

The file itself is not kept here -- it is Rockstar's, not ours, and this
repository ships no game data. Everything read out of it is written down below,
which is what the copy was for. To look again, extract
`data_0.rpf/data/ui/startup_data.rpf` with OpenIV and take
`boot_flow/boot_launcher_flow.ymt` out of it.

This is the measurement that should have come first. It settles three things
that a day of guessing did not.

**The boot sequence, as shipped:**

```
account_picker_wrapper --failed/profile_changed/profile_unchanged-->
    ^.^.legal_screen_activity_sentinel.stinger
stinger      --to_legal--> ^.legal_screen
legal_screen --next-->     ^.^.profile_flow_activity_sentinel.wait_for_profile
wait_for_profile --next--> ^.language_screen_wrapper
```

**`^.legal_screen` really is the stinger's to_legal target.** The address I
patched first was right, and the doubt I raised about it later -- that the
stinger might use the qualified spelling -- was unfounded. The pointer-counting
build that was meant to settle it never got the chance; this file answered it in
a second and cost no startup.

**The loop is the mod's, not mine.** Its file writes `^.stinger` into that link,
which points a state at itself. Anyone using it gets the intro video forever,
which means either the mod does not work as advertised or it is never loaded at
all. Reproducing it faithfully was never going to succeed.

**And there is a better lever one step earlier.** Three links leave the account
picker and all three go to the stinger. Redirecting that single string sends the
boot straight to `wait_for_profile` -- skipping the video and the legal screen
together, and landing exactly where the legal screen would have sent it, rather
than somewhere the flow has no reason to expect.

## Solved: hook the path parser

It works. Both screens are gone, `legal_screen` never appears as an activity,
and the game boots to the menu with no file touched.

**Module `+0x2C7F9A8`** takes a link's target path as a string, splits it on
`.`, hashes each segment and writes the hashes into the caller's array. Every
link the flow follows goes through it. Ghidra would not lead there -- three
routes ended in debug infrastructure and the parser metadata has no
cross-references -- but a read watchpoint on `^.legal_screen` named it in one
run, from twelve hits across five instructions.

That changed the shape of the problem rather than the effort. A path arriving as
an argument can be replaced by a string of ours: no pointer to redirect, no
fourteen-byte budget, and no race for memory that already exists.

```
"^.^.legal_screen_activity_sentinel.stinger"
    -> "^.^.^.profile_flow_activity_sentinel.wait_for_profile"
```

**Three steps up, not two.** The first attempt used two and produced a black
screen with a cursor -- a destination that resolves to nothing. The parser's own
log said why:

```
feedback_context_switch.boot_screen_host.sign_in_flow_activity_sentinel.
account_picker_activity_sentinel.account_picker_wrapper
```

There is a `sign_in_flow_activity_sentinel` in the running flow that
`boot_launcher_flow.ymt` does not contain. The boot is extended at runtime, so
paths counted from the extracted file land one level short. That single fact
also explains several earlier calculations that were made from the file and
quietly wrong.

### What this cost, and what to keep

Everything below was built, measured and thrown away: suppressing BinkWait,
detouring Bink's exports, handing out our own function pointers from
GetProcAddress, hooking ReadFile, NtReadFile and Oodle, scanning the heap on
four threads with region priorities and a collector thread, redirecting
pointers, overwriting strings in place, and blanking scene names. Each failed
for a reason worth knowing, and each reason is above.

The two that generalise:

- **Being early beats being fast.** Every memory-scanning variant lost the same
  race, and no amount of throughput fixed an ordering problem. The hook wins
  because the parse happens when the link is followed, not when the file loads.
- **A diagnostic that cannot report its own progress is not a diagnostic.**
  Three scans stopped mid-run and the cause was read differently each time,
  because none of them logged where they had got to.

## The DLC content path, from `setup2.xml` inwards

Found on 2026-08-23, chasing the corn sack animation (see
[ideas.md](../ideas.md)). Offsets are from the module base; the Ghidra image used
here is based at `0x7FF6750A0000`.

`"setup2.xml"` is one of the very few literals readable in `RDR2.exe` **on
disk** -- `.rdata`, RVA `0x3441028`, outside anything Arxan encrypts. Four `lea`
instructions reach it, and each one lands in a different part of the same chain:

| `lea` at | in function | what it does |
|---|---|---|
| `+0xE2E307` | `+0xE2E168` | pack discovery |
| `+0xE43C8D` | `+0xE433E8` | **parses `setup2.xml`** |
| `+0xE451F5` | `+0xE4511C` | finds the `extra:/` device among the mounted ones |
| `+0xE509D1` | `+0xE50978` | per-pack state machine |

**Pack discovery**, `+0xE2E168`, takes a path and a kind:

```c
kind 0 or 2:  sprintf(buf, "%s/%s", path, "setup2.xml");
              if (exists(buf) && !already_added(this, path)) { entry.type = 1; add(entry); }
kind 1 or 3:  if (!exists(path)) sprintf(buf, "%sdlc.rpf", path);
              ... entry.type = 2; entry.flags |= 8; add(entry);
```

So a pack is recognised either by having a `setup2.xml` or by being a bare
`dlc.rpf`. Both forms end in the same list, through `+0xE2E0D8`.

**The state machine**, `+0xE50978`, drives one pack through its states, kept at
`this+0x1F0`. State 0 locates `setup2.xml` and hands it to the parser; state 1
runs `+0xE4511C`, which walks the mounted devices, finds `extra:/`, and calls the
same parser with the resolved path.

Both routes converge on **`+0xE433E8`, the `setup2.xml` parser**. That is the
door to everything else: `contentChangeSetGroups`, the change sets named there,
and eventually the `filesToEnable` list that turns one overriding animation file
on.

### Why none of the other names could be found

A scan of the whole module for `filesToEnable`, `changeSetName`,
`contentChangeSets`, `dataFiles`, `disabledFiles`, `RPF_FILE`,
`CONTENTS_ANIMATION` and `CDataFileMgr` found **none** of them, in twelve rounds
spread over two minutes of a running game. `content.xml` exists as a string
(`+0x3440D20`) but no `lea` reaches it.

That is consistent with what the boot flow taught us: these files ship as RBF,
Rockstar's binary XML, where element names are hashes rather than text. OpenIV
converts them back to readable XML on export, which is why the file the pack
contains looks like plain XML when you extract it.

Consequence for anything built on this: the intercept cannot key on a name in
the parser. It has to key on hashes, or sit at the point where a resolved
filename is used.

### The choke point: where every filename in `content.xml` is rewritten

`%PLATFORM%` is also a literal in `.rdata` (RVA `0x3440F60`), and following its
references answers the question the parser could not.

`+0xE3BAB4` runs once per pack, after `content.xml` has been parsed and before
anything is enabled. It walks every filename the pack declares and calls the same
rewriter twice on each:

```c
for each entry:
    rewrite(entry, packName, "common",     "common");
    rewrite(entry, packName, "%PLATFORM%", "platform");
```

**The rewriter, `+0xE56968`**, builds the prefixes `<pack>:/<token>/` and
`<pack>CRC:/<token>/`, tests whether the entry's filename starts with one, and if
it does replaces that prefix with `<pack>_<suffix>:/`. So

```
dlc_content_extra:/%PLATFORM%/anim/ingame/clip_amb_wander.rpf
```

becomes

```
dlc_content_extra_platform:/anim/ingame/clip_amb_wander.rpf
```

which is where the device names built at `+0xE4F310` come from.

**This is the point an intercept wants.** Every filename in the pack passes
through it, exactly once per token, with its own string object in hand, at a
moment when the structure is complete and nothing has acted on it yet.

### The layout `+0xE3BAB4` walks

Recovered from the loop bounds, and enough to edit the lists directly:

| where | what |
|---|---|
| `content+0x10` / `+0x18` | change sets: pointer and `u16` count, stride **0x90** |
| `content+0x20` / `+0x28` | a filename list, stride 0x10 |
| `content+0x30` / `+0x38` | a filename list, stride 0x10 |
| `content+0x40` / `+0x48` | a filename list, stride 0x10 |

Each change-set record carries three lists of its own, which is exactly what the
XML declares -- `filesToInvalidate`, `filesToDisable`, `filesToEnable`:

| where in the record | |
|---|---|
| `+0x10` / `+0x18` | pointer and `u16` count |
| `+0x20` / `+0x28` | pointer and `u16` count |
| `+0x30` / `+0x38` | pointer and `u16` count |

Every element is 0x10 bytes and is the same small string object used everywhere
in this engine: `char*` at `+0`, a `u16` at `+8`.

That makes a second intervention possible, and probably the better one: let
`+0xE3BAB4` finish, then walk the change sets and drop the matching element from
the `filesToEnable` list by shifting the tail down and decrementing the count.
Nothing is blanked, nothing is denied -- the file simply is not on the list of
things to switch on, and the pack's own `disabled=true` stands.

### Function offsets

| offset | function |
|---|---|
| `+0xE2E168` | pack discovery, `"%s/%s"` + `setup2.xml` |
| `+0xE433E8` | parses `setup2.xml` |
| `+0xE4511C` | finds the `extra:/` device |
| `+0xE4F310` | builds the pack's device names |
| `+0xE50978` | per-pack state machine |
| `+0xE3BAB4` | resolves every filename in the parsed content |
| `+0xE56968` | rewrites one filename |
| `+0x2609C84` | joaat -- confirmed by `hash(0, "INIT_LEVEL_WITH_MAP_UNLOADED")` |

The change-set group names are literals too, hashed once into globals at startup:
`INIT_LEVEL_WITH_MAP_UNLOADED` at `.rdata` RVA `0x343EBD8`, its hash stored at
module `+0xA47EF4`. Nothing reads that global in the dump, so whatever consumes
it was still encrypted when the image was taken.

### What the read-only run actually showed, and why the first attempt was doomed

The resolver at `+0xE3BAB4` is called **once per content source** -- 64 times in
one boot, with `content` stepping through an array in strides of `0xC8`. It is
not called once with the whole of a pack's `content.xml`, which is what the
first intervention assumed.

Of the lists it walks, only `+0x40` was ever populated, holding already-resolved
filenames. The pack prefixes in one boot to the main menu:

| entries | pack |
|---|---|
| 341 | `dlc_patchPack001_platform:/` |
| 213 | `dlc_patchPack002_platform:/` |
| 182 | `dlc_patchpack006_platform:/` |
| 91 | `platform:/` |
| 16 | `update:/` |

And there, at index 13 of a 110-entry list:

```
dlc_patchPack002_platform:/anim/ingame/clip_amb_wander.rpf
```

Patch packs mount after content packs, so anything `patchpack002` carries
overrides both the base game and `dlc_content_extra`.

**Careful with what that proves.** It shows `patchpack002` ships its own
`clip_amb_wander.rpf` -- the container. Whether that container also holds
`amb_wander@code_human_sack_wander@male_a@walk.ycd` is a separate question, and
RAGE shadows file by file: if the sack clip is not inside, `dlc_content_extra`
still wins for that one clip. The first file pulled out of `patchpack002` was
`amb_wander@code_human_wander@male@generic.ycd`, 184944 bytes -- a different clip
in the same dictionary, which settles nothing either way.

What is certain is that the search which started this was incomplete: there is a
third `clip_amb_wander.rpf` in play, and `patchpack002` carries 26 further
`anim/ingame` overrides in the same list.

What this makes clear for anything built here later: the question is never "which
pack contains the file" but "which pack is last", and the answer has to come from
the running game rather than from a file search.

## The boot flow past the legal screen

Logged on 2026-08-23 with `DumpBootFlow = 1`, from a boot that went to the main
menu and quit. Every line is a link the path parser resolved, in order:

```
input_context_switch.boot_flow_startup
feedback_context_switch.boot_screen_host.sign_in_flow_activity_sentinel
                       .account_picker_activity_sentinel.account_picker_wrapper
    [SkipIntro's substitution fires here]
^.exit_wait_for_hdr_apply
^.language_screen_wrapper_with_profile
^.force_loading_screen.check_input_mappings
^.prepare_progress_feed
exit
^.can_access_sp_check
landing_page_mp_or_sp
^.^.landing_camera_fader.landing_main.landing_filter.priority_feed_decision_sp
set_feedback_context.from_priority_feed_decision_sp_can_access_sp
sp_menu
^.^.^.^.quit_game
```

This is what the notes above were missing: the flow does not stop at
`wait_for_profile`. It continues through the HDR and language steps into
`landing_page_mp_or_sp` -- the main menu is the *landing page*, with
`landing_camera_fader.landing_main.landing_filter` as its scenery and `sp_menu`
as the singleplayer menu.

For **SkipMainMenu** that means the mechanism is the same one SkipIntro already
uses: one more entry in the substitution table, sending an earlier link straight
at whatever node starts the story. What is still missing is the name of that
node, because the run that produced this log quit from the menu instead of
entering the game. A run that clicks through into a save will parse that link and
name it.

The known trap applies here too. SkipIntro landed on a black screen twice before
the right target was found, because a node that exists in the file is not
necessarily reachable at the moment the flow is redirected.

### SkipMainMenu, and what the path syntax actually means

Three attempts, and the two failures are what taught us the syntax:

| substitution | result |
|---|---|
| `landing_page_mp_or_sp` -> `launch_sp` | black screen; the log stops at the substitution |
| `sp_menu` -> `launch_sp` | the menu's tab bar draws, nothing else; the log stops |
| `sp_menu` -> `sp_menu.launch_sp` | **works** |

The second failure was the informative one. The landing page had run -- its
scenery drew -- and only the step out of it failed, which narrowed the fault to
one transition.

**A bare name descends.** It names a child of the node the flow is standing on,
not a sibling. In the run where a player clicked Story, `launch_sp` was parsed
*after* the flow had entered `sp_menu`, so from the node that asks for `sp_menu`
the target is one level further down. The dotted paths say the same thing:
`^.^.landing_camera_fader.landing_main.landing_filter.priority_feed_decision_sp`
goes up two and then down four.

This is what the SkipIntro work never established and worked around instead, by
counting `^.` levels until something resolved.

**Verification.** With the substitution in place the flow parses
`rtp_patch_check`, `wait_for_rtp_check`, `exit`, `exit`, `scene_host.idle`,
`set_time_warp` -- character for character what it parses when a player clicks
Story. The menu is visible for a moment on the way through.

## The file device layer, and where a redirect would hook

Found on 2026-08-23 while asking whether the timer fix could ship a file instead
of patching memory. It cannot -- RPF8 is RSA-signed and no tool can write one,
which is why Lenny's Mod Loader exists at all. LML's core is `vfs.asi` and it
hooks `fiDevice`; it is not open source, but the name was the useful part.

The way in came from the `setup2.xml` code, where "does this file exist" reads:

```c
device = GetDevice(path, 1, ...);                    // +0x25ADDD4
if (device != 0 && (*(*device + 0x158))(device, path) != -1)
    return 1;
```

**`fiDevice::GetDevice` is at `+0x25ADDD4`** and dispatches on the path prefix:

| prefix | device |
|---|---|
| `memory:` | instance at `+0x2C68408` |
| `count:` | instance at `+0x2C68528` |
| `growbuffer:` | instance at `+0x2C68648` |
| `dlc` | resolved by `+0x25AC7EC` |
| `tcpip:` | instance at `+0x2C68750` |
| anything else | the mount table, `+0x25ADB54` |

Each of those instances begins with its vtable pointer, so the layout can be read
off a real device rather than guessed. One slot is already known from the call
above: **`+0x158` answers a file-attributes or size question and returns -1 when
the file is not there.**

That is what a redirect needs. Hooking `GetDevice` means deciding, per path,
where a file comes from -- which is the whole of what a mod loader does, and
would let this project undo any asset regression without Lenny's Mod Loader,
without ScriptHook, and with one line per fix.

The folder it would read from should be called `update/`, mirroring both the
game's own virtual path and what GTAIV.EFLC.FusionFix already ships:

```
update/x64/data/ui/widgets/core/countdown_timer.ymt
```

### The device vtable, so far

Three slots identified, each from a different call site:

| slot | what it does | seen in |
|---|---|---|
| `+0x48` | **Open** -- returns a handle, `-1` on failure | the open path |
| `+0xd8` | **CreateDirectory** | the directory-tree walker |
| `+0x158` | **GetAttributes** -- `-1` when the file is not there | the exists check |

`Open` returns into a stream record of 0x30 bytes: device at `+0x00`, handle at
`+0x08`, a 4 KB buffer at `+0x10`, its size at `+0x28`.

Slot `0x158` is number 43, so this is a large interface. Implementing all of it
would be a lot of work for a redirect.

**A shortcut worth testing before building any of that.** `GetDevice` takes its
path as `char*`, not `const char*`, and both call sites seen so far hand it a
writable local `char[256]`. So a hook could rewrite the path in place to a real
Windows file and let the original `GetDevice` resolve it to the local file
system device -- no vtable to implement, the game uses its own device
throughout.

Two conditions on that: the replacement path can be no longer than the original,
and it only holds for callers that pass a writable buffer. Both are checkable
before a line of the redirect is written.

### Measured: the device layer is the wrong altitude

The probe answered all three questions, and then a fourth nobody had asked.

**`GetDevice` is affordable to hook.** 60334 calls over a session, but only
0 to 8 per ten seconds once in play -- the crowd is all during loading.

**The path buffer is writable**, 1083 of 1089 samples, so a hook could rewrite a
path in place instead of implementing the 43-slot interface.

**And the widget archive does come past**, in both forms:

```
"platform:/data/ui/widgets.rpf"     -> 0x00007FF6C622BD80   (static device)
"update:/x64/data/ui/widgets.rpf"   -> 0x000001A7AA186A70   (heap device)
```

**But nothing inside an archive ever does.** 655 `.rpf` paths in one session and
not one under `widgets/`. Hooking the packfile device's `Open` at vtable `+0x48`
confirmed it from the other side: 44 calls, every one of them opening another
archive.

That is not a gap in the probe, it is how RAGE works. Once an RPF is mounted its
contents are addressed by hash through the streaming system, not by name -- which
is why OpenIV shows hashes for RPF8 entries, why widget *names* were in memory
today but never widget *paths*, and why the parser never saw a widget `.ymt`.

**So a path-based redirect cannot reach a file inside an archive at all.** Not
difficult -- excluded by the architecture. Whatever Lenny's Mod Loader does, it
does at the streaming layer; its own description says "hashed replacement files",
and `RpfStreamer` reaches for the same place with
`rage::strPackfileManager::AddImageToList` and `LoadRpf`.

That is the altitude a redirect would have to work at, and it is a bigger
subsystem than the device layer would have been.

## The asset stores, which a late dump finally revealed

The image dumped early has these encrypted; the one taken after several minutes
of play does not. That is the whole reason for `Ctrl+Alt+D` and for
`tools/check-dump.py`.

RAGE keeps a table of asset store names in `.rdata`, sixteen bytes apart:

```
+0x36700F8  ClipStore        the clip dictionaries -- where the sack clip lives
+0x3670108  AnimStore
+0x3670118  ClothStore
+0x3670128  DrawableStore
+0x3670138  DwdStore
   ...
+0x3670510  TxdStore
+0x36682E8  MetaDataStore
```

**`ClipStore`'s constructor is at `+0x2B85B0C`** and reads plainly:

```c
AssetStore(this, "ClipStore", 0x43, 1, 0x492, 0, 1, 0x3A);
*this = &vtable_at_0x366DBB8;
```

`0x3A` is 58 -- the resource version measured in the sack's own `.ycd` files, so
that argument is the version a store expects. `0x492` is 1170, which reads like
the slot capacity, and `0x43` is passed to a function that returns a string, so
it is likely the file extension this store owns.

**The base constructor is at `+0x2B84FEC`** and lays the object out: a vtable at
`+0`, `0xFFFFFFFF` at `+8`, the version at `+0x2C`, the type at `+0x30`, and at
`+0x38` a sub-object initialised with the store's name and a stride of `0x20`,
which is where the slots will be.

**Why this matters.** An asset store is the thing that answers "which archive
owns this name". Every layer above it was measured and found not to carry that:
the DLC content lists name archives only, the metadata parser never sees widget
`.ymt`, and `fiDevice` resolves archives but never their contents. This is the
altitude a closed redirect has to work at, and for the first time it is legible.

What is still needed is the store's own interface -- the slot lookup and whatever
registers a slot when an archive mounts. That is the vtable at `+0x366DBB8`.

### Inside the store: a pool, and a traits singleton

The vtable at `+0x366DBB8` turned out to be worth reading against its base
class, `+0x366DA40`, rather than on its own. Half of the base entries are one of
two stubs -- `+0x11CC10` and `+0x141854`, a no-op and a bare `ret` -- so the
diff shows immediately which twelve of the twenty-four slots ClipStore actually
implements:

```
 slot  base           ClipStore
   0   02b88e84       02b89128     override
   4   0011cc10       02bb8b34     override
   7   00eeffd8       02bb1d80     override
   9   00eec89c       02ba8fcc     override
  10   00141854       02bab380     override
  11   0011cc10       00ef3b70     override
  14   00121940       02b8f3e4     override
  17   00121940       00ee6d00     override
  20   00144ed8       02b8a168     override
  22   001e8cd4       02bb380c     override
  23   00ef1a44       02bb5044     override
```

**Most of those overrides are three lines long and forward to `this+0xA0`.**
Slot 22 is the whole shape:

```c
void ClipStore_slot22(Store *this, u32 index) {
    something();
    (*(*(void ***)(this + 0xA0))[7])(*(void **)(this + 0xA0), index);
}
```

And `+0xA0` is not another store. `FUN_7ff76c5c5184`, called at the tail of
ClipStore's constructor, is a Meyers singleton -- `_Init_thread_header`, one
static object, an `atexit` -- that parks a pointer to a single global with
vtable `+0x33BA240` there. So the layout is: **one generic store object per
asset type, holding a pool of slots, delegating everything type-specific to a
per-type traits singleton.** The store knows about slots; the traits object
knows what a clip dictionary is and how to turn bytes into one.

That is the more promising of the two for a redirect. The store answers "which
slot", but the traits object is where a name becomes data.

### The slot pool, field by field

The sub-object at `store+0x38` is initialised by `+0x2B152F0`, which is five
assignments and no logic:

```
store+0x38  P+0x00   the allocator/tag passed in by the caller
store+0x40  P+0x08   the slot array, null until first grow
store+0x48  P+0x10   a parallel byte array, one per slot
store+0x50  P+0x18   u32, 0
store+0x54  P+0x1c   the stride -- 0x20 for every store seen so far
store+0x60  P+0x28   flags, masked with 0xC0000000 on construction
```

Vtable slot 20, ClipStore's `+0x2B8A168`, reads the pool directly and confirms
what the byte array is for:

```c
slot = (P.array + index * P.stride) & ~(-(P.flags[index] & 0x80) >> 63);
++*(int *)(slot + 8);
```

That mask is a branchless null: if bit `0x80` of the per-slot byte is set, the
whole pointer collapses to zero before the increment. So **`0x80` marks a free
slot**, and **a slot's reference count lives at `+0x08`** within its 32 bytes.
This is `AddRef`.

### Found: the name lookup, and it is virtual after all

The paragraph that used to stand here said the lookup could not be in the
vtable because in RAGE it is never virtual. That was wrong for this build. It
is **vtable slot 5, `+0x28`**, it is *not* overridden by ClipStore, and every
store therefore shares one implementation at `+0x14A6EC`:

```c
int *GetSlotIndexByHash(Store *this, int *out, u32 hash)
{
    u32 e = this->buckets[hash % this->bucketCount];        // +0x80, +0x88
    int slot = -1;
    while (e != 0xFFFFFFFF) {
        Entry *n = &this->entries[e];                       // +0x78, 12 bytes each
        if (n->hash == hash) { slot = n->slot; break; }
        e = n->next;
    }
    if (slot != -1 && (slotPtr(this, slot) == 0)) slot = -1; // the 0x80 free bit again
    *out = slot;
    return out;
}
```

A chained hash map: `+0x78` an array of `{u32 hash; s32 slot; u32 next;}`,
`+0x80` the bucket heads, `+0x88` the modulus. Names never appear -- the store
speaks joaat and nothing else.

Also wrong above: the vtable does not end at 24 entries, that was where the
first dump stopped. It runs to at least 44, and slots 30, 31 and 33 are the
ones the streaming engine calls to ask an asset its size.

### Where "which archive owns this name" actually lives

`+0x9CBF65C` is a nine-line function and it lays out the whole path from a name
to bytes:

```c
store->GetSlotIndexByHash(store, &slot, hash);
if (slot != -1 && (globalTable[store->baseIndex + slot].flags & 3) == 1)
    return *(void **)slotPtr(store, slot);
return 0;
```

Three things fall out of it.

**`store+0x08` is the store's base index into a global streaming table**, not the
`0xFFFFFFFF` placeholder it looked like in the constructor. `+0x9548504`
confirms it from the other side: it takes a *global* index, asks a manager at
`+0x5A85490` which module owns it, and recovers the local index as
`global - module->baseIndex`.

**The global table is at `+0x5A85400`, eight bytes per asset**, with a two-bit
state in the u32 at `+4` where `1` means resident. Slot index plus base index
indexes it. This is the array the whole streaming engine reads -- around thirty
functions in the `+0x2B3xxxx`..`+0x2B5xxxx` cluster touch it.

**A slot is 32 bytes**: `+0x00` the pointer to the loaded asset, `+0x08` the
reference count, `+0x0C` a last-used stamp written under a `LOCK` prefix by
vtable slot 21.

So the honest answer to the question this whole chapter opened with is that the
store does **not** know which archive owns a name. It knows hash -> slot, and
the slot holds an asset once something has loaded it. The archive binding lives
one layer further down, in the other four bytes of that global table entry.

### The lever for a closed redirect

`+0x14A6EC` is the single choke point. One generic function, shared by every
asset store, taking a hash and returning a slot, called through a vtable slot
that nobody overrides. Detour it, and "this name resolves to that asset" becomes
ours to answer -- for clips, textures, drawables, metadata alike, with the
`this` pointer telling us which store is asking.

What it cannot do on its own is separate two archives that ship the *same*
dictionary name. Both hash identically, so they share one slot, and the lookup
never sees the difference; whichever archive bound the slot last has already
won by then. Whether the sack case is that case is one measurement: hook the
lookup, log the hash of the clip dictionary and how many map entries carry it.
If there are two slots, the redirect is a two-line change. If there is one, the
work moves to the global table entry and its archive binding.

### Leftovers

Two of ClipStore's overrides, `+0x2BB8B34` and `+0x2BB5044`, have no function
defined in the dump. They are reached only through the vtable, so the analyser
never found them; they need to be created by hand before they read.

### Measured: one slot per name, and the map fills with the session

Two runs, `--with-probes`, and it took both to read the first one correctly.

**Run 1, straight into a loaded save** (`SkipMainMenu` on):

```
store [45s]:  ClipStore base index 295811, stride 0x20, 10331 bucket(s)
store [45s]:  27499 entries, longest chain 11
store [45s]:  0 duplicate hash(es)
store [195s]: 27499 entries          <- identical
```

**Zero duplicates in 27,499 entries.** A name owns exactly one slot, so the
lookup cannot tell two archives apart -- by the time it runs, one of them has
already won. That closes the hook at `+0x14A6EC` as a way to choose between
archives. It stays open as a way to point a name at a *different* slot, which is
a different and smaller trick.

10331 buckets for 27499 entries is a load factor of 2.7 with a longest chain of
11, so the map is healthy and the walk is trustworthy.

**Run 2, sitting in the main menu** (`SkipMainMenu` off):

```
store [45s]:  ClipStore base index 295811, stride 0x20, 10331 bucket(s)
store [45s]:  0 entries, longest chain 0
store [195s]: 0 entries
```

Same store, constructed identically, and **empty**. So ClipStore is not built at
boot out of the archive tables of contents -- it fills when a save loads.

That correction matters, because the first run alone read as "built once at boot,
never grows" and this document said so. It could not have: both of its samples
were taken *after* the fill, 45 seconds being long enough to reach the world with
the menu skipped. What the two identical counts actually show is narrower, and
still useful: **within a running session the map does not grow**, not while
riding into a town and out again.

Where that leaves the altitude question: registration happens at session load,
which is downstream of the mount-time path rewrite `datafiles.cpp` already
performs, and upstream of anything the player does. It is a single observable
moment rather than a hot path.

### All seven name guesses missed

```
"clip_amb_wander"             -> 0xF0C3C096   not in the map
"amb_wander"                  -> 0xDB1944FF   not in the map
"anim/ingame/clip_amb_wander" -> 0xDB560D25   not in the map
"clip_amb_wander.rpf"         -> 0xCE4BCC8F   not in the map
   ... and three more, all missing
```

So a clip dictionary is **not** named after the `.rpf` that carries it. The next
candidates are not guesses: two real `.ycd` filenames were pulled out of these
archives earlier, `amb_wander@code_human_sack_wander@male_a@walk.ycd` and
`amb_wander@code_human_wander@male@generic.ycd`, and those are now in the list
with and without their extension.

Run 2 added a second miss for each, plus seven more built from real `.ycd`
filenames -- `amb_wander@code_human_sack_wander@male_a@walk` and its neighbours,
with and without the extension. All fourteen missed, but that run's map was
empty, so it proves nothing about any of them. They are untested, not refuted.

Because a hash cannot be walked backwards, a miss costs a whole play session and
teaches nothing. The probe therefore also writes every pair it walked --
hash, slot, free flag, and both halves of the streaming-table entry -- to
`%LOCALAPPDATA%\RDR2.FusionFix\clipstore-map.txt`. Any name list that turns up
later can be matched against that offline, without the game running.

And it no longer reports on a timer. It polls every five seconds and reports once
the map is non-empty, because a fixed delay measures how fast the player reaches
the world rather than anything about the game -- which is exactly how run 2 came
back empty and cost a session.

## The archive binding, found

Run of 2026-08-25, into a loaded save. The probe now waits for the map instead
of a clock, and it filled 20 seconds after the plugin loaded.

### The naming convention: the .ycd filename, without its extension

```
"amb_wander@code_human_sack_wander@male_a@walk"  -> 0xE5C896F0, slot 9584
"amb_wander@code_human_wander@male@generic"      -> 0xD45DE08B, slot 9567
```

Both hit. Both spellings *with* `.ycd` missed, as did every shortened form. So a
clip dictionary is named after the file that carries it, extension stripped --
which is what was assumed at the very start and then wrongly abandoned when the
first seven guesses, all built from the `.rpf` name, missed together.

### The slot, completed

`amb_wander@code_human_sack_wander@male_a@walk`, slot 9584:

```
+0x00  0000000000000000   the loaded asset -- null, nothing carrying a sack
+0x08  00000000           reference count
+0x0C  80000000           last-used stamp
+0x10  E5C896F0           the name hash  <-- slot to name, the reverse direction
+0x18  00008000           a size class; the neighbouring dictionary reads 00040000
```

The hash at `+0x10` matters more than it looks: the map goes hash to slot, and
this closes the loop back. Any slot can name itself.

### `stream0` is `(image << 16) | fileIndex`

The global table entry is eight bytes. The second word is `0x08000000` plus the
two-bit state, and across 27,499 dictionaries it took exactly two values --
**161 resident, 27,338 not**. The first word is the binding, and its shape falls
out of an OR across every entry:

```
0x0FFF07FF     bits 0..10   file index within the archive   (max 2047)
               bits 11..15  never set
               bits 16..27  the archive                     (max 4095)
```

Consecutive slots prove it. Reading the neighbourhood of slot 9584 by slot
number:

```
9560  083D:0C4     9576  083D:0D4
9561  083D:0C5     ...
9566  083D:0CA     9583  083D:0DB
9567  0CD0:000  <- 9584  083D:0DC   the sack clip
9568  083D:0CC     
```

One archive registers a contiguous block, file index climbing in step with the
slot. Slot 9567 breaks it: the run skips `0CB` and that dictionary is bound to a
completely different archive, at *its* file index zero.

**That is an archive override, visible in the data.** And its original binding is
not lost -- the neighbours state it. Slot 9567 should read `083D:0CB`.

### 1,388 clip dictionaries are overridden by a later archive

Counting every slot whose archive differs from both its neighbours', where those
two agree:

```
1388 of 27499 dictionaries come from somewhere other than the block they sit in
 850 archives contribute to ClipStore at all
```

The overriding archives are small and their file indices start at zero and stay
low -- `0CD3:000, 001, 002`, `0D46:000, 001, 004, 006` -- while the base archives
run to `0x832` with 1,900 dictionaries in one block. That is exactly the shape of
a patch pack: a handful of changed files, mounted late, rewriting individual
entries in place.

**Rewriting in place, not adding.** The slot count never moves and no hash is
ever duplicated. The loser leaves no entry behind -- only the gap in its
neighbours' file indices.

### What this opens

A closed redirect is one `u32` write. Set `stream0` for a slot back to what its
neighbours say it should be, after the map fills, and the dictionary comes from
the base archive instead of the patch -- no path rewriting, no list surgery, no
mount-time timing. The value does not have to be known in advance or hardcoded:
it can be derived from the block the slot sits in.

The sack clip is worth noting here. Slot 9584 reads `083D:0DC`, in sequence with
its neighbours, while `amb_wander@code_human_wander@male@generic` two slots
earlier is overridden. The shipped path rewrite in `datafiles.cpp` was active
during this run, so the in-sequence reading is consistent with it working -- but
consistent is not proof. One run with the redirect switched off would settle both
that and whether `083D` is the base archive: if slot 9584 moves to a foreign
image, the whole chain is confirmed end to end.

### And it answers the unmount question

"Can the DLC archives just be switched off" now has a number attached. For clip
dictionaries alone, 1,388 of them are supplied by a late archive. Unmounting
those does not fall through to a base version -- it removes the binding, and the
base file index the block would have used was never registered for that name.

## The A/B run: the chain is closed

Same save, same build, one line of ini apart. `DataFileRedirects = 0` skips the
data-file rewrite for one session; everything else is identical.

```
                              redirects ON      redirects OFF
slot 9583                     083D:0DB          083D:0DB
slot 9584  the sack clip      083D:0DC          0E47:000   <-- out of run
slot 9585                     083D:0DD          083D:0DD
slot 9567  generic            0CD0:000          0CD0:000
```

With the rewrite off, the sack dictionary is bound to archive `0E47` at its file
index zero, and the block it sits in skips `0DC`. With the rewrite on, it is
`083D:0DC`, in sequence with all forty-eight of its neighbours. Nothing else in
the block moves, and slot 9567 -- an override the plugin does not touch --
reads the same in both.

So, end to end and no longer inferred:

- **`083D` is the base archive**, `platform:/anim/ingame/clip_amb_wander.rpf`
- **`0E47` is the patch archive** that replaces the sack clip
- **`datafiles.cpp` is demonstrably the cause** of the correct binding, not
  merely consistent with it
- the whole path holds: name -> joaat -> map -> slot -> streaming entry ->
  archive and file index

### The fix, measured for collateral

Counting overrides across the entire store, both runs:

```
redirects OFF   1389 of 27499 dictionaries overridden
redirects ON    1388
```

**One.** And image `0E47` supplies exactly one dictionary in the whole game:

```
slot 9584   hash E5C896F0   0E47:000      total: 1
```

A one-line redirect moves one entry out of 27,499 and leaves the other 1,388
overrides exactly where the game put them. That is as narrow as the change could
possibly be, and it is now a measurement rather than a hope.

### What a store-level fix would look like now

```c
stream[295811 + 9584] = (0x083D << 16) | 0x0DC;
```

One `u32`, written after the map fills, and the value derivable from slot 9583
without knowing any of it in advance. It would need no pack names, no path
spellings, and no mount-time timing, and the same rule -- *put a slot back on the
block it broke out of* -- generalises to all 1,389.

That last part is the reason to be careful rather than eager. Most of those
overrides are the game working as intended; reverting them wholesale would undo
years of fixes along with the regressions. The value here is that reverting *one*
is now a targeted, checkable operation, which is exactly what "just unmount the
DLC archives" was reaching for and could not do.

## The store-side rebind works

Run of 2026-08-25, `DataFileRedirects = 0`, so the mount-time path rewrite was
off and the store write was the only thing acting:

```
config:   DataFileRedirects = false   <-- a fix is switched OFF
datafiles: redirects disabled -- the sack animation will be the patched one
rebind: "amb_wander@code_human_sack_wander@male_a@walk"
rebind:   slot 9584, 0E47:000 -> 083D:0DC
store:   -> slot  9584  083D:0DC        (19:15:39)
store:   -> slot  9584  083D:0DC        (19:16:39)
store:   -> slot  9584  083D:0DC        (19:18:40)
```

The probe re-reads the table three times over three minutes and knows nothing
about the write; the binding holds, and 9584 no longer carries the *out of run*
marker. **And the sack animation was correct in game.** So one `u32`, written
into the streaming table after the map fills, does what the path rewrite does.

### It is not a better fix, and it should not replace the shipped one

The advantage is real: `rebind` keys on the dictionary name and on the block
structure, where `datafiles.cpp` keys on the exact string
`dlc_content_extra_platform:/anim/ingame/clip_amb_wander.rpf`. If a future patch
moves the override to a different pack, that string quietly stops matching and
the fix dies silently. The rebind would not notice the difference.

Against that:

- **It writes into live engine state.** The path rewrite changes an input before
  anything has acted on it. Everywhere else this plugin sets inputs, and the one
  place it overrides a result -- the 2.35 bar height -- is the acknowledged weak
  spot. Adding a second is not an improvement.
- **It has a race the rewrite does not.** The write has to land after the map
  fills and before the streamer loads the asset. The guard for that -- refusing
  when the state word is non-zero -- is correct, but a refusal means no fix that
  session, and loading a save near a sack sequence is exactly when it would
  refuse.
- **It depends on more addresses**: the store instance, the streaming table, and
  seven field offsets, against the rewrite's single hooked function.

So `datafiles.cpp` stays the fix. `rebind` earns its place as an instrument.

### Where it could reach that the rewrite cannot

The timer "Message" bug was closed as out of reach because `widgets.rpf` lives in
`update_4.rpf`, a patch archive laid over the file system with no `content.xml`
entry naming individual files -- nothing for the data-file resolver to rewrite.

An asset store is a different layer, and it does not care how a file got there.
If the countdown widget is registered in a store the way clip dictionaries are in
ClipStore, then the same three lines apply to it, and the block structure states
the original binding the same way.

What that needs first is the store's global instance, found the way ClipStore's
was: xref its constructor, read the pointer the constructor is called on. The
names table at `+0x3670108` onwards lists the candidates, `MetaDataStore` at
`+0x36682E8` among them.

### MetaDataStore, found the same way in four steps

The recipe from ClipStore generalises exactly, and takes about two minutes:

1. xref the name string -- `"MetaDataStore"` at `+0x36682E8` -- to its one reader
2. that reader is the constructor, `+0x2B054DC`; it passes the name to the base
   constructor and installs vtable `+0x3668128`
3. xref the constructor to its one call site, `+0xE4820`
4. read the pointer it is constructed on

```
MetaDataStore   instance +0x59B3E00   capacity 585   stride 0x18
ClipStore       instance +0x5A9B830   capacity 1170  stride 0x20
```

**The stride differs**, and that is the one thing that would have gone wrong
quietly. Every other field sits where ClipStore's does -- base index at `+0x08`,
pool at `+0x38`, map at `+0x78`/`+0x80`/`+0x88` -- so a hardcoded `0x20` would
have read plausible nonsense out of the wrong offsets rather than failing. The
code reads the stride from `+0x54` instead, so it needed no change.

The probe is now store-generic and dumps both maps. What it asks MetaDataStore is
whether the countdown widget is registered there at all, under any of eight
spellings of `core/countdown_timer.ymt`. If one hits, the timer bug stops being
out of reach.

## The timer widget is in the store, and cannot be rebound

Run of 2026-08-25, both stores read:

```
store [clip on load]: 27499 entries, 1092 overridden by a later archive
store [meta on load]: 43436 entries,   42 overridden by a later archive
store: "core/countdown_timer" -> hash 0x16A0C629, slot 423, flag 0x02
```

**It is registered**, on the third spelling tried. So a metadata asset is named
by its path inside the archive, without the extension: `core/countdown_timer`,
not `countdown_timer` and not `core/countdown_timer.ymt`. That is a reusable
fact -- it is how every one of these 43,436 names is built.

And the block says the rebind cannot touch it:

```
slot   422   0047:026
slot   423   0047:027     <- core/countdown_timer, in sequence
slot   424   0047:028
```

Forty-eight neighbours, not one break. Archive `0047` owns the slot outright.

### Why, in one number

```
archive 0047:  457 entries, slots 384..840
```

457 is exactly the file count of `update_4.rpf`'s `widgets.rpf`, measured back on
2026-08-23 against the base game's 401. So `0047` **is** the update copy, it
registered its whole widget set as one contiguous block, and the base game's 401
files never received a slot at all.

That is the structural difference between the two cases, and it is now measured
rather than assumed:

| | sack animation | timer widget |
|---|---|---|
| what happened | one file overridden inside a block | the whole archive substituted |
| the loser | still holds its own slots | never registered |
| what a rebind has to aim at | `083D:0DC`, stated by the neighbours | nothing exists to aim at |

**So the hope recorded two entries ago is wrong.** An asset store not caring how
a file arrived is true, and useless here: the base copy is not in the store to be
pointed back at. Its file index does not exist in this address space.

What would still work is not a store trick. The base `widgets.rpf` would have to
be mounted as well, so its files receive slots of their own -- and then a rebind
could aim slot 423 at one of them. Mounting an extra archive is what a mod loader
does, and this project has ruled out competing with LML on purpose.

### A note on the override counts

The plugin reports 1092 overrides in ClipStore where an offline pass over the
same dump reported 1389. The plugin's rule is the stricter one: it requires the
two neighbours to bracket exactly one missing index, where the offline script
only required them to share an archive. The 1092 is the number to trust.

The earlier A/B result is unaffected -- 1388 against 1389 came from one script
run over both dumps, so the difference of exactly one stands whatever the
absolute figure.

## The timer bug is a placeholder, not a broken widget

Both versions of `core/countdown_timer.ymt` were already exported through OpenIV
on 2026-08-23 and sat unread. Diffed, they change the whole shape of the problem.

**The base game has no message field at all.** 2677 bytes against the update's
4926, 121 changed lines, and the update is a rework rather than a regression: it
wraps the text in a `UIPanel`, adds a `Visible` binding, swaps the background
texture, and adds a second `UIText` the base version does not have:

```xml
<Item type="UIText">
  <Name>TXT_Message</Name>
  <RawText>Message</RawText>          <- the design-time placeholder
  <MemberBindings>
    <Item>
      <MemberName>RawText</MemberName>
      <Setup><Path>timerMessageString</Path></Setup>
```

`<RawText>` is what the widget shows before a binding fills it, exactly like the
`<RawText>12:34</RawText>` on the timer beside it. The timer never shows its
placeholder because `timerString` is always set. The message field shows *its*
placeholder whenever `timerMessageString` is empty -- and the word in the file is
the literal string "Message".

**That is the entire bug.** Not a broken layout, not a missing asset: a
design-time placeholder that reaches the screen.

### What that rules out, and what it opens

Reverting to the base file would have been the wrong fix even if it had been
reachable. The base widget has no message field, so restoring it would remove a
feature to hide a typo. The update's widget is the better one; it has one string
too many.

And the fix needs no file at all. The string lives in the loaded template, and
slot 423 says where the template is. Blanking its first byte is the whole change.

What has to be established first, and the probe now asks it every pass:

- whether slot 423 is ever resident, and when -- a widget template may load with
  the set at boot or only when a timer appears on screen
- whether the literal string survives into the loaded asset, in ASCII or UTF-16,
  at a stable offset from the asset pointer

`inspect_asset` reports the slot's pointer, reference count and streaming state,
and searches the first 64 KB after the pointer page by page, every read guarded.
It writes nothing.

### The widget template is not resident at boot

```
19:49:33  slot 423 -- pointer 0x0, 0 reference(s), state 0
19:50:33  slot 423 -- pointer 0x0, 0 reference(s), state 0
19:52:33  slot 423 -- pointer 0x0, 0 reference(s), state 0
          ... the session ran until 19:55:58
```

Three fixed samples, the last at +180 s, and three further minutes of play after
it. So this says only that the timer widget is not loaded at boot -- not whether
it ever loads, which is the question. The clock-instead-of-state mistake, made a
second time one level down from where it was first fixed.

The measurement itself is sound: the sack clip went resident between passes and
was reported with a pointer, a reference and state 1. The instrument sees
residency; it was not looking when it mattered.

**So residency is now watched rather than sampled.** A second thread polls the
named slots twice a second and reports the transition, in both directions. A
widget template that exists only while it is on screen cannot be caught any other
way.

One line in that run meant nothing and should not have been printed: the sack
clip was searched for the string "Message" and duly did not contain it. The
needle now belongs to the store that has a reason to want it.

### Watched, and caught: the placeholder is in the loaded asset

```
20:02:23  slot 423 -- pointer 0x273570D5670, 1 reference(s), state 1
          "Message" (ascii) at asset+0x1E87
          "Message" (ascii) at asset+0x2287
          "Message" (ascii) at asset+0x24A5
```

The widget template loads when a timer appears and not before, which is why three
fixed samples never saw it. The literal survives into the loaded asset, in ASCII,
three times over.

Three, not one, and that matters: one of them is almost certainly `TXT_Message`,
the widget's own name, which the binding attaches to. Blanking that would break
the thing being fixed. The probe now prints 48 bytes either side of each hit as
text and hex, which is what tells a standalone null-terminated literal apart from
a name.

## ClothStore does not register in blocks, and the rebind cannot reach it

All four files from Nexus mod 1689 are registered, under the filename without its
extension, the same convention MetaDataStore uses:

```
cs_micahbell_ms1_coat_000 -> slot 38     cs_micahbell_ms1_hair_001 -> slot 67
cs_micahbell_ms1_hair_000 -> slot 87     cs_micahbell_ms1_hair_002 -> slot 77
```

But the store's shape is nothing like ClipStore's:

```
ClipStore    27499 entries   850 archives   85% consecutive pairs   4234 runs
ClothStore     467 entries    25 archives    5% consecutive pairs    445 runs
```

445 runs across 467 entries is no blocks at all. Archives are interleaved, each
one's file index still ascending with the slot number (19 of 25 strictly, and 811
of 850 in ClipStore), so registration walks each archive in order -- but here the
walks are shuffled together instead of laid down one after another.

**So the block-gap rule is invalid in this store, and the "3 of 467 overridden"
it reported is noise.** With no runs, a rule that looks for a break in a run
fires on nothing meaningful. The figure should not have been printed for a store
whose shape had not been checked, and the checking is one line of arithmetic.

Micah's cloth is therefore a third shape. Not a file overridden inside a block,
not a whole archive substituted -- a store where nothing records what the losing
binding was.

**What could still reach it is the shipped mechanism, not the new one.** `cs_`
marks a cutscene asset, and cutscene archives arrive through DLC packs with
`content.xml` entries -- which is exactly the sack's situation and exactly what
`datafiles.cpp` already rewrites. Finding the archive is the work: `deviceprobe`
logs every path the resolver sees, so the question is whether one of them carries
these four files and has a `platform:/` twin.

### The placeholder has never actually been seen

A second sighting of the loaded widget, and it reads quite differently:

```
asset+0x45   ....timerMessageString....
asset+0x187  ....isTimerMessageLow....
```

Both hits are the search term sitting *inside* another string. Those are the
binding paths, stored as plain text -- and both contain "Message" as a substring.
The three hits from the run before, at higher offsets in a differently laid out
load, were most likely the same thing.

**So a standalone literal has never been observed, and the fix as described does
not yet have a target.** The claim that "the string lives in the loaded template"
was read off a match that proves only that the *word* is present.

The next run answers it with a control rather than another guess. `12:34` is the
timer's own `RawText` placeholder, sitting in the same file beside the message's;
if `RawText` literals survive parsing as plain text then it is there. If it is
not, they do not, and the byte-sized fix does not exist in this form -- the
lever would be wherever the parser turns a literal into whatever it becomes.
`TXT_Message` and `HUD_SCORE` go along as further controls, and every hit now
says whether it stands between two null bytes or sits inside a longer word.

## GetDevice does not hand out one object per archive

The idea was that a packfile carries its own image id, which would turn every
binding this project reads -- `0C57`, `0E47`, `083D` -- into an archive name.
Dumping the first 0x80 bytes of each device the resolver returns settles it:

```
64 dumps, 33 distinct paths, 3 distinct device objects
   0x7FF6A59582D0   26 paths   (appdata0.rpf and friends)
   0x241529E8870     5 paths   (audio archives)
   0x241528E9400     2 paths
```

`GetDevice` returns the *containing* device, not a per-archive object, and
`0x0047` appears in none of the dumps. There is nothing at this layer to carry an
id, which also sharpens an older note: the resolver was known to see archives
rather than their contents, and it turns out not even to see them individually.

The mapping has to live in the packfile manager's own array, indexed by exactly
that id. Finding it is the ClipStore recipe again and wants Ghidra open.

## Found: the array that turns an archive id into an archive

`+0x2B44ADC` is four lines and it is the whole answer:

```c
packfile = ((void **)imageArray)[handle >> 16];
packfile->vtable[0x2A0](packfile, handle, buffer, 0x100, 0);
packfile->vtable[0x368](packfile, out, handle);
```

So the top sixteen bits of every binding this project reads index **one array of
real packfile objects**, each with a vtable of its own, and one of the two
virtuals fills a 256-byte buffer -- almost certainly the path.

```
image array pointer   +0x5431A20
entry                 8 bytes, indexed by handle >> 16
```

It was found without reading a single decompiled function first: scanning the
streaming cluster for a shift-by-sixteen turned up nineteen sites, and one of
them is `shr rcx,10h` followed immediately by `mov rbx,[rax+rcx*8]` and a call
through the object's own vtable. Two more sites nearby index the same way into a
144-byte-per-entry table, which is a different view of the same thing.

**This is the layer `GetDevice` does not expose.** The resolver hands back the
containing device -- 33 archive paths shared three objects -- and there is
nothing there to carry an id. One layer down, every archive is its own object.

The probe reads the objects rather than calling the virtuals: a formatting call
would be shorter and would re-enter the engine from a thread it does not know
about. For eight ids it dumps `0x100` bytes and follows every aligned word that
points at a printable, null-terminated string. `0x0047` is the anchor that pins
whichever offset holds the name, and the other seven are the ones two open
questions depend on -- `0x0C57` for Micah's cloth, `0x083D` and `0x0E47` for the
sack, whose identities are already proven and therefore check the method.

### Controlled: the literals are not in the loaded asset

```
"12:34"       is not in the first 64 KB
"HUD_SCORE"   is not in the first 64 KB
"TXT_Message" is not in the first 64 KB
"Message"     three hits, every one inside a word
```

`12:34` is the timer's own `RawText` placeholder, sitting in the same file beside
the message's. Its absence, together with a style name and the widget's own name,
says that **`RawText` literals do not survive parsing as plain text**. What does
survive is the binding paths -- `timerMessageString`, `isTimerMessageLow` -- which
makes sense: those are runtime lookup keys, while literals, style names and
widget names can all be resolved to hashes or indices while the resource is
built.

So the byte-sized fix does not exist in this form, and the three "Message" hits
were never anything but substrings of those two paths. The window has been
widened to 256 KB so that the negative cannot be confused with looking in too
small a place.

### Corrected: the overlap is the symptom, not the defect

rschi, having now seen it with a running timer and with a static one: what is
wrong is that the message *overlaps* the timer, in both cases.

That reframes the diff. The update wraps `TXT_Timer` and `TXT_Message` in a new
`PAN_TextfieldWrapper`, gives both children `HALIGN_CENTER` and `VALIGN_CENTER`
with `CONTENT_MODE_AUTO`, and gives the wrapper no stacking direction. Two
centred children in a container with no direction occupy the same place.

I first read that as a layout defect: two centred children in a container with
no stacking direction. rschi disagreed, and is right. The message should not be
drawn at all when there is no message, and the overlap is what follows from its
being drawn. The file agrees: the root panel binds `Visible` to `isVisible`, and
`TXT_Message` has no `Visible` binding of its own -- so the node stays visible,
and when its `RawText` binding yields nothing the design-time value is what
remains on screen.

So the target is unchanged after all: stop that text existing. What changed is
only that the literal is not sitting in memory as characters.

### Asking the same question of hashes

Not being there as text does not mean gone -- it means the literal became
something else while the resource was built, and in RAGE that is nearly always a
joaat. So the probe now searches for the numbers as well:

```
joaat("Message")            = 0x8A478F77
joaat("12:34")              = 0xBB773F46
joaat("TXT_Message")        = 0x534ED9AA
joaat("HUD_SCORE")          = 0x55DEA6BA
joaat("timerMessageString") = 0xEFCACA32
```

The last one is the control that decides whether the search has the right shape.
`timerMessageString` is demonstrably in the asset as text; if hashes are stored
at all, its hash should be somewhere too. If even that is absent, then hashes are
not what the literals became and the next guess should be an index into a table
rather than a value.

## Every mounted archive, by id

```
image: 4329 archive(s) mounted, 2784 named, highest id 1FFF
0047  update:/x64/data/ui/widgets.rpf
083D  platform:/anim/ingame/clip_amb_wander.rpf
0AC4  platform:/packs/base/models/metapeds_c.rpf
0AC5  platform:/packs/base/models/metapeds_cutscene_m_r.rpf
0AC7  platform:/packs/base/models/metapeds_cutscene_a_f.rpf
0AC8  platform:/packs/base/models/metapeds_cutscene_g_l.rpf
```

The name is one pointer away at `+0x68` in the packfile object, and the whole
array is now written to `%LOCALAPPDATA%\RDR2.FusionFixrchives.txt` -- 245 KB
of id, object and path, so any binding read later can be resolved without the
game running.

**The method checks out independently.** `083D` was identified as the base
game's `clip_amb_wander.rpf` by the A/B run, from nothing but a gap in a block
and a switched ini key. The game now says the same thing in words.

### Micah's archive mounts on demand

`0C57` is empty. So is every id from `0C40` to `0C70` -- that whole region is
unmounted, while ClothStore is bound to `0C57` for all four of Micah's files. So
a store can hold a binding to an archive that is not currently mounted, and a
single sweep at load time cannot name it.

The neighbourhood says what to expect when it does mount:

```
0ABC..0AC0   update:/x64/packs/base/data/metapeds/…
0AC1..0AD9   platform:/packs/base/models/metapeds_*
```

The `update:` and `platform:` copies of the same family already sit side by side.
If `0C57` turns out to be a DLC or patch twin of one of the `metapeds_cutscene_*`
archives, then Micah's cloth is **the sack's case**, and the shipped
`datafiles.cpp` rewrite is the right tool rather than anything new.

Two corrections to the sweep: the cap was `0x2000` and the "highest id 1FFF" it
reported was that cap rather than the end of the array, so it is now `0x8000`;
and the enumeration runs on every pass instead of once, because the answer only
exists while the content that needs the archive is in memory.

### The timer, closed for now

Three shapes tried and three ruled out, each by a control rather than by
argument:

| where the literal might be | result |
|---|---|
| plain text in the asset | absent -- and so are `12:34`, `HUD_SCORE`, `TXT_Message` |
| a joaat in the asset | absent -- and so is the hash of a string that *is* there as text |
| behind a pointer, atString style | every pointer followed; two-character coincidences and two savegame variable names, nothing resembling the placeholder |

What survives in the asset as text is binding paths and nothing else. The next
serious step is the parsed widget structure itself -- what a `UIText` node is
made of and which field holds its raw value -- and that is a different scale of
work from anything the sack needed. Parked deliberately, not abandoned.

## Micah's cloth, named at last -- and out of reach for a third reason

A run that included a Micah cutscene mounted the archive, and the sweep named it:

```
0C57  dlc_patchPack001:/x64/packs/base/models/component_models.rpf
```

A patch pack, sitting in a solid run of them -- `0C40`..`0C58` is all
`dlc_patchPack001:`, megadictionaries and motions and then the models. 23,175
archives were mounted by then and 3,984 of them named.

That looks at first like the sack exactly: a DLC copy winning over a base copy,
one line in `datafiles.cpp` to point it back. It is not, and the reason is one
grep:

```
0B10  dlc_RORAssetPack:/x64/packs/ped_pack/models/component_models.rpf
0C57  dlc_patchPack001:/x64/packs/base/models/component_models.rpf
0C6B  dlc_opt001:…      0C6C  dlc_patchPack002:…     0D6E  dlc_patchpack003:…
0D7C  dlc_patchpack004:…   0DDD  dlc_patchpack005:…  0E35  dlc_row_patchpack005:…
0E37  dlc_content_extra:…  0E5A  dlc_patchpack006:…  0F28  dlc_patchpack007:…
0F35  dlc_patchpack008:…   0F3A  dlc_patchpack009:…
```

**Thirteen copies of `component_models.rpf`, every one of them in a DLC pack, and
no `platform:` twin at all.** The sack's trick needs a base path to point at, and
here there is none: the archive exists only as patch layers.

So all three routes are closed, each for its own reason:

| route | why not |
|---|---|
| path rewrite, as `datafiles.cpp` does | no `platform:` twin of `component_models.rpf` exists |
| slot rebind, as the sack proved | ClothStore registers in no blocks, so nothing states the original binding |
| revert the whole archive | it contributes 146 cloth files alone, and models besides -- the widgets.rpf trap |

### Where the pre-patch files almost certainly are

The base game's cloth for these peds comes from the `metapeds_*` family, and one
of them is `platform:/packs/base/models/metapeds_cutscene_m_r.rpf` at `0AC5`,
contributing 30 cloth files. `m_r` is the alphabetical range that contains Micah.
Before `patchPack001` shipped its `component_models.rpf`, that is where
`cs_micahbell_ms1_hair_000` will have come from.

Nothing in the store records it, because a name owns one slot and the loser
leaves no trace. What would settle it is the archive's own table of contents:
`0AC5` is a mounted packfile object with a vtable, and one of its virtuals --
`+0x2A0`, seen at `+0x2B44ADC` -- turns a handle into a 256-byte string. If the
entries of a mounted archive can be enumerated, the file index of the pre-patch
copy is readable, and then the rebind has the target it lacks.

That is a new subsystem and a fair amount of work, and it is the honest next step
rather than a fourth guess. Worth it: rschi confirms the hair is visibly wrong in
the cutscene, so the fix would be worth having.

## Measured: how much of the game the update layer actually is

Tomasak's suggestion -- switch the DLC archives off, since updates are mostly
about online -- can now be checked rather than argued about, because there are
three store maps and 3,984 named archives to check it against.

```
ClipStore       27499 assets:  base 85%   update  0%   dlc 15%
MetaDataStore   43436 assets:  base 11%   update 72%   dlc 13%
ClothStore        467 assets:  base 55%   update  0%   dlc 45%
```

**Seventy-two per cent of all metadata comes from the update layer**, against
eleven from the base game. That layer is not an addition to the game, it is most
of it. Cloth is nearly half DLC.

The premise deserves a fair test on animations, where the online content is at
least named as such. Splitting the DLC-supplied clip dictionaries by whether
their archive looks like multiplayer -- an `mp` in the filename, a lobby -- which
is a heuristic and not a measurement:

```
4195 dlc clip dictionaries:  942 online-looking, 3253 not  (78% not)
```

And the largest of the ones that are not:

```
167  clip_cnv_camp.rpf        [patchPack001]   camp conversations
132  clip_veh_driveby.rpf     [patchPack002]
113  clip_mech_skin.rpf       [patchPack001]   skinning animals
110  clip_mech_cover.rpf      [patchPack002]
 69  clip_veh_horseback.rpf   [patchPack002]
 63  clip_script_story.rpf    [patchPack001]   story missions
 62  clip_amb_camp.rpf        [patchPack001]
```

So the true part of the idea is that `clip_mp_*` archives exist and are separated
by name. The untrue part is that they are what the packs mostly carry. Patch
packs ship story animations, camp conversations, skinning, cover, wagons,
horseback -- and, twice over in this session's own findings, the broken sack
carry and Micah's broken hair.

Which is the argument for the per-asset repair and against the blunt instrument,
now with numbers behind it.

## The mount loop, which explains every binding this project reads

`+0x2B3DED8` is where an archive's contents enter the streaming table, and it
settles the format outright:

```c
count = packfile->vtable[0x280](packfile);
for (i = 0; i < count; ++i) {
    imageId = packfile->vtable[0x1D8](packfile);
    handle  = (imageId << 16) | i;
    if (!packfile->vtable[0x340](packfile, handle)) {
        a = packfile->vtable[0x290](packfile, handle);
        b = packfile->vtable[0x298](packfile, handle);
        register(&streamTable, ..., handle, ...);
    }
}
```

So a binding is `(image << 16) | i`, and **`i` is nothing more than the entry's
position in the archive's table of contents**, counted from zero. Every reading
this project has done -- the blocks, the gaps, the A/B run -- was decoding it
correctly, and now the code says so rather than the evidence implying it.

Along the way, the packfile interface:

```
+0x1D8   this archive's image id
+0x280   how many entries it has
+0x290   two per-entry values, presumably size and offset
+0x298
+0x2A0   format a name from a handle, into a 256-byte buffer
+0x318   a name or path from a handle
+0x340   a per-entry predicate, true meaning "do not register"
```

`+0xBFBACB4` is the base constructor for anything that occupies an image slot: it
stores the id at object `+0x08` as a `u16`, claims the first free slot in the
array when asked for `-1`, and the array's length lives in `DAT_+0x1C67A6C`.

### What this gives the cloth problem

The rebind lacks one number: the entry index `cs_micahbell_ms1_hair_000` had in
`platform:/packs/base/models/metapeds_cutscene_m_r.rpf` before `patchPack001`
took the name. That index is a position in that archive's table of contents, the
archive is mounted, and `+0x2A0` turns a position into a name.

Enumerating it is therefore a loop of `count` calls -- but they would be **calls
into the engine**, which nothing in this plugin has done yet. Everything so far
reads memory or hooks a function and lets the game call itself. A formatting
function on a mounted archive is about as safe as such a call gets, and it is
still a different category of risk and wants deciding rather than assuming.

The alternative is to find the table of contents as a structure and read it
directly. The packfile objects were dumped for four archives and the anchor did
not fire -- 457 appears nowhere in `0x0047`'s first `0x200` bytes -- so the entry
count is either further in or not stored as a plain `u32`. What is visible: the
short name inline at `+0x48`, the full path one pointer away at `+0x68`, and the
image id at `+0x08`.

## The first engine call: the gate held, the guess did not

```
toc: 0C57 confirms its id and reports 1257 entries
toc: 0C57 done -- 0 of 1257 entries named, 0 fault(s)
toc: 0AC5 -- reports 0 entries, which is not believable
```

**Nothing crashed**, and the safeguard that mattered did its job: `+0x1D8` was
called first and answered `0x0C57`, the id the object had been looked up under,
so the object and the calling convention are right. The count is credible too --
the highest index ClothStore knows for this archive is `0x417`, comfortably
inside 1257.

What is wrong is the assumption about `+0x2A0`. Twelve hundred calls, no faults,
not one byte written. Re-reading the call site it came from shows why:

```c
(**(code **)(*plVar2 + 0x2a0))(plVar2, handle, local_108, 0x100, 0);
(**(code **)(*plVar2 + 0x368))(plVar2, param_2, handle);
return param_2;
```

The caller returns `param_2`, built by `+0x368`, and `param_2` is not a character
array -- both `+0x318` and `+0x368` take an out-parameter of some other shape,
most likely a `rage::atString`. `+0x2A0` only fills a scratch buffer on the way.
Reading a function's arguments off one call site is not the same as reading its
body, and this is what that shortcut costs.

`0AC5` reporting zero entries points the same way: it is probably not the same
class at all, and `+0x280` means something else there.

Both are answered by one cheap thing, which the probe now does: log the vtable's
address and the three slots' addresses, so the functions can be decompiled from
their bodies instead of inferred from their callers. The name loop drops from
`count` calls to eight while that is unknown.

## The archive's entry table, read out of four instructions

Logging the vtable was the right move: both archives share `+0x3613AB0`, and this
time `0AC5` reported 291 entries rather than 0 -- last run it simply had not
finished mounting.

`+0x2A0` turned out to be a base-class stub. It clears the buffer and then looks
for a slash in it, ignoring the handle entirely, which is exactly why 1257 calls
wrote nothing. `+0x318` is another stub that zeroes an out-structure. Neither
names anything.

`+0x368` does, and it is four instructions:

```asm
mov   rax, [rcx+0x78]      ; the entry table
movzx r8d, r8w             ; i = handle & 0xFFFF
add   r8, 0x0C
lea   rcx, [r8+r8*2]       ; *3
mov   rcx, [rax+rcx*8]     ; table + i*24 + 0x120
mov   [rdx], rcx
```

So **entries are 24 bytes and begin at `table + 0x110`**, where `table` is the
packfile's `+0x78`. `+0x290` reads a `u32` at entry `+0x00` and `+0x298` a `u64`
at entry `+0x08`, which agrees exactly.

### Which makes the engine call unnecessary after all

RPF8 keeps hashes rather than names -- it is why OpenIV shows hashes for these
archives, noted here long ago and not connected to this until now. There are no
strings to enumerate.

That turns out not to matter. An asset store is keyed by joaat as well, and the
four hashes wanted were logged the first time ClothStore was read:

```
cs_micahbell_ms1_coat_000  0x016D243F     cs_micahbell_ms1_hair_001  0x8505479B
cs_micahbell_ms1_hair_000  0xD713EBC7     cs_micahbell_ms1_hair_002  0xB79EACDD
```

So the entry index can be found by scanning the table for a number -- **a plain
memory read, no call into the engine at all.** The probe now walks every `u32` of
every entry, because which word of the 24 holds the name hash is not yet known
and the offset it turns up at is part of the answer.

And it checks itself: those same four names sit in `0C57` at indices already read
from the streaming table, `00A`, `26E`, `36C` and `417`. Finding them there by
hash confirms the layout before any weight is put on what `0AC5` says.

## Found: the entry indices Micah's cloth had before the patch

The self-check first, because nothing rests on the rest of it otherwise:

```
0C57:00A +0x00  cs_micahbell_ms1_coat_000   (streaming table says 00A: match)
0C57:26E +0x00  cs_micahbell_ms1_hair_001   (match)
0C57:36C +0x00  cs_micahbell_ms1_hair_002   (match)
0C57:417 +0x00  cs_micahbell_ms1_hair_000   (match)
```

Four for four. The same indices arrived at twice by wholly separate routes -- the
streaming table on one side, a scan of the archive's own entry table on the other
-- and the name hash sits at entry `+0x00`.

And the base archive still has all four:

```
0AC5:001  cs_micahbell_ms1_coat_000
0AC5:09C  cs_micahbell_ms1_hair_001
0AC5:0D6  cs_micahbell_ms1_hair_002
0AC5:0F4  cs_micahbell_ms1_hair_000
```

Those are the numbers the rebind has been missing since ClothStore turned out to
have no blocks to read them from.

### One loose end, handled rather than hidden

`cs_micahbell_ms1_hair_001` matches **two** consecutive entries in both archives:
`26E`/`26F` and `09C`/`09D`. RPF8 hashing a name without its extension would
explain that -- two files, one name, two entries. In the patch archive the
streaming table picked the first of the pair, so the first is what the base
archive's rebind targets too.

That is an analogy, not a measurement, and it is the only step in this chain that
is. The probe now logs all 24 bytes of every hit so the pair can be told apart if
the wrong one ever turns out to have been picked.

### The fix

Four explicit rebinds, each refusing unless the slot still reads archive `0C57`,
is unloaded, unreferenced and not free, and each read back after writing:

```
cs_micahbell_ms1_coat_000   0C57:00A -> 0AC5:001
cs_micahbell_ms1_hair_000   0C57:417 -> 0AC5:0F4
cs_micahbell_ms1_hair_001   0C57:26E -> 0AC5:09C
cs_micahbell_ms1_hair_002   0C57:36C -> 0AC5:0D6
```

The refusal on `from_image` matters beyond this session: if a later patch moves
the override into a different pack, this stops instead of writing a stale answer
over a newer one.

## The timer, thought through once more

Two things were re-checked rather than re-argued.

**The base widget archive is not mounted.** Earlier this was inferred from an
unbroken block; `archives.txt` now says it outright -- the only archive in the
whole image array with `widget` in its path is `0047`,
`update:/x64/data/ui/widgets.rpf`. The base copy exists on disk and is never
mounted, because the update copy shadows it, and a rebind can only aim at
something that has an image id.

That is worth stating because the *shape* of the objection changed. Swapping
`widgets.rpf` wholesale was rejected on collateral: 202 files differ and 137 have
no base equivalent. A rebind touches one slot and would have had no collateral at
all -- so that objection had stopped applying, and only the mounting one still
holds. It happens to be sufficient.

**And all three searches for the placeholder looked in the same place.** 64 KB
from the asset pointer, then 256 KB, then following absolute pointers out of that
window. They found the binding paths, so strings do live there. What they
establish is that the literals are not *there* -- not that they are nowhere.

A compiled `.ymt` need not be one contiguous allocation, and RAGE resources
commonly address their own parts by offset rather than by pointer, which a
pointer scan discards as too small to be an address. Three negatives in one
neighbourhood are one negative.

### The experiment that would settle it

Sweep the whole address space for a standalone `12:34`.

It is the timer's own `RawText` placeholder, sitting in the same file beside the
message's, and it is short but rare. If it exists anywhere in the process, then
`RawText` literals survive as text after all and whatever region holds it is the
structure to work on. If it exists nowhere, they do not survive in any form this
approach can reach, and the whole direction is closed rather than merely
unproductive.

Either answer ends a line of enquiry, which is more than the last three runs
managed. It reads only, skips executable images, and stops after 6 GB or 30
seconds rather than scanning until something gives.

### The sweep found it

```
sweep: standalone "Message" at 0x15C43544841  (private)
sweep:   EL...Font....$title.........Message.... ....rage__LayoutParamInstanceAsset
sweep: standalone "timerMessageString" at 0x15C43544941  (private)
sweep:   ........RawText.............timerMessageString.........PATH_RELATIVE
```

`Font`, `$title`, `Message`, `RawText`, `timerMessageString`, `PATH_RELATIVE` --
element and value names straight out of `core/countdown_timer.ymt`, in a private
allocation of their own, `0x100` bytes apart and nowhere near the loaded asset.

So the one-byte fix does exist. Three searches had established only that it was
not in the neighbourhood they all shared, which is what a fourth question asked
of the whole address space was for.

**The anchor is what makes acting on it safe.** The sweep turned up five
standalone copies of `Message`: two in mapped regions, two beside
`fwuiInputMessageAccept` and `fwuiInputMessageBack`, and this one. Blanking by
that word alone would hit input hints. `timerMessageString` occurs where this
widget's binding is, so the search anchors on the rare string and walks back a
bounded `0x400` for the placeholder in front of it.

The write is one byte, restores page protection afterwards, and reads back before
it is believed. It stays behind `RDR2FF_PROBES`: the search is bounded and the
write is minimal, but nobody has yet watched it change anything on screen, and a
fix nobody has seen work is not a fix.

### The first write, and why its result said nothing

```
21:51:24   the countdown appears, slot 423 goes resident
21:51:33   timer: placeholder blanked
21:51:40   the session ends
```

Exactly one candidate, 256 bytes in front of the binding, written and read back.
And the word was still on screen -- which establishes nothing at all, because the
widget was already drawn nine seconds before the write and the session ended
seven seconds after it.

Three explanations fit that observation equally well: the write was too late for
this instance, the block is a parse-time copy nothing draws from, or the fix
works and nobody looked afterwards. An experiment whose failure and success look
identical is not an experiment.

### Writing something visible instead

A research build now writes `ZZZZZZZ` over the placeholder rather than emptying
it. Same seven characters, same terminator, and the outcome stops being a matter
of interpretation:

- `ZZZZZZZ` on screen -- this block is what gets drawn, the lever is right, and
  emptying it is the fix
- `Message` still on screen -- the block is a leftover and this whole direction
  is closed, not merely unlucky

Emptying it stays what a shipping build would do. It is simply the worse thing to
test with, and the first run demonstrated that by producing an ambiguous negative
where a marker would have produced an answer.

The sweep also moved from a minute to fifteen seconds and now keeps looking every
thirty rather than stopping at the first success, since whether that block is a
surviving template or something re-parsed per use is still unknown.

### The run that found nothing, which was the useful one

```
21:55:21   the sweep starts
21:56:15   timer: nothing to blank yet, attempt 1
21:56:30   slot 423 goes resident
21:56:44   the session ends
```

No anchor at all. Last time the widget went resident at 21:51:24 and the sweep
found the block nine seconds later; this time the sweep ran before the widget
loaded and found nothing. **So the block is created when the widget loads.** It
is not a boot-time leftover, which is the first good news this line of enquiry
has produced.

It also sharpens what the earlier failure means. That write landed while a
countdown was on screen and the text did not change. A string read once per frame
would have changed. So the widget reads it **when it is built** and keeps its own
copy, and editing the template after the instance exists cannot do anything.

And the sweep took 54 seconds -- a byte-at-a-time comparison over a gigabyte --
which is far too slow to land between "the widget loaded" and "the countdown is
up". That is now `memchr` on the first byte, and the pass reports its own
duration so this cannot be guessed at again.

### The differential

The target is no longer the template but the instance's copy, and the way to find
an address that appears when a countdown does is to list them all, repeatedly.
Every pass now logs every standalone `Message` in every private region with its
surrounding context, and the pass runs every twenty seconds.

Whatever address is absent before a countdown and present during one is the copy
the widget actually draws from.

### The differential, and the answer

Every standalone `Message` in the process, listed pass after pass. Without a
countdown, five, and always the same five:

```
...UI_EVENT_CHANNEL_STARTUP....Message....fwuiInputMessageAccept
...tile_selected...............Message....fwuiInputMessageAccept
...BuyPrompt...................Message....fwuiInputMessageAccept
...back........................Message....fwuiInputMessageBack
...back........................Message....fwuiInputMessageBack
```

With one up, six, and the extra one is in a different region entirely:

```
0x23F63527B4C   ..............................Message.?...GKc?...p..c?
```

No element names around it -- no `RawText`, no `PATH_RELATIVE`, nothing that
reads like the source file. Just the string, and then bytes with `3F` in the high
positions, which is what floats near 1.0 look like. **That is a live UI object
holding its text beside its layout numbers**, and it is what gets drawn.

So the whole sequence explains itself. The block that reads like the `.ymt` is
the template; the widget copies the literal out of it when it is built; and every
one of the three writes went to the template *after* the instance already had its
own copy. The writes were correct, the target was not, and "still says Message"
was the same observation each time for the same reason.

**The rule for finding the live one is exclusion, not an anchor.** There is no
rare string beside it. The five constants are input hints and carry
`fwuiInputMessage` within the next 64 bytes; what does not, while the countdown
widget is resident, is the copy being drawn. Every hit is logged either way, with
its context and which of the two it was judged to be.

### Every shape of the string, overwritten, and nothing changed

The last run got the timing right and the coverage wrong, and it still says
something. With a countdown on screen, three placeholders were found and written:

```
0x…3F3D8841  (ascii)   .Font....$title.........Message....rage__LayoutParam…   the template
0x…ECEDFD9C  (ascii)   v.... ..v.....8.........Message.v...............v...   a live copy
0x…ED5C1B90  (utf-16)  .uJ.v.......v...p.\.v...M.e.s.s.a.g.e...............   a wide copy
```

All three became `ZZZZZZZ`. The screen kept saying MESSAGE.

And `MESSAGE` in capitals is not in the process at all, in either width -- so the
uppercasing happens when the text is drawn, not when the widget is built. That
was worth checking: it had been assumed rather than tested, and the assumption
happened to be right for once.

**So the drawn text is not read from a string at draw time.** Template, narrow
copy and wide copy are all live in memory, all say something else now, and the
widget does not care. What it draws was fixed earlier -- laid out into glyphs, or
cached in some form that no longer resembles the characters.

### What would be needed, and what this cost

The remaining move is the one named hours ago and avoided since: the parsed
widget structure itself. What a `UIText` node is made of, which field holds its
text, and what function sets it. That is real reverse engineering of a UI class,
not a string search, and it is a different scale of work from anything the sack
or Micah's cloth needed.

One honest note on this evening's method. Seven runs went into this, and four of
them established nothing because the write and the observation never lined up --
too late, too early, the pass timing out, the session ending first. The one that
finally lined up took two minutes of standing still with a countdown on screen.
An experiment that needs a four-minute scan to catch a moment is the wrong
experiment, and noticing that earlier would have been worth more than any of the
four ideas about where the string might be.

The scan is also still only covering half the address space: four needles made a
pass four times slower, and it now stops at its budget with 4 GB of about eight
searched. One `memchr` for the common first byte, then checking all four
candidates at each hit, would restore full coverage at the old speed. Worth
doing before this is ever picked up again, and not worth another run tonight.

## The transition jumps, located

Play session of 2026-08-26, shipping build. rschi reported jumps at five moments:
one entering a cutscene at 10:34 (plural -- "Sprünge"), and one leaving at each
of 10:36, 10:41, 10:46 and 10:51.

Asking the log for every step of more than one degree **while a ramp is running**
returns nine events and nothing else:

```
10:34:19.728  w 0.2151   46.9362 ->  44.5924   (-2.34)
10:34:19.799  w 0.2937   43.0602 ->  45.7353   (+2.68)
10:34:19.869  w 0.3704   44.9160 ->  41.0192   (-3.90)
10:34:20.587  w 0.9419   29.4827 ->  38.0587   (+8.58)
10:34:20.863  w 0.9998   37.3534 ->  28.6527   (-8.70)
10:36:16.056  w 0.4883   45.2526 ->  34.5963  (-10.66)
10:41:30.137  w 0.8111   41.2829 ->  32.4362   (-8.85)
10:46:18.780  w 0.4910   45.2194 ->  34.5709  (-10.65)
10:51:08.517  w 0.4589   45.6110 ->  34.8795  (-10.73)
```

Five reports, five timestamps, to the second -- and the entry, where he wrote of
jumps in the plural, is the one that has five of them in a row. The log
reproduces every observation and produces no others.

### What it is, and what it is not

**It is not the ramp.** The ramp itself is smooth in both directions, in hundredth
of a degree steps:

```
w 0.0810  fov 38.5739        w 0.0136  in 49.4379
w 0.0433  fov 38.9323        w 0.0271  in 49.2614
w 0.0001  fov 39.3731        w 0.0406  in 49.0816
```

**It is not the overlay.** The cover stays in `COVER` mode for the entire session
with `size 1.0` and `pos 0.0`; it never switches at a transition.

**It is the incoming value.** The camera the game hands us jumps by eight to
eleven degrees while the bars are between 46% and 81% retracted -- the game cuts
to a different camera in the middle of its own bar animation. Our output between
those events is continuous; the discontinuity arrives from outside.

One detail beside it is worth keeping: at `10:36:15.708` the per-slot tracker
starts from `0.0000`, meaning the rendered camera changed identity at the very
start of the ramp-out, and it changes again mid-ramp. So there are two identity
changes per exit, not one.

### The question that is still open

Whether this is visible *because of* the correction or merely visible *during* it.
Both cameras are scaled by the same factor at the same weight, so the proportion
of the cut should survive unchanged -- which argues that the jump exists in the
unmodified game too and the bars simply draw the eye to it.

That is an argument, not a measurement, and the measurement is the same shape as
the one that settled the sack: the same transition with the correction switched
off, compared frame for frame. Nothing should be changed in the correction until
that has been done.

## The entry alternation, and a correction to my own reading of it

Run of 2026-08-28, with the refresh rule in. rschi reported jumps entering a
cutscene at 23:11 and leaving one at 23:12, and something at 22:49 under the
manual cinematic camera.

**The exits are quiet.** The standard query -- steps over a degree while a ramp
runs -- returns nothing at either 23:11 or 23:12, where the previous session had
one at every reported time. His own words agree: normal cutscenes seemed better.

**What is at 23:11 is not a ramp fault.** Slot 25 alternates every ten
milliseconds at full weight:

```
23:11:00.560  slot 25  in 51.2820 -> 30.3153
23:11:00.571  slot 25  in 30.3153 -> 51.2820
23:11:00.571  slot 25  in 51.2820 -> 30.3153
```

I first read `30.3153` as our own value corrected twice. It is not, and the frame
before says so:

```
23:10:59.312  CUT  slot 6  in 40.0000 -> 30.3516  decision CORRECT
```

`30.3153` is the correct correction of an authored `40.0000`. So the alternation
is two *different cameras* landing in the same slot -- one authored at 51.2820,
one at 40.0000 -- each corrected faithfully to 39.32 and 30.32. The nine degrees
that swing back and forth are two real camera states, not one value mishandled.

Which matters for whether it is ours at all: in the unmodified game the same
alternation would run between 51.28 and 40.0, a swing of 11.3 degrees. Corrected,
it is 9.0. The correction makes it slightly smaller, not larger.

**And `skip-2nd` is right not to catch it.** That rule requires the second write
to *be* our own value coming back, a condition added on 2026-08-21 after waving
a genuinely different camera through cost a frame. Two real cameras are not that
case. Its comment also names the 22:49 symptom exactly -- the manual cinematic
camera flickering right after its cut.

**Nothing is being changed in `fov.cpp` for this.** The refresh rule is still
under evaluation and appears to have worked; a second change on top of it would
mean the next session cannot say which one did what. That is how the timer
investigation lost four runs, and it is not worth repeating for a symptom whose
cause is not yet established as ours.

## Could this plugin serve its own files? A first look, and where it stops

The question is narrow on purpose: not a replacement for Lenny's Mod Loader, only
a way to deliver the handful of files a bundled fix would need -- the category
measured to be out of reach otherwise, where a patch replaced a base file rather
than overriding it.

**Two things already in hand argue that it is possible.** The engine serves loose
files: `common:/shaders/db/cloth_default.sps` resolves to a device object at a
*module* address, a static object rather than a heap packfile, so a local-file
device exists and does not have to be invented. And the whole chain from a name
to an archive is mapped -- joaat, slot, `(image << 16) | index`, the packfile
array at `+0x5431A20`, the mount loop at `+0x2B3DED8`.

**Two designs follow from that.** Register as an archive of our own, using the
base constructor at `+0xBFBACB4` which already claims the first free slot -- and
then `rebind` points a name at it, with nothing new needed downstream. Or, much
smaller, intercept one archive's read for one index and answer from our own file.

### What the cheap check settled, and what it did not

```asm
+0x290:  mov eax,  [table + i*24 + 0x110]        ; u32 at entry+0x00 -- the name hash
+0x298:  movzx eax, byte [table + i*24 + 0x116]  ; a byte at entry+0x06
```

So the two per-entry accessors used at mount return the name hash and a single
byte, not a size. And `+0x9548504` shows the sizes the streamer works with coming
from the *module's* vtable at `+0xF0` and `+0xF8` -- from the asset store, not
from the archive entry.

Which means the check did **not** answer the question it was meant to. Whether
entries are compressed or encrypted individually depends on the read path, and
the read path is not identified. That is the real work, not a session's worth.

### The cheaper move, and it is not more reverse engineering

Reverse-engineering LML would answer it, and part of that is defensible: which
game function it hooks is a fact about RDR2, not about LML, and is as much ours
to find as anyone's. Copying its implementation is not -- it is closed source,
this project is GPL-3 and public under the FusionFix umbrella, and the RDR2
modding scene is small enough that everyone involved knows everyone.

But the honest observation is that neither is necessary. Up to here the questions
were "what does the game do", and measuring them ourselves was right. From here
the question is "what format is a file in", and format knowledge is the thing a
modding scene shares freely. Asking iAbokai, Tomasak or Lenny whether RPF8
entries are individually compressed is a two-sentence answer for someone who has
built one, and several sessions for this project to derive.

### Lenny's Mod Loader was looked at, and not disassembled

Its licence says so outright:

> You may not reverse engineer, decompile, or disassemble the Software.

That settles it for this project. German law does carve out decompilation for
interoperability, and does so in a way a licence term cannot simply waive -- but
the carve-out only applies where the information is not otherwise readily
available, and here it plainly is: the people who build these tools are in the
same Discord as this project's own reports come from. A right that exists is not
a reason to use it when asking works.

**What the shipped documentation says, which is just reading:**

```ini
LogRpfInit=false
DisableStreamFolder=false
DisableReplaceFolder=false
```

`LogRpfInit` puts the intervention at **RPF initialisation** -- mount time, the
loop already mapped at `+0x2B3DED8`. And the loader distinguishes two things a
mod can do: `replace`, which substitutes an existing archive entry, and `stream`,
which adds new files. The binary is called `vfs.asi`.

**That sharpens the gap precisely.** `rebind` already points a name at a
different entry, at mount time, in the same place. What it cannot do is make a
*loose file on disk* addressable as an entry in the first place. The distance
between this plugin and what a bundled fix would need is exactly `replace` --
not a loader, not a manager, not the stream side, and not anything to do with
mods a user installs.

## What a mod loader hooks, observed rather than read

Run of 2026-08-29, research build with Lenny's Mod Loader temporarily installed
and removed afterwards. The scanner walks RDR2.exe's 191,762 function starts from
its exception directory, checks which begin with a jump, and names the module the
jump lands in. Nobody's code was read; a running process was measured.

**Four functions, in two waves:**

```
20 s in    vfs.asi   RDR2.exe +0x25F6314   +0x25F64A4
60 s in    vfs.asi   RDR2.exe +0x25F6314   +0x25F64A4   +0x2BAB690   +0x2BAB784
```

Two of them appear only between the first and second scan, which is the whole
reason the scan repeats. A single pass at twenty seconds would have found half
the answer and reported it as the answer.

**And they sit on two different layers.**

`+0x25F6314` resolves a path to a device -- it calls `FUN_7ff76BFEE1BC(path,
&device, &flags)` and hands off to an opener. That is the file layer, and it is
where a loose file on disk can be substituted for an archive entry.

`+0x2BAB690` is an asset-store method. It takes `(store, slot, request)`,
computes `*(int *)(store + 8) + slot` -- the store's base index plus the slot,
which is the streaming-table address this project has been reading all week --
and loads the resource. **That is the same layer `rebind` works at**, at the
moment the load actually happens rather than when the binding is set.

Two layers, and the loader's own ini names them: `DisableReplaceFolder` and
`DisableStreamFolder`.

**It registers no archive of its own.** The image array holds the same packfiles
with and without the loader, so it does not appear as a mounted archive and does
not need to. It hooks.

### What that means for a bundled file of our own

The question was where a fix would have to intervene to deliver its own data, and
this answers it: the store's load function, `+0x2BAB690` and its neighbour. Our
`rebind` already changes *which entry* a name resolves to; substituting the data
itself belongs one step later, where the entry is turned into bytes.

That is a considerably smaller target than "build a mod loader", and it is now a
named address rather than a direction.

### Two things this run also corrected

The ten redirects reported under `<unmapped>` are **ours**. MinHook places its
trampolines in memory belonging to no module, and the sources are all familiar:
`+0xE3BAB4` the data-file resolver, `+0x25ADDD4` GetDevice, `+0x25DD50C` the
metadata parser. Worth labelling properly rather than leaving as a puzzle.

And the archive enumeration reported 64 "new" names that are settings strings --
`AudioMusicLevel`, `ConfigOnlineServices` and the like. The `+0x68` pointer this
project reads as an archive path is not a path for every object in that array, so
some entries are named from whatever string happens to sit there. It has not
mattered yet because every id looked up so far was a real packfile, but the count
of "mounted archives" is inflated by it.

## File provider, milestone one: reached

Run of 2026-08-29. ClipStore's slot 10 hooked at `+0x2BAB380`, reads only.

```
assetload: ClipStore's place-resource hooked at +0x2BAB380
assetload: watching ClipStore slot 9584 for "amb_wander@code_human_sack_wander@male_a@walk"
assetload: <-- THE SACK CLIP  store 0x7FF7ABEEB830  slot 9584  from 083D:0DC
```

The riskiest assumption in the plan holds. We are called at the moment an asset
is placed, the slot comes with the call, and the sack clip was seen arriving
bound to `083D:0DC` -- the archive this plugin's own fix assigned it. And
`0x7FF7ABEEB830` is arithmetic rather than coincidence: module base plus
`0x5A9B830` is ClipStore, so the first argument is the store object.

### And one thing is not what was assumed

The third argument is **the same address on every call** -- `0x007C91EFF7E0`
across dozens of placements. That is a slot in the caller's frame, not the
resource. The helper it is handed to says what it holds:

```c
FUN_7ff76c593C28(out, descriptor, flag) {
    asset = *(void **)(*descriptor + 8);
    *out  = asset;
    ...
}
```

One dereference, plus eight bytes, and there is the asset that ends up in the
slot. **So by slot 10 the asset already exists as a constructed object, not as
bytes.** The place is right for redirecting -- which the streaming table already
does better -- and too late for supplying data.

Which is worth having learned at this price. The milestone was built small
precisely so that a wrong assumption would cost one evening instead of a
fortnight, and it did its job by breaking one.

### Milestone two, now pointed somewhere

The probe follows the descriptor inside the detour and logs the container, the
asset pointer and the container's first 48 bytes -- reading it there rather than
from the drain thread, because a stack slot means nothing once the call has
returned. That turns an inference off a decompilation into a line in the log.

Then the question is who *fills* that container, which is where the bytes are and
where a substitution has to reach.

## Milestone two: the bytes at slot 10 are already pages, not a file

Run of 2026-08-29, the descriptor followed inside the detour.

```
25008 bytes at 0x02060F898000:  00000000 00000000 D05F0050 00000000 ...
3211264 bytes at 0x020AE9A00000: 00000000 00000000 20143150 00000000 ...
262144 bytes at 0x020AECCC0000:  00000000 00000000 00EE0350 00000000 ...
65536 bytes at 0x020AECCA0000:   00000000 00000000 80E10050 00000000 ...
```

Eight zero bytes, then a word whose high byte is always `0x50`. No resource file
magic, no file header of any kind. The addresses are page aligned and the sizes
run from 16 KB to 3.2 MB.

**So these are prepared resource pages, not raw file bytes.** Substituting here
would mean producing fixed-up memory, and a file on disk is not that. The
inference from the decompilation was right after all -- but it is worth noting
that it was only worth believing once the bytes said so, since the same
decompilation had also suggested the descriptor held the resource, and it did
not.

### Where that leaves the file provider

The interception point is upstream, at whoever reads those pages and fixes them
up. That was named as the main risk when the plan was written, and it is now a
finding rather than a risk: the work is a read path, not a placement hook.

What the two milestones bought, at one evening each:

- the placement call is ours to hook, the slot arrives with it, and the sack clip
  was seen going through it bound to the archive this plugin assigned
- the container's layout: data pointer at `+0x08`, again at `+0x18`, size at
  `+0x20`
- and the reason not to build the substitution here, measured rather than argued

None of that is wasted on the upstream route -- the container is what the read
path fills, so its layout is the shape of what a substitution has to produce.

### The next question, stated so it can be picked up cold

Who allocates and fills the block at `container+0x08`? Two ways in, and the
second is cheaper: trace callers of ClipStore's slot 10 upward, or set a hardware
write breakpoint on `container+0x08` during a load and let the debugger name the
writer. x32dbg is already available as an MCP server here and has not been used
for this project once.

## Milestone three: the caller, and one hop further

The return address named it outright, and one function did all 61 placements
including the sack clip: `+0x2B48430`, inside `FUN_7ff76c5581EC`.

```c
request    = queue_pop(this + 0x3650);          // a ~0x90 byte work item
index      = *(int *)(request + 0xC);           // the global streaming index
module     = module_for(index);                 // the store, via the manager
descriptor = build(request fields, ...);        // our container is made here
module->vtable[0x50](module, index - module[1], descriptor);
```

Every link this project has measured separately appears in five lines:
`index - module[1]` is the slot, `vtable[0x50]` is slot 10, and the manager at
`+0x5A85490` is the one that turns a global index into a store.

**The container is built here, not filled here.** Its fields come out of a
request that arrived complete, so the reading happened before the item reached
the queue. That was named as the main risk when the plan was written and is now
simply the next address.

And it was reached without a debugger: the container is a local in the caller's
frame, so the caller filled it, and the return address was already on the stack
when the detour ran. x32dbg had been available the whole time and would have
meant attaching to a packed process and stopping the game to learn what the hook
already knew.

### Next, and cheap

`FUN_7ff76c550ADC` is the queue pop. Hooking it and dumping the first few
requests answers whether the data pointer is already set at dequeue -- which
decides whether the read is one hop away or several -- and shows the layout of
the work item that a substitution would eventually have to forge.

## The main menu skip: the fix works and does not help

rschi, 2026-08-29: returning to the main menu from a running game still skips it,
with `SkipMainMenu = 1`.

The one-shot is not the problem. The log shows the substitution firing exactly
once, at 22:32:30, and no "seen again" line afterwards -- so `sp_menu` is **not
parsed a second time** when the menu is re-entered. The earlier diagnosis, that
it fired on every entry, was wrong.

What fits instead is that the game keeps the resolved transition: parsed once,
the edge in the flow graph points at `launch_sp` from then on, and re-entering
the menu follows a stored edge rather than parsing a name. One call, permanent
effect.

That is checkable without a build. `DumpBootFlow = 1` logs every parsed path, so
one run that enters a game and returns to the menu will say whether anything is
parsed on the way back that could be intercepted -- or whether there is nothing
to catch, in which case the fix has to undo its own edit rather than decline to
repeat it.

## The streaming work item, and the window it hints at

Six requests captured at the queue pop, `+0x2B40ADC`. One of them, in full:

```
+0x00  0x00007FF7ABE28FE8   a pointer into RDR2.exe -- a vtable
+0x10  0x000001E7C2230000   heap
+0x38  0x000001E2C2240000   heap
+0x40  0x39B0 = 14768       a size
+0x50  0x000001E7C29F0000   heap
+0x58  0x6100               a size
+0x68  0x000001E2C2260000   heap
+0x70  0x8000               a size
```

Pointer-and-size pairs, several of them -- page descriptors. So by the time an
item is dequeued its buffers are **allocated**. Whether they are yet **filled**
is not something a pointer can say.

**And that is the next measurement, which is cheap.** Read the same bytes twice:
once at the pop, once at the placement. Empty at the pop and full at the
placement means the reading happens between the two, and a window exists that a
substitution could fit into -- the best available outcome, and the first thing in
this whole line that would make a bundled file plausible rather than merely
conceivable.

If they are identical, the read happened before the item was queued and the hunt
moves upstream again.

## The main menu: second attempt, and it does not resolve either

`set_feedback_context.from_priority_feed_decision_sp_can_access_sp` was
substituted and the log shows it firing at 22:45:20 -- but the menu was not
skipped. No black screen this time, which is something: the path simply does not
resolve from that node, exactly the risk written down when the change was made.

So two things are now known and one is not. Known: `sp_menu` is resolved once and
the transition is kept, so a one-shot cannot help; and the node before it is not
a usable substitute. Not known: whether any node on the startup-only path can
reach `launch_sp`, with `landing_page_mp_or_sp` the remaining candidate -- and
that one black-screened in August, from a different position in the flow.

Worth saying plainly: this setting has now cost four attempts, three of which
were built on a wrong idea of why it misbehaves. The idea is right now. The
target is not.

## The window is not there: work items arrive full

The decisive line needed no interpretation:

```
+0x38 -> 0x01EB6DEA2000  66785F6D705F696E726567696F6E5F6E  already holds data at pop
```

Those bytes read `fx_mp_inregion_n`. Real asset content, in the buffer, before
the work item leaves the queue. A few pointers are still zero -- buffers whose
turn comes later -- but the rule is plain: **the reading happens before an item
is queued**, and there is no window between the pop and the placement.

So the substitution point is upstream of the queue, in whatever performs the I/O
and fills those pages. That is the streaming layer proper, it is asynchronous,
and it is a larger piece than the plan estimated when it called this "the real
work".

### An honest tally of the file provider so far

Four probes, four hops, each answering exactly one question and each moving the
target upstream:

| probe | answer |
|---|---|
| slot 10 hooked | we are called, the slot arrives, the sack clip goes through |
| descriptor followed | the container holds a data pointer and a size, not a file |
| bytes at the pointer | prepared resource pages, no file magic -- too late to supply |
| return address | one caller, the streaming loop, which builds rather than fills |
| bytes at the queue pop | already full -- the read is before the queue |

Nothing there is wasted: the container layout is the shape a substitution must
produce, and the chain from our hook to the queue is now unbroken. But the thing
being chased has moved four times, and each hop cost a build and a run.

**Worth saying before the fifth.** The plan named the read path as the main risk
and estimated a thousand lines; that estimate assumed finding it, not finding it
after five hops into an asynchronous subsystem. This is the point at which asking
somebody who has already built one stops being a shortcut and starts being the
sensible order of operations -- and the question is now sharp enough to ask in
one sentence: *where does RDR2 read an RPF8 entry's pages, and is the read worth
intercepting or is the mount the only sane place?*

### The question was asked and answered: it is `fiDevice`, and we were in the wrong subsystem

Asking turned out not to mean asking anybody. rschi found `RageOpenRDR2` by
Chiheb-Bacha (GPL-3, the same licence as this) linked from a Nexus page on
2026-08-30, and it is an open-source RPF redirector for this exact game. Under
40 KB of actual code, and it answers the sentence above outright.

**The interception does not belong in the streaming layer at all.** It belongs
one layer below, in RAGE's file device abstraction -- `fiDevice` -- where files
are still identified by a plain path. Four entry points carry a
`const char* fileName`, and redirecting means nothing more than calling the
original with a different string:

| entry point | shape |
|---|---|
| `OpenBulk` | `HANDLE(device, const char* path, uint64_t*)` -- the bulk read open |
| `GetFileSize` | `uint64_t(device, const char* path)` |
| `GetFileTime` | `uint64_t(device, const char* path)` |
| `GetAttributes` | `uint64_t(device, const char* path)` |

That project's redirect is: prepend `mods/`, ask `GetFileAttributesA` whether
the file is there, remember the answer in a hash map so the question is asked
once per path, and if it is there call the original with the new path. All four
hooks are the same six lines.

**So the four probes were looking in the right game and the wrong subsystem.**
Everything they established stands -- slot 10 is real, the container layout is
real, the work item does arrive full -- but they were following the asset
*downstream* from the store, and the path survives *below* the streaming layer,
not above it. "The read happens before the queue" was correct and led away from
the answer, because the read is not in the streaming code at all. Four builds
and four sessions; a link in a mod description settled it in twenty minutes.

**A distinction that decides what this can fix.** The redirect is by path, so
what it substitutes is a whole file -- and inside RDR2 the files the device layer
opens are the archives. Redirecting `platform:/anim/animscenes/scenario@amb_camp.rpf`
means shipping a whole modified archive, which is exactly what this project has
declined to do.

The other half of that project is the answer to *that*: `fiDeviceLocal` can be
constructed, pointed at a folder with `SetPath`, and `Mount`ed over a mount point
the game already uses -- `platform:/`, `common:/`, `dlcpacks:/`. Loose files in
the folder then shadow the archive's contents by name. That is the mount, it is
what LML does, and it is the shape the planned `update\` folder needs. Their
implementation of it carries GTA V comments and a GTA V gist for reference, so
how well that half is proven on RDR2 is not something to take from the code
alone.

**Two open questions elsewhere in this project got answered in passing.**

*The scan clock.* `RageOpenRDR2` hooks `GetSystemTimeAsFileTime` in
`kernel32.dll` from `DllMain` and runs its whole initialisation on the first
call. That is the same mechanism as Sergey's `callbacks.h`, arrived at
independently, and it is about twenty lines. It does not change the decision to
wait for his version rather than build a second one, but it does confirm the
mechanism is ordinary rather than clever.

*MinHook under Premake.* They vendor MinHook's sources in-tree, at
`src/vendor/minhook`. One more data point for a question that has been waiting on
a preference rather than on information.

**The vtable itself is documented there**, with annotations for what delegates to
what -- `ReadFile` opening, reading, sizing and closing through four other slots,
`Seek` delegating to `Seek64`, `GetLowLevelDevice` returning `this`. That is
weeks of work someone else did and published. It is not reproduced here: the
place to read it is `src/rdr2/rage/fiDevice.h` in that repository, and anything
this project builds on it should be written here and the finding credited there.

### The packfile census: 18 virtuals, and the load path really does go through them

Run of 2026-08-30, three archives instrumented at once by giving each instance
its own copy of its vtable. No crash -- RAGE does not appear to compare vtable
pointers to tell object types apart, which was the risk.

**One class.** All three report the same vtable at `+0x3613AB0` with **115
slots**. So a packfile is one type with a large interface, against the roughly 40
virtuals `fiDevice` is documented with in RageOpenRDR2.

**Eighteen of the 115 are called, and the set is closed.** Four reports over
three minutes, and the count never moved: 18 for `085B` and `0C57`, 20 for
`0830` -- the two extra being `+0x250` and `+0x260`, called once each, which
looks like enumeration rather than loading.

**The ratios are exact, which is the part worth having.** `0C57` loaded 103
entries; every count is that number or an exact multiple of it:

| calls per entry | slots |
|---|---|
| 1x | `+0x060` `+0x098` `+0x170` `+0x1E8` `+0x1F0` `+0x270` `+0x290` `+0x2C0` `+0x360` `+0x370` `+0x378` |
| 2x | `+0x2A0` (name of entry n) `+0x348` |
| 3x | `+0x288` |
| 4x | `+0x330` |
| 5x | `+0x1C0` |
| 10x | `+0x358` |
| 12x | `+0x368` |

`085B` with 79 entries and `0830` with 4 give the same multipliers. A fixed
per-entry pattern that survives three archives and two orders of magnitude in
volume is a call sequence, not a coincidence.

**The pessimistic case is dead, and that was the point of running this.** The
worry was that the streaming path reads packfile fields directly -- the mount
loop demonstrably does, taking the name from `+0x48` and the image id from
`+0x08` -- in which case a perfect vtable would buy nothing. Five thousand calls
through eighteen virtuals says the load path goes through the interface.

**Fifteen of the eighteen are the packfile's own code**, in one tight cluster
from `+0x25AD9xx` to `+0x25B46xx`. The exceptions are `+0x098` at `+0x121940`,
and `+0x1C0`/`+0x2C0` at `+0x19FC54`/`+0x19FD38` -- adjacent, so probably a pair
of related base-class implementations.

**One thing this census does not contain, and it matters.** The instances were
instrumented *after* they were mounted, so nothing the mount loop asks is in
these numbers. `+0x1D8` (image id) and `+0x280` (entry count) are known to be
called there and appear nowhere here, which confirms the gap rather than leaving
it in doubt. A custom packfile has to answer the mount questions as well, so the
real surface is these eighteen plus a handful.

**What it means for loose-file support**, which is the open question in
RageOpenRDR2 and the only route to assets this project cannot otherwise reach:
around twenty virtuals to implement, of which eleven are called once per entry
and are therefore likely to be small. The two hot ones, `+0x358` at ten calls per
entry and `+0x368` at twelve, are where the work is -- almost certainly the read
and seek path, and the place any resource page layout would have to be answered
correctly.

Nothing here says how hard those two are. It does say the shape is an interface
to implement rather than an object to counterfeit, which was the difference
between "a few weekends" and "do not start".

### What the eighteen actually are: getters over a 24-byte table entry

Ghidra has not defined functions over most of that cluster, so these were decoded
from the dump's bytes by hand. They are short enough that this is reliable rather
than brave -- eleven of the eighteen are a single load and a `ret`.

Two are constants:

```
+0x098   33 C0 C3                      xor eax, eax ; ret          -> 0
+0x1C0   B8 08 00 00 00 C3             mov eax, 8   ; ret          -> 8
```

`+0x1C0` is called five times per entry and returns the number 8.

One delegates to the device underneath:

```
+0x1E8   48 8B 49 10                   mov rcx, [this+0x10]
         48 8B 01                      mov rax, [rcx]
         48 FF A0 E8 01 00 00          jmp  [rax+0x1E8]
```

Same slot on another object, so `[this+0x10]` is the backing file device and the
packfile forwards to it. That is the same layer RageOpenRDR2 already redirects.

**The rest read one field out of a table entry, and it is always the same
arithmetic:**

```
48 8B 41 78          mov rax, [this+0x78]        the table
0F B7 D2             movzx edx, dx               the entry index, 16 bits
4C 8D 04 52          lea r8, [rdx+rdx*2]         x3
   [rax + r8*8 + 0x1??]                          x8 -> 24 bytes per entry,
                                                 entries starting at +0x110
```

So `[this+0x78]` is the table of contents, entries are **24 bytes**, and the
array begins **`+0x110`** into it. That confirms and sharpens what the mount
survey had recorded as "entries 24 bytes from table+0x110".

What each accessor takes out of the 24 bytes, by offset within the entry:

| slot | calls/entry | reads | operation |
|---|---|---|---|
| `+0x290` | 1x | `+0x00` dword | returned raw |
| `+0x360` | 1x | `+0x00` qword | `>> 0x39`, bit 0 |
| `+0x378` | 1x | `+0x04` byte | returned raw |
| `+0x370` | 1x | `+0x05` byte | compared with 0xFF, `cmov` -- a default |
| `+0x358` | **10x** | `+0x07` byte | `and 1` -- one flag bit |
| `+0x330` | 4x | `+0x08` dword | `and 0x0FFFFFFF`, `shl 4` -- an offset in 16-byte units |
| `+0x348` | 2x | `+0x08` qword | `>> 0x3B` -- the top 5 bits |
| `+0x270` | 1x | `+0x08` qword | masked `0x7FFFFFFF0`, shifted |
| `+0x368` | **12x** | `+0x10` qword | written to an out-parameter |

The two hot ones are a single bit and a single qword. Nothing in this list does
I/O.

**Which changes the estimate, and downwards.** The earlier reading -- eighteen
virtuals, two of them hot, the work presumably in a read and seek path -- was
wrong about where the work is. There is no read path in the census: the bytes
come from the device at `[this+0x10]`, which already exists and is already
hookable. A packfile is a **table plus a delegation**.

That opens a route that is much smaller than implementing the interface: build a
table of contents in the game's own 24-byte layout and let the game's own
accessors read it. Then nothing has to be reimplemented at all -- no vtable, no
counterfeit object, no format written on disk.

**What is not known yet**, and would decide it:

- the remaining fields of the 24-byte entry, and which of them a loader must
  fill for an entry to be considered loadable
- what the header before `+0x110` holds, and whether it can be constructed or
  has to be produced by the game
- whether an entry can name a file the backing device resolves, or whether the
  offset at `+0x08` must point inside one archive file

The last of those is the real question. If the offset is a position inside the
packfile's own backing file, then a loose file has to be reachable as such --
which is where the device redirect and this table meet, and where a design
either exists or does not.

### Where the table comes from: it is the file header, read verbatim

`ParseHeader` is vtable slot `+0x250` at module `+0x25B260C` -- the same slot the
census caught being called once on the camp archive, which is a pleasing
cross-check on both findings. Found through the signature RageOpenRDR2 uses for
it, decompiled from there.

```c
if (header[0] != 0x52504638) return 0;             // "RPF8"
size  = header[1] * 0x18 + 0x110;                  // count * 24 + 0x110
table = allocate(size);
this[0x78] = table;
read(device, table, size);                         // the rest of it, verbatim
```

So the table at `this+0x78` is not built. It **is** the archive's header, read
off disk as one block: `0x110` bytes, then `count` entries of 24. That is why
every accessor is a one-line load -- there is nothing to build.

| header offset | meaning |
|---|---|
| `+0x00` | `RPF8` |
| `+0x04` | entry count |
| `+0x0C` (u16) | encryption key id |
| `+0x110` | the entry array begins |

**And the encryption is conditional:**

```c
if (keyId != 0xFF) {
    if (!key_is_available(keyId)) return 0;
    decrypt(entries, entries, count * 0x18 & 0xFFFFFFF0, keyId);
}
```

`0xFF` means no decryption at all. An archive that names that key id carries a
**plaintext table of contents**, which removes the obstacle this project recorded
in August as "the TOC is encrypted on disk, so it can only be looked for in
memory".

**Better still, the game supports being handed a table.** The first parameter
after the path is a caller-supplied header; when it is not null the function
stores it as the table, checks the magic, and skips both the read and the
decryption:

```c
this[0x78] = customHeader;
if (customHeader[0] != 0x52504638) return 0;
```

That is the `customHeader` argument RageOpenRDR2's signature already names
without using. A loader could hand the game a table of contents it built in
memory.

**One step runs in both paths and is not understood yet.** Before returning,
`FUN_7ff76bfc414c` digests the first `0x10` bytes of the table and the whole
entry array, then passes the first dword of the entry array, two results of that
digest, `table+0x10` and the length `0x100` into a virtual on a global object.
The region from `+0x10` to `+0x110` is exactly those `0x100` bytes.

Whether that verifies the table, decrypts that 256-byte block, or registers the
archive somewhere is not established, and it decides whether a hand-built table
survives. It is the next thing to read, and it is the last thing between this and
a design.

**What the estimate looks like now.** Not an interface to implement and not a
format to encrypt: a header to author, with a key id of `0xFF`, entries in a
24-byte layout that is most of the way mapped, and a backing file the offsets at
entry `+0x08` point into. The remaining unknowns are that digest step and the
fields of the entry nobody has needed yet.

### The digest step is signature-shaped, and its result is discarded at both call sites

The global at `DAT_7ff76ee38188` is registered by GUID -- 16 bytes of key-looking
data at `DAT_7ff76d677ae0`, id `0x726` -- so it is a service obtained by
interface, not a plain object. Two places consult it: `ParseHeader`, and the
entry read path at `+0x25B285C`.

Both build the same call:

```c
ctx = digest_init();
digest_update(ctx, ...);                    // header+entries, or per-entry data
h1  = digest_result_a(ctx);
h2  = digest_result_b(ctx);
service->vtable[8](service, id, h2, h1, blob, 0x100, 0);
```

`0x100` bytes alongside two digests and an id is the shape of a signature check,
and 256 bytes is an RSA-2048 signature. **The return value is not read at either
call site.** `ParseHeader` discards it and returns 1 regardless.

That is worth stating precisely, because the tempting conclusion is one step too
far. What is established: nothing at these two call sites acts on the answer.
What is not established: whether the service records the verdict for something
else to consult. A hand-built table gets past `ParseHeader` either way; whether
it gets past whatever might ask later is unknown.

### Per-entry encryption uses the same sentinel

The read path takes the current entry from `this+0x2020` and reads the key id
from **entry byte 5**:

```c
if (keyId == 0xFF) {
    raw_read(...);                          // no decryptor involved at all
} else {
    decryptor->key  = keyId;                // configured at this+0x2048
    decryptor->...  = ...;
    raw_read(...); decrypt(...);
}
```

So `0xFF` means "not encrypted" for an entry exactly as it does for the header.
An authored archive can be plaintext throughout.

Bit 57 of entry `+0x00` gates an extra `0x100` byte block read after the data --
the per-entry input to the signature-shaped call above. An entry with that bit
clear never reaches it.

### One correction to the accessor table

`+0x330` reads entry `+0x08`, masks the low 28 bits and shifts left 4. The read
path compares that value against the running position as an end bound, so it is a
**size** in 16-byte units, not an offset. The earlier note in this document
called it an offset; that was a guess from the shape of the arithmetic and the
read path contradicts it.

Where an entry's data offset comes from is still not established. The read works
from a running position at `this+0x2028`, which is set up before this function is
reached.

### The entry decoded, and checked against a shipped archive

`shaders_x64.rpf` is the specimen: it is the one archive in the installation of
89 whose header key id is `0xFF`, so its table of contents is plaintext on disk
and can simply be read.

Four entries, decoded with the formulas taken out of the accessors:

```
entry 3   offset        368   size 119,244,896   end 119,245,264
entry 2   offset 119,245,264  size     945,552   end 120,190,816
entry 1   offset 120,190,816  size 112,837,792   end 233,028,608
entry 0   offset 233,028,608  size     892,592   end 233,921,200
```

Contiguous, in order, starting at `0x170` -- which is exactly `0x110` plus four
entries of 24 -- and ending 158 bytes short of the file's 233,921,358. A real
directory, tiling the whole archive. The offset and size formulas are therefore
right, and the correction made above is confirmed from the other side.

**The 24-byte entry:**

| offset | width | meaning |
|---|---|---|
| `+0x00` | dword | an identifier, high entropy -- a name hash |
| `+0x04` | byte | 0 in every entry here |
| `+0x05` | byte | encryption key id; `0xFF` means none |
| `+0x06` | byte | type marker; the read path compares it against `0xFE` |
| `+0x07` | bit 0 | a flag, read ten times per entry |
| `+0x08` | bits 0..27 | size / 16 |
| `+0x08` | bits 28..58 | offset / 16 |
| `+0x08` | bits 59..63 | a 5-bit field, 0 here |
| `+0x10` | qword | the real size in bytes, slightly under the 16-byte-aligned one |

Every entry in this archive carries key `0xFF` and has bit 57 of `+0x00` clear,
so none of them is encrypted and none of them reaches the per-entry signature
path. Rockstar ships an archive in exactly the configuration a hand-built one
would use, and the game loads it.

### Where the two questions ended

**The offset is answered.** It is `(qword at entry+0x08 >> 24) & 0x7FFFFFF0`, a
byte position in the packfile's own backing file, verified against four real
entries that tile a 233 MB archive without a gap.

**The signature is answered as far as static reading can take it, and no
further.** The 256 bytes at header `+0x10` are the signature -- high entropy,
exactly the block handed to the service. `ParseHeader` computes the digest and
makes that call unconditionally, for `shaders_x64.rpf` as much as for any other,
and discards the answer.

What that does **not** establish is whether the service records the verdict for
something else to consult, and following the caller chain to find out runs into
Arxan: the one direct call to the registrar sits in control-flow-flattened code,
a carpet of `E9` jumps that Ghidra has not analysed and that would be expensive
to walk.

So the honest end of the static line is: an archive with key `0xFF` throughout
and bit 57 clear never reaches the per-entry check, the header check runs and its
result is dropped at the call site, and the remaining doubt is answerable in one
run of the game by building a small archive and seeing whether it mounts. That is
a dynamic test, and it is a much cheaper one than reading obfuscated code.

### Run one: the map, and two mistakes of my own

2026-08-30, watching only. 4768 `ParseHeader` calls, 133 distinct paths across the
four device entry points, all four hooks and the `ParseHeader` hook landing on
the first try.

**Paths at this layer are filesystem paths, not RAGE paths.** `OpenBulk` is asked
for `anim_0.rpf`, `x64/audio/sfx/PEDS_05.rpf`, `update_4.rpf` -- 90 of them, near
enough the 89 archives in the installation. The `platform:/...` form appears only
in `ParseHeader`, for archives nested inside those.

**33 of the 133 paths do not exist on disk.** The game asks and moves on:
`appdata0.rpf`, `common/data/levels/rdr3/dlclist.xml`, `rtp:/setup2.xml`,
`x64/dlcPacks/ROWAssetPack/row.rpf`, five `Settings/*_0.bin`. That list is worth
more than it looks: a path the game probes for and does not find is a place where
answering costs nothing, because nothing was there to lose.

**Two things in the probe were wrong, and run one is what showed it.**

The return value was printed as `2476431606017`. The function returns a bool in
`AL` and leaves the rest of `RAX` as it found it, so reading the whole register
prints the caller's leftovers. Masked to the low byte, **all 4768 calls returned
1** -- including for archives whose key id is not `0xFF`, which is the expected
baseline this run existed to establish.

798 calls logged "table not readable", and that was mine too. `ParseHeader`
computes `lVar10 = param_6 * 8 + param_1` and stores the table at `lVar10 +
0x78`: the last argument selects a sub-object. The probe read `self + 0x78`, so
every nested archive came back unreadable. It is in the decompilation recorded
further up this document, and I did not use it.

Both are fixed. Neither changes a finding -- the verdicts were 1 either way --
but a run-two line that said "table not readable" would have been read as an
answer when it was a bug, and that is the failure this whole line of work has
been trying to avoid.

### Run two: the game accepted an archive we built

2026-08-30, 18:29. The answer the whole line of work was waiting for:

```
fileprobe: ParseHeader("platform:/dlcPacks/ROWAssetPack/row.rpf") key 0x00FF, 1 entries -> 1
```

**A hand-built RPF8 -- unsigned, unencrypted, one entry, written by `rpf8.h` --
is accepted at mount.** The 256 bytes where a signature belongs were zero.

The identification is not in doubt. Exactly two archives in the whole session
report key `0x00FF`: `shaders_x64.rpf` with its four entries, and this one with
one. No shipped archive has that combination.

And it was not a one-off parse that then fell over. The game resolved the path to
a device, opened it, and opened it twice more over the following thirty seconds:

```
open: "platform:/dlcPacks/ROWAssetPack/row.rpf"  from device 0x000001F380808530
```

The session then ran on for another eighty seconds to the detour report at
18:31:03 without a crash.

**What this settles.** The signature computed in `ParseHeader` is not enforced
there, and nothing consulted the verdict between mount and the end of the
session. That was the last open question, and it was answered in one run for the
price of one archive that nobody needed.

**What it does not settle.** Whether an entry can be *loaded* from such an
archive -- this one holds a line of text under a made-up name hash, and nothing
ever asked for it. Mounting and streaming are different questions, and the second
one now has a way to be asked.

**And it was free.** The substituted path was one of the 33 the game probes for
and does not find. Nothing was taken away; something was put where there had been
nothing, which is why a wrong answer could not have broken anything.

### Two runs spent looking for a mistake in the wrong place

The follow-up question -- is our archive mounted, or only parsed -- came back
twice as "our archive's vtable is outside RDR2.exe". Both times the object was
captured in the `ParseHeader` detour and read forty-five seconds later, and both
times I changed *where* the object was taken from: first `self + last * 8`, then
`self`.

Reading it at the moment of the call settled it in one run:

```
ours: this 0x000001133D31FF40, last 0, [this] 0x00007FF6C89B3AB0 -- inside RDR2.exe
```

`last` is **0**, so the two readings were the same address and the arithmetic was
never the problem. The object is valid at the call, and `0x7FF6C89B3AB0` is the
module base plus `0x3613AB0` -- the packfile vtable `packprobe` measured. So the
archive we built is a genuine packfile to the game.

It is freed or reused within the following forty-five seconds. The question was
*when* to ask, not where, and two runs went into not asking it.

**The right way to ask does not involve remembering a pointer at all.** An
archive the game has mounted is in the image array, at the index that *is* its
image id, for as long as it stays mounted. Each object's table is at `+0x78`, and
the table is the file header -- magic, entry count and key id in the first
fourteen bytes. So the whole question is a read: walk the array, find the entry
whose table says `RPF8`, one entry, key `0x00FF`. Ours is the only archive that
can say all three.

### Parsed is not mounted, and 814 against 4125 says so

The follow-up came back `ours is NOT among them -- accepted at parse, not
mounted`, and the first reading of that was wrong. The same run parsed **4125
distinct paths** and the image array held **814** archives. Parsed without an
image id is the ordinary case here, by a factor of five, so our archive being
absent from the array places it with three thousand others and settles nothing.

Two further facts finish the point:

- Real DLC packs do get image ids -- `dlcpacks:/patchpack001/dlc.rpf` is `004D`,
  `opt001` is `004E`, twenty-five of them in `archives.txt`.
- They arrive as `dlcpacks:/...`. Our substituted path came through `ParseHeader`
  as `platform:/dlcPacks/ROWAssetPack/row.rpf`, which is a different mount point
  and a different kind of thing.

So the experiment had no baseline: nothing establishes that an archive at that
path would become an image even if it were genuine. That is a design error in the
choice of path, not a finding about the archive.

**The path was still the right one for the question it was picked for.** It was
chosen for the signature question, where being absent and harmless was exactly
the point, and it answered that cleanly.

**`appdata0.rpf` is the choice with a baseline.** The game probes for it and it is
not there; its sibling `appdata0_update.rpf` is there and holds image `0001`. So
an archive at that spot demonstrably becomes an image, and still nothing is
displaced. If ours appears in the array, mounting works. If it does not, the
reason is ours and not the path's.

One detail that would otherwise read as a negative: the game asks for this file
both as `appdata0.rpf` and as `/appdata0.rpf`. The substitution now ignores a
leading slash, because missing whichever form the mount happens to use would look
like a result.

### The game mounted an archive we built

2026-08-30, 18:58, with the substitution pointed at `appdata0.rpf` -- a path the
game probes for, does not find, and whose sibling `appdata0_update.rpf` holds
image `0001`, so a baseline existed this time.

```
fileprobe: ParseHeader("appdata0.rpf") key 0x00FF, 1 entries -> 1     <- OURS
device: "packcache:/appdata0.rpf"
packfile: "packcache:/appdata0.rpf"
...
fileprobe: 818 mounted archive(s) in the image array
fileprobe: ours is mounted as image 0001
```

**An RPF8 written by this project -- one entry, no encryption, no signature, no
name table, 256 bytes of zeroes where a signature belongs -- is mounted by the
game as a first-class archive with an image id.** It was given the `packcache:`
mount point, the same one its sibling has, and the session ran on for another
hundred seconds without complaint.

The identification is by what the table says: `RPF8`, one entry, key `0x00FF`.
`appdata0_update.rpf` has two entries and key `0x0044`; `shaders_x64.rpf` has
four. Nothing else in the array can say all three.

**What this closes.** Both halves of the mounting question. The signature is not
enforced, and acceptance at parse is followed by registration as an image. The
archive's id and its entry index are therefore available as
`(image << 16) | index` -- which is exactly the value `write_stream_binding`
writes, and that half has shipped twice.

**What is left is one question and it is a different kind.** Whether an entry can
be *loaded* out of such an archive. This one holds a line of prose under an
invented name hash and nothing ever asked for it; a store pointed at it would try
to build a clip dictionary out of a sentence. That needs a real asset as payload,
and the honest next step is deciding where one comes from rather than writing
more probe code.

### The timer's whole chain, in one run

2026-08-30, 19:05. Three separate probes answered three halves of the same
question, and they agree.

**The store slot.** `storeprobe` found it under a spelling that had not been
tried before:

```
store: "core/countdown_timer" -> hash 0x16A0C629, slot 423, flag 0x02
store:     slot bytes 0000000000000000 0000000000000080 29C6A01600000000
asset: "core/countdown_timer" slot 423 -- pointer 0x0, 0 reference(s), state 0
```

**This falsifies a claim in entry 8 of the ideas file.** It said none of the
candidate names was in MetaDataStore under any obvious spelling. It is there, as
`core/countdown_timer`, and the conclusion that the remaining route was
"unattractive" rested partly on that. The spelling with the `core/` prefix was
never tried.

The slot is unloaded and unreferenced, which is exactly the state `rebind`
requires before it will touch a binding.

**The archive entry.** `toc`, pointed at image `0048`, found it by hash:

```
toc: 0048 confirms its id and reports 457 entries
toc:   entry 027  29C6A01669660B00370000905E010010530A000000000000
toc:   0048:027 +0x00  core/countdown_timer
```

Decoded with the formulas from `rpf8.h`:

| field | value |
|---|---|
| `+0x00` name hash | `0x16A0C629`, which is `joaat("core/countdown_timer")` |
| `+0x05` key id | **`0x66`** -- this entry is encrypted |
| `+0x08` size | 880 bytes stored |
| `+0x08` offset | `0x15E0` |
| `+0x10` real size | 2643 bytes, so it is compressed as well |

**And the two meet.** The slots around 423 map straight onto the archive's
entries -- slot 399 is `0048:00F`, slot 400 is `0048:010`, and so on. The
arithmetic is slot minus 384, so slot 423 is entry `0x027`, which is exactly
where the hash hunt found the name. Two independent routes to the same index.

### What that makes possible, and what it still needs

The chain is complete: MetaDataStore slot 423 → `(0x0048 << 16) | 0x027` → the
update's widget archive. Pointing that slot at an archive of ours is one line in
the table `rebind` already ships, and the mounting half was proved earlier the
same evening.

What is missing is the payload. The game's own entry is encrypted with key `0x66`
and compressed, 880 bytes for 2643 -- ours would be plaintext and uncompressed,
which the format allows and `shaders_x64.rpf` demonstrates. But the bytes have to
be a valid widget `.ymt` with the placeholder emptied, and that is a file
somebody has to author rather than a number to work out.

### One correction owed to storeprobe

`kWidgetsImage` there is `0x0047`, and its note calls it "the anchor: 457 files".
Image `0x0047` is `update:/x64/data/ui/startup_data.rpf`. The widget archive is
`0x0048`, which `archives.txt` has said all along and which `toc` confirmed by
asking the object for its own id. Off by one, and it should be corrected before
anything is built on it.

### The parsed widget keeps binding paths as text, and nothing else

2026-08-31, following the asset's own pointers instead of scanning around it. 47
blocks, 845 KB, and the answer is in what was found against what was not.

**Found**, at two distinct addresses -- `asset+2752` and `asset+3712`:

```
widget:   "timerMessageString" at 0x...709410 (asset +2752)
widget:     around it: essageLow...d.....p.d...timerMessageString..d...
widget:   "timerMessageString" at 0x...7097D0 (asset +3712)
widget:     around it: fieldWrapper......p.d...timerMessageString..d...
```

`isTimerMessageLow` and `PAN_TextfieldWrapper` are in the surrounding bytes, and
those are exactly the two bindings the XML gives `TXT_Message` plus the panel
that wraps it. So this is the right structure, reached the right way.

**Not found: `TXT_Message`.** The element's own name, which August found verbatim
in memory, is not in the parsed asset. **Nor is `Message`.**

That asymmetry is the finding. Binding paths survive parsing as text because they
are resolved by name at runtime; element names and literal text do not, because
nothing looks them up. The placeholder is not a string in the parsed widget, so
"empty the string after parsing" -- the route entry 8 proposed and never
took -- has nothing to empty.

This is worth more than August's negative even though it says the same thing.
That one searched two gigabytes under a filter that skipped anything over 8 MB or
not `MEM_PRIVATE`; this one looked inside the asset itself, with a control that
would have proved the window right, and the control is what came back missing.

**Where that leaves the two routes.**

The runtime route is not dead but it has changed shape. There is no text to
clear, so the intervention would have to be the binding -- and its record is now
located, at a known offset inside a parsed asset whose slot we can read. That
means a write into a live structure during play, which is a different class of
experiment from everything this project has done so far.

The file route is unchanged and nearly complete: MetaDataStore slot 423,
`(0x0048 << 16) | 0x027`, a mounted archive of our own, and one line in the table
`rebind` ships. It needs a payload and nothing else.

**One flaw in the probe, for whoever runs it next.** Eleven hits at two
addresses: the candidate blocks overlap heavily, so the same string is reported
once per block that contains it. Deduplicate by address before reading the counts
as counts.

### A fork of RageOpenRDR2, and a number it confirms

`WesternSpace/RageOpenRDR2`, branch `relative-redirect`, found by rschi. Seventeen
commits ahead of its own master, and three things in it are worth having.

**It confirms our vtable count independently.** Its device-logging hooks patch
the packfile vtable with `hook_vft(logger, 115)` -- 115 slots, which is exactly
what `packprobe` measured by walking until the entries stopped being code
pointers. Two unrelated methods, same number.

**It names three functions we did not have**, each by signature:

| function | what it is for |
|---|---|
| `rage::fiDeviceRelative::Init(path, allowRoot, parent)` | build a device that maps a folder |
| `rage::fiDeviceRelative::MountAs(mountPoint)` | mount it under a name |
| `rage::fiPackfile::Init(fileName, ...)` | open an archive by name |

The last one matters most here. Everything this project has mounted so far went
in by substituting a path the game was already asking for, which works and is a
hack: it needs a path that exists to be asked for and does not matter if it is
displaced. `fiPackfile::Init` is the game's own "open this archive", and calling
it would mean mounting ours without standing on anything.

**And `fiDeviceRelative` is the shape a loose-file loader would take**, which is
the thing the upstream author said in May was still in the works. It does not
help the timer -- the device layer never sees `.ymt` -- but it is the answer to
"how would a folder of files be presented", and it is a game class rather than
something to invent.

None of it is used yet, deliberately. The timer fix below changes one thing at a
time, and the mounting route it uses is the one already proved.

### The timer, end to end

2026-08-31, 21:58. Confirmed on screen by rschi: the placeholder is gone and the
clock still runs.

```
timer: ...\plugins\update\core\countdown_timer.ymt (2636 bytes) will be filed as
       "core/countdown_timer" (hash 0x16A0C629)
fileprobe: ours is mounted as image 0001
timer: slot 423 0048:027 -> 0001:000   the placeholder should be gone
```

Every link was measured before it was used, and each was found by a different
method:

| link | how it was established |
|---|---|
| the asset is `core/countdown_timer`, MetaDataStore slot 423 | `storeprobe`, under a spelling nobody had tried |
| it lives at entry `0x027` of image `0048` | `toc`, by hash -- and independently by the slot-to-index run around it |
| an archive we write is accepted | `ParseHeader` returned 1 for 256 zero bytes where a signature belongs |
| an archive we write is mounted | it appeared in the image array under an id |
| the slot can be pointed at it | `write_stream_binding`, shipped twice already |
| the file itself | RBF0, one length field and seven bytes |

**What this is.** The first time this project has put data into the game rather
than pointing at data the game already had. It is also the first fix here whose
chain crosses every layer the streaming system has: file, archive, image, store
slot, asset.

**What it is not, yet.** Three things stand between this and something anyone
else could install:

- It rides on the `appdata0.rpf` substitution, which is a probe and a hack. The
  fork gave us `fiPackfile::Init`, the game's own "open this archive", which
  would mount ours without standing on a path the game happened to ask for.
- It lives in `fileprobe`, behind `--with-probes`. A shipping fix belongs beside
  `rebind` and `datafiles`.
- The payload is a modified copy of a Rockstar asset. Distributing that is a
  different act from reverse engineering for interoperability, and the
  alternative -- patching the seven bytes in memory before the file is parsed,
  and distributing nothing -- has not been looked for yet. It needs the moment
  the RBF0 bytes are in the clear, which is somewhere between the archive, where
  they are compressed and encrypted with key `0x66`, and the parsed widget, where
  the text no longer exists.

### The fork names the vtable we decoded

`fiCollection.h` on that branch declares the packfile interface by name, and it
lines up field for field with what this project decoded out of the 24-byte entry
by reading instructions. Two independent routes, same structure:

| our census | their name |
|---|---|
| `+0x270`, offset from bits 28..58 in 16-byte units | `GetFileOffset(uint16_t)` |
| `+0x330`, size from bits 0..27, 4 calls per entry | `GetOnDiskSize(uint16_t)` |
| `+0x368`, the qword at entry `+0x10`, 12 calls per entry | `GetInMemorySize(uint16_t)` |
| `+0x348`, the top 5 bits, 2 calls per entry | `GetCompressorId(uint16_t)` |
| `+0x358`, one bit at entry `+0x07`, 10 calls per entry | one of `IsResource` / `IsEncrypted` / `IsDirectory` |
| entry byte 5, `0xFF` meaning none | `GetEncryptionKeyId(uint16_t)` |
| bit 57 of entry `+0x00`, gating the signature block | `IsSignatureProtected(uint16_t)` |
| `+0x280`, `+0x2A0` | `GetEntryCount()`, `GetEntryName(handle, dest, size)` |

Worth having for the names alone, and worth more as a check: the compression and
encryption fields we inferred from arithmetic are exactly the ones the interface
says exist.

### How that fork mounts, and why it is not what we need

It does not create packfiles. It creates `fiDeviceRelative` objects -- a small
class with a parent pointer, a 256-byte path and two flags, plain enough to
`new` -- and mounts them over the game's own mount points:

```cpp
commonDevice->MountAs("common:/");
platformDevice->MountAs("platform:/");
updateDevice->MountAs("update:/");
audioSfxDevice->MountAs("audio:/sfx/");
```

So a file in the mods folder answers when the game asks for that path. That is
exactly why it replaces whole `.rpf` files and not loose assets: the device layer
is only asked for archives, and what is inside them is addressed by index.

`InitializePackfile` and `MountPackfileAs` are virtuals on `fiCollection`, so
calling them needs no signature -- but it needs a packfile object, and nothing in
that fork creates one. They hook `fiPackfile::Init`; they never call it. The size
of the object is not established anywhere we have looked.

So the clean mount is still open. What we have works and stands on a path the
game happens to probe for and not find.

### Resource entries against non-resource ones: the gap is one field

2026-08-31, `0044 ui_startup_textures` (22 entries, all resources) beside `0048`
the widget archive (457 entries, none). Ten of each, and the columns separate
cleanly.

| | textures `0044` | widgets `0048` |
|---|---|---|
| byte 4 | `0x69` | `0x69` |
| byte 5 | varies per entry | varies per entry |
| byte 6 | `0x05`, every entry | `0x0B`, every entry |
| **byte 7 bit 0** | **1**, every entry | **0**, every entry |
| `+0x10` | `0x000A000200000890` and friends | 1278, 3926 -- plain sizes |

**Byte 7 bit 0 is `IsResource`.** One across twenty-two texture entries, zero
across four hundred and fifty-seven widget entries. That is the flag the accessor
at `+0x358` reads ten times per entry, and it is the bit everything this project
has written so far has left at zero.

**Byte 6 is constant per archive and differs between them** -- `0x05` against
`0x0B`. Constant within an archive of one file type and different between two,
which is what a file-extension id looks like. Byte 4 is `0x69` in both, so the
label "ext" this probe printed on it was wrong.

**And `+0x10` is two different things.** For a widget it is a plain byte count.
For a texture it is not a size at all:

```
entry 000   90 08 00 00 02 00 0A 00   ->  0x000A000200000890
entry 002   30 08 00 00 02 10 02 00   ->  0x0002100200000830
```

Those are page flags -- counts of pages per size class, the shape RAGE resources
have always had -- and they vary per file. So one field answers
`GetInMemorySize` for ordinary files and `GetDatResourceInfo` for resources.

### What that means for supplying a texture or a model

The gap is not a format to implement. It is **one qword to compute**, plus a flag
bit and an extension id:

| what a resource entry needs | where it comes from |
|---|---|
| byte 7 bit 0 set | a constant |
| byte 6, the extension id | a constant per file type, and this run gives two of them |
| `+0x10`, the page flags | the file's own resource header |

A `.ytd` copied out of the game already carries its page layout in its header, so
the remaining work is reading that header and writing the qword the entry wants.
That is an evening or two of decoding against pairs we can already produce -- an
entry and its file -- not the weeks this looked like when the answer was "textures
and models need resource support".

**And it sizes the fork's gap too**, since it is the same one. That branch
replaces whole archives by path and cannot inject an entry at all; we can inject
entries and cannot yet describe a resource. Neither has this qword.

### Finding a store from its name, calibrated on two we already had

The texture supplied through `update` came back "is in none of the 4 store(s)",
which is the answer that names the next gap rather than hiding it: `.ytd` belongs
to a store this project had never located.

Every store names itself in the image, once each -- `TxdStore`, `DrawableStore`,
`DwdStore`, `FragmentStore`, `MapDataStore` -- and the route from the name to the
instance is the same every time:

```
the name string
  -> the one lea rdx pointing at it              (+0x2B8758B for TxdStore)
  -> back to the prologue 48 8B C4 53 48 83 EC 40
  -> the one E8 that calls it
  -> the lea rcx immediately before that call
```

`this` arrives in rcx from the caller, so the instance is the caller's business
and that `lea` is it. The constructor itself is recognisable: it takes the name
in rdx, writes two size constants into its frame, and ends by storing a vtable.

**The calibration is what makes the results usable.** Run against `ClipStore` the
recipe produces `0x5A9B830` and against `ClothStore` `0x5A8A810` -- the two
addresses this project has been using since August, arrived at from a completely
different direction. Two out of two.

So:

| store | address | how |
|---|---|---|
| ClipStore | `0x5A9B830` | known, and reproduced |
| ClothStore | `0x5A8A810` | known, and reproduced |
| **TxdStore** | **`0x5A9DC50`** | derived |
| **FragmentStore** | **`0x5A8ABE0`** | derived |

`MetaDataStore`, `DrawableStore`, `DwdStore` and `MapDataStore` use a different
constructor shape and the prologue is not within reach of their name -- worth
another look when one of them is needed, and MetaDataStore is already known
anyway.

Two false starts are worth recording because both looked like answers. The first
took a `lea rcx` near the name and got `0x5A9B508` for four different stores --
one global that several of these functions happen to sit next to. The second
looked for the call *after* the name, and the call is nine bytes after it: the
name is the last argument set up, so the instance is loaded before, not after.

### TxdStore confirmed, and why the timer only ever worked by luck

The derived address answered. With `0x5A9DC50` in the list the texture stopped
being "in none of the stores" and became:

```
update: "stream/beards/0xA5804433" is loaded right now -- will try again
```

A different refusal entirely, and the store having recognised the hash is the
confirmation the address needed.

**But "will try again" was not true**, and finding that out is worth more than
the address. `bind` ran once, forty-five seconds in. A store slot can only be
repointed while its asset is unloaded, and forty-five seconds into a session the
game has been drawing Arthur for half a minute -- his beard is loaded and stays
loaded.

**The countdown timer only went in because nobody was looking at a countdown.**
Its asset reads `pointer 0x0, 0 references` on any ordinary run, so the guard let
it through and the whole chain looked settled. It was settled for assets nothing
uses, which is a much smaller claim than the one that was made.

So the loop now starts at three seconds instead of forty-five, takes the image id
the moment the archive appears, and keeps trying for four minutes. Each refusal
is reported once per file rather than once per attempt.

**What that does not fix**, and it should be said now rather than discovered
later: an asset the game loads during startup and never releases cannot be
rebound this way at all. The window is "after our archive is mounted, before the
asset is first loaded", and for some assets that window may not exist. Beards
will say which kind this one is.

### Binding early broke the game, and would not have helped anyway

The reasoning for moving the bind from forty-five seconds to three was sound and
the premise was wrong. A slot can only be repointed while its asset is unloaded,
so going earlier ought to catch assets before the game starts using them. What it
actually produced was the game's own `Unknown error FFFFFFFF` on the loading
screen.

The same log says the move bought nothing:

```
[22:51:29] fileprobe: ours is mounted as image 0001
[22:51:29] update: the streaming table could not be read
[22:51:31] update: "core/countdown_timer" meta slot 423, 0048:027 -> 0001:000
[22:51:31] update: "stream/beards/0xA5804433" is in none of the 6 store(s)
```

At three seconds the streaming table was not readable. At five the texture was in
none of the stores -- including the two just added, which had recognised that
same hash on the previous run. **The stores are not populated that early.** So
there was nothing to bind to, and the only thing the early pass accomplished was
writing into a game still assembling itself.

Back to forty-five seconds, which never once misbehaved, keeping the retry, which
was the actual improvement: an asset busy at forty-five seconds now gets another
attempt every five seconds for four minutes instead of the single one it used to
get.

**What this leaves unsolved is the real question**, and it is now sharper than
before. A texture the game loads during startup and holds is loaded before any
moment at which we are allowed to write, and there may be no window at all. The
timer worked because nothing uses a countdown; that is a narrower result than it
looked, and widening it needs a different mechanism than repointing a slot --
most likely getting our archive mounted before the stores are filled, so the
game's own registration picks our entry up rather than us overwriting it
afterwards.

### The detour baseline, so a later run can be subtracted from it

2026-08-31, this plugin alone, probes and all. Seventeen functions in `RDR2.exe`
are redirected, every one of them ours:

```
+0x170028   +0x3193CC   +0x3200E8   +0x46A570   +0x564F38   +0x57A458
+0xE3BAB4   +0x25A82CC  +0x25A8928  +0x25A8970  +0x25A8C74  +0x25ADDD4
+0x25B260C  +0x25DD50C  +0x2B40ADC  +0x2BAB380  +0x2C7F9A8
```

`detours` used to label unmapped jump targets "probably RDR2.FusionFix.asi",
which was true while this was the only thing here using MinHook and becomes a lie
the moment anything else is. Two MinHook trampolines cannot be told apart by
address, so they are no longer labelled -- this list is what separates them.

**The run this is for.** Lenny's Mod Loader has had a working `stream` folder for
years, which is exactly the thing this project got stuck on: getting a loose file
into a store slot for an asset the game holds. So the answer exists and is not
ours. A session with LML installed *and a stream-folder mod in it* would show
which of the game's own functions it redirects, and anything beyond the seventeen
above is its.

That is a fact about `RDR2.exe` -- an address in the game and a jump target --
rather than about anybody's source, which is the same distinction this tool was
built on in August.

### The resource chain runs, and the payload is not acceptable

2026-08-31, 23:02. With the bind back at forty-five seconds the beard slot was
free and took the write:

```
update: "core/countdown_timer" meta slot 423, 0048:027 -> 0001:000
update: "stream/beards/0xA5804433" txd slot 46998, 0E39:033 -> 0001:001
update: 2 of 2 file(s) in place
```

The game then read that entry and died with its own `Unknown error FFFFFFFF`.

**That is a better failure than it looks.** Everything up to the read now works
for a resource: the name resolved through TxdStore, the derived store address
answered, the entry was accepted, the slot took the binding. What is wrong is how
the payload is framed, not whether any of this is reachable -- and the previous
crash, which was the early bind, is separately confirmed as a different fault
since this run bound late and still crashed.

**The sixteen-byte RSC8 header goes back in first**, because it was the
acknowledged guess: stripped on the reasoning that OpenIV writes one when it
extracts. Nothing measured it.

If that is not it, the next two suspects in order are the compressor field --
`0` in ours against `2` in every shipped entry examined -- and the extension id.
One at a time, because three changes at once make a working run uninformative.

**The LML question got no data.** The crash came at eighty seconds and the detour
report that would have named its hooks runs at a hundred and eighty.

### Where the resource line ends, and where it should have started

Two guesses, two runs, two crashes. Laying our entry beside a real one shows the
whole remaining difference is two fields:

```
ours : 33 44 80 A5 69 FF 05 01 92 90 00 40 01 00 00 00 00 03 00 00 02 00 17 00
real : 68 02 69 13 69 71 05 01 C3 28 00 A0 ED A5 00 10 90 08 00 00 02 00 0A 00
                    ^^ key FF against 71          compressor 0 against 2
```

The extension id and the resource bit match. What differs is that ours is
unencrypted and uncompressed -- and **no unencrypted or uncompressed resource
entry is known to exist**. `shaders_x64.rpf` has key `0xFF` and compressor 0, and
its entries are not resources. Every resource entry seen anywhere is both. It is
entirely possible the resource load path does not honour the sentinels, and
nothing on disk can settle that, because the only unencrypted data in the
installation is not a resource.

**And the run that would have tested the header hypothesis never tested it.** The
non-crashing session read `1 of 2 file(s) in place` -- the beard was "loaded right
now" and never bound, so the game never read our entry. "No crash without LML" was
not evidence about the payload; the crash correlates exactly with `2 of 2`, and
LML was only ever the lever that left the slot free at forty-five seconds.

### The route that was in these notes all along

`docs/research/README.md`, 2026-08-29, on what Lenny's Mod Loader hooks:

> `+0x2BAB690` is an asset-store method. It takes `(store, slot, request)`,
> computes `*(int *)(store + 8) + slot` [...] and loads the resource.

That is the `stream` folder, and it is not the path layer. **LML builds no
archive.** It intercepts the load and hands over bytes, which is why it needs no
entry format, no page flags, no compressor and no key -- the three things that
have now cost two crashes.

The prologue confirms the shape from the bytes: `rcx` the store, `edx` the slot,
`r8` a request whose `+0x00` is a pointer, with bytes at `+0x10` and `+0x11`.
Reading the rest by hand is exactly the move that cost those runs, and it wants
the decompiler rather than more squinting.

**So the archive route keeps what it earned** -- `.ymt` through a known store,
which is the timer and works -- and resources belong at `+0x2BAB690`, where the
question is "what bytes does this want" rather than "is our twenty-four byte
entry byte-perfect".

### `+0x2BAB690` decompiled: one function, all stores, the index already in hand

```c
ulonglong load(store, int slot, longlong* request)
{
    reader = (*request)[+8];
    FUN_7ff76c010758(desc, *request, request[1],
                     *(byte*)(request + 0x11), (char)request[2]);
    FUN_7ff76bfefe14(reader, desc);                  // the read
    FUN_7ff76c010a04(desc);

    FUN_7ff76c5ba514(store + 0x6C0, ..., reader, ..., &result);   // build the asset
    FUN_7ff76c59969c(&DAT_7ff76f49b0a0,
                     *(int *)(store + 8) + slot,     // base index + slot
                     &result);                       // register it
    FUN_7ff76c010fbc(*request, 0);                   // reset the request
}
```

Three things make this the right place, and all three are the opposite of what
the archive route demanded.

**~~`store` is a parameter, not a fixed instance.~~ Wrong, and corrected an hour
later.** `+0x2BAB690` has exactly two references: one in `.pdata` and one at
`0x7ff76d07f818`, inside `.rdata`. That is a vtable entry, so the function is one
class's virtual and `store` being a parameter is simply `this`. It covers one
store type, not all of them, and LML hooking two of these means two store types.

Which is what this document already said on 2026-08-29 -- "slot 10 of the store
whose object is at +0x5A89F40" -- and it is the second time in one evening that
not re-reading these notes cost something.

**The identity is already computed.** `*(int *)(store + 8) + slot` is the
streaming index, which is exactly the key `provider` already works in. A hook
here knows which asset is being loaded before any bytes move, with no name
lookup, no hash and no archive.

**And the bytes have one named source**: `reader`, taken from `(*request)[+8]`
and handed to `FUN_7ff76bfefe14`. That is where a substitution goes -- one
object, not a twenty-four byte entry that has to be byte-perfect in fields
nothing documents.

**What is inferred rather than read**: that this is how LML's stream folder
supplies a file. The measurement says it hooks this function; the decompilation
says what the function does; putting the two together is reasoning, not
evidence. What is not inferred is that the archive route needs a correct
compressor, key, extension id and page-flag qword, and this route needs none of
them.

**Next**, and it is one question: what `FUN_7ff76bfefe14(reader, desc)` reads
from, and whether `reader` can be pointed at a file of ours. Everything after it
-- building the asset, registering it under base index plus slot -- is the game's
own code doing the work it already does.

### One level down: the source is the request, not the reader

```c
// +0x2BAB690 calls
FUN_7ff76bfefe14(reader, desc)
    -> FUN_7ff76bfda830(reader, desc, byteswap, flag)
```

and `FUN_7ff76bfda830` turns out not to read a file at all. It writes a vtable
into its first argument, pulls fields out of its second through a helper, and
byte-swaps every one of them when the third argument is 1 -- big-endian source
data, which is to say console assets. Then it walks three arrays of 0x20, 0x18
and 0x10 byte records doing the same.

That is **deserialisation**, and it settles which way round the two objects go:
`reader` -- `(*request)[+8]` -- is the **destination being built**, and `desc` is
the **source**. My reading in the entry above had them the other way about.

So the data comes from `desc`, and `desc` is built one line earlier by

```c
FUN_7ff76c010758(desc, *request, request[1], byte at request+0x11, request[2])
```

out of `*request`. **`*request` is the file request**, and the function that
closes it at the end of the load -- `FUN_7ff76c010fbc(*request, 0)` -- agrees.

**So the substitution point is `*request`**, one field, before the descriptor is
built from it. Not the entry format, not the reader, and not the deserialiser,
which is type-specific and does exactly what it should once it is given the right
bytes.

That is also the shape `assetload` was probing in August at `+0x2BAB380`, which
is ClipStore's member of the same family. The probe concluded "too late to supply
data" because it looked at what slot 10 *receives*; this is the same call one
argument earlier, at the thing slot 10 receives it **from**.

### `*request` is a page list, not a filename

`FUN_7ff76c010758(desc, request, ...)` decompiled:

```c
desc[0] = request;
desc[1] = TLS[+0x14c8];  TLS[+0x14c8] = desc;   // push onto a per-thread stack
count   = request[0] + request[1];               // two byte counters, summed

for (i = 0; i < count; i++) {
    desc[...] = *(u64 *)(request + i*0x18 + 0x10);   // a pointer
    desc[...] = *(u64 *)(request + i*0x18 + 0x18);   // another
    desc[...] = *(u64 *)(request + i*0x18 + 0x20) & 0x00FFFFFFFFFFFFFF;
}
```

Two counters -- almost certainly virtual and physical pages -- then records of
`0x18` bytes from `+0x10`, each holding two pointers and a 56-bit field. **The
pages already exist by the time this runs.** The descriptor wraps them, pushes
itself onto a thread-local stack, and the deserialiser reads fields out of it.

That agrees with what `assetload` measured in August at the other end: prepared
resource pages, no file header, nothing left to supply.

**So the previous entry's "the substitution point is `*request`, one field" was
too optimistic**, and this is the third correction of the evening. Intervening
here means writing into those page buffers, not naming a different file.

### Where that actually leaves it

Writing into the buffers means laying our file out in the page layout the game
has already allocated -- so the page flags come back, but on our side rather than
in an archive entry, and with one decisive difference:

| | the archive route, which failed twice tonight | the page buffers |
|---|---|---|
| what has to be right | compressor, key id, extension id and a page-flag qword, four undocumented fields guessed from two examples | the layout the game has itself just computed |
| where the numbers are | nowhere -- inferred from other archives' entries | in the request, at runtime, readable |
| what a wrong guess costs | `Unknown error FFFFFFFF` | a probe that prints numbers |

The difference is not the amount of work. It is that one of them can be read off
and the other had to be guessed, and everything that went wrong tonight went
wrong in the guessing.

**Next**, and it is a probe rather than a question: hook one of these load
methods -- `assetload` already hooks ClipStore's at `+0x2BAB380` -- and print the
request. Two counters, the record array, and the sizes behind those pointers.
That says whether a file of ours can be poured into them, and it says it in
numbers.

### The load request, measured

2026-09-01. The hook on `+0x2BAB690` printed what the evening had only reasoned
about:

```
load: store 0x00007FF7F7DF9F40  slot 1997  base 278031  -> streaming index 280028
load:   1 + 0 = 1 page(s)
load:   [0] 0x0000000050000000  0x0000026FFB5C0000  packed 0x00000000090000

load: store 0x00007FF7F7DF9F40  slot 1901  base 278031  -> streaming index 279932
load:   1 + 0 = 1 page(s)
load:   [0] 0x0000000050000000  0x0000026FFB6C0000  packed 0x0000000000D0000
```

The store is `module + 0x5A89F40`, which is the one the August notes named for
this method. The rest reads straight off:

| field | value | what it is |
|---|---|---|
| counters | `1 + 0` | one page, and the two counts really are two kinds |
| record `+0x00` | `0x0000000050000000` | not an address -- a flag or size class, identical in both |
| record `+0x08` | `0x0000026FFB5C0000` | page-aligned heap: **the buffer** |
| record `+0x10` | `0x90000`, `0xD0000` | 576 KB and 832 KB: **the size** |

So a load request is a small list of allocated buffers with their sizes, and the
streaming index is right there beside them. Everything a substitution needs to
identify the asset is in the arguments, and everything it needs to place bytes is
in the record.

**The one question left went unanswered by my own mistake.** The probe dumped
bytes from the record's first field, which is `0x50000000` and not readable, so
the head never printed. The buffer is the second field. Fixed, and the next run
says whether those buffers arrive empty -- in which case a file can be poured
into them -- or already full, in which case this is as late as everything else
and the line ends here.

### Changed -- but by relocation, and that is the good answer

2026-09-01. Twenty-five of twenty-six buffers differ across the call, and what
differs settles the line:

```
before  00 00 00 00 00 00 00 00   80 EB 08 50 00 00 00 00
after   28 98 98 F5 F7 7F 00 00   80 EB CC F3 B8 01 00 00
```

The first eight bytes were zero and are now a pointer into the module: a vtable.
The next eight went from `0x5008EB80` to `0x1B8F3CCEB80` -- **and the low bytes
`80 EB` are unchanged**. That is not data arriving, it is a virtual address in
the `0x50000000` resource space being relocated into a real one. The bytes from
`+0x10` on are identical before and after.

So this call is the fixup, and the raw resource is already in the buffer when it
starts. The same conclusion `assetload` reached in August from the other end --
prepared resource pages, nothing left to supply -- except this time it is not a
dead end, because everything a substitution needs is in the arguments:

| | where |
|---|---|
| which asset | `*(int *)(store + 8) + slot`, in the arguments |
| where the raw bytes live | record `+0x08`, page-aligned |
| how many bytes | record `+0x10`, `0x90000` and the like |
| when they are raw | immediately before this call, unrelocated |

**A substitution is therefore: overwrite the buffer before the original runs, and
let the game relocate our data with its own code.** Nothing has to be guessed --
no compressor id, no key, no extension id, no page-flag qword in an entry. Bytes,
at a known address, of a known size.

Which is presumably why LML hooks this function.

**Stated as inference, because it is:** that overwriting the buffer works. The
measurement is that the buffer holds a resource with virtual pointers before the
call and a relocated one after. That the game would relocate *any* correctly laid
out resource put there is reasoning from how a fixup works, not something this
run showed.

### Writing into the buffer is allowed, and there are eleven store addresses

2026-09-01. Three requests harvested, all three written straight back with their
own bytes, no crash:

```
load: harvested 589824 bytes to ...\harvest\280028_589824.bin
load:   writing the same bytes back succeeded
load: harvested 851968 bytes to ...\harvest\279932_851968.bin
load:   writing the same bytes back succeeded
load: harvested 524288 bytes to ...\harvest\279986_524288.bin
load:   writing the same bytes back succeeded
```

**The write path is proved and no payload was involved in proving it**, which is
the separation every failure the night before was missing. From here only content
can be wrong.

And three real resources are on disk, taken out of the buffer before relocation:
61 to 66 per cent non-zero, all three with the same shape -- a null vtable, a
virtual pointer in the `0x50000000` space, and `30 44 52 50 79` at `+0x10`. Files
with a correct page layout that this project could not have constructed, and did
not have to.

### Eleven store addresses from the same recipe

Twenty-five names in the image end in `Store`, and eleven reach a constructor by
the route calibrated in August:

```
AnimStore        0x5A9B6D0      MapTypesStore     0x5A8ACF0
ClipStore        0x5A9B830      NetworkDefStore   0x5A8A8E0
ClothStore       0x5A8A810      PoseMatcherStore  0x5A9D910
ExprDictStore    0x5AD9CF0      ScaleformStore    0x5B28DA0
FragmentStore    0x5A8ABE0      ScriptStore       0x4A5CC50
TxdStore         0x5A9DC50
```

Three of them -- ClipStore, ClothStore, ExprDictStore -- come out at the
addresses this project already used, so the calibration is now three-way. The
other six are new, and they are exactly the "stores we do not know" that made the
first texture attempt fail.

**The store these harvests came from is not among them.** `module + 0x5A89F40`
uses a different constructor shape, like MetaDataStore and DrawableStore do. It
did not need to be named: the substitution is keyed on the streaming index, which
is in the arguments, and that is what the game is actually asking for.

### Two MinHooks on one function is the one thing that cannot be shared

2026-09-02. The first run with LML installed *and* `loadprobe` watching the store
load died at the start of the loading screen. It was not the derived store
addresses and not the ordering: **LML hooks `+0x2BAB690`, and since the day
before, so did we.**

Two MinHook engines on one function do not compose. The second to install copies
the already-patched prologue -- a jump -- into its trampoline, so calling "the
original" jumps back into the first detour and the stack runs out. This was
dismissed two days ago on the grounds that our hooks and LML's did not overlap,
which was true then and stopped being true when `loadprobe` was written.

**The entry is taken in the vtable instead of in the function.** Those two do
compose: our pointer is what the dispatch reads, we call whatever was there, and
whatever was there is LML's patched function. The vtable slot is at module
`+0x366F818`, found from the two references the function has, and it is checked
against `+0x2BAB690` before anything is written -- if something else is already
in it, the probe leaves it alone and says so.

It also puts us outermost, which is where this measurement wants to be: the
request can be read before LML sees it and again after, and the difference is the
answer.

### And a second fault in the same build, worth recording separately

`load_targets` ran from `init`, asking eleven store addresses for a hash before
any store was initialised. Even without a crash it could not have worked -- an
uninitialised store has nothing to find -- and every other probe in this project
waits for `assetstore::populated` first. This one does now.

Both faults were mine and both were introduced in the same sitting, which is what
happens when a probe is extended three times without a run in between.

### The vtable hook composes, confirmed in the same log that proves the diagnosis

2026-09-02, LML installed, no crash. And the log carries the evidence for why the
previous one died:

```
10:14:08  vfs.asi  ->  +0x25F6314  +0x25F64A4                          (2)
10:15:08  vfs.asi  ->  +0x25F6314  +0x25F64A4  +0x2BAB690  +0x2BAB784  (4)
```

**LML takes `+0x2BAB690` a minute in, not at load.** So the previous run had our
MinHook patch on it first and LML's second, which copied our jump into its
trampoline. Taking the vtable entry instead leaves the function to LML and the
two nest cleanly.

### And the measurement still did not happen, for a third timing reason

```
load: "0xA5804433" is in none of the stores
```

at twenty-four seconds, immediately after `assetstore::populated` first returned
true. That function asks ClipStore, and TxdStore fills later -- the same hash
resolved without trouble at forty-five seconds two days earlier, through
`provider::bind`.

So a single attempt turned a timing difference into a wrong answer, which is the
third time in two days that asking once at the wrong moment has produced
something that looked like a result. Names now stay pending and are asked for
again every two seconds until a store knows them.

### An inconclusive run, and why calling it a negative was wrong

2026-09-02. The target resolved -- `0xA5804433` is txd streaming index 144452 --
every beard length was cycled through, 424 loads went past, and none of them was
ours.

I read that as "the asset does not come through this function". rschi pointed out
what the reading assumed: **that it should have loaded at all.** A hash-named file
out of somebody's mod may belong to a beard length nobody is wearing, or to John
before he is playable. An asset that never loads cannot be seen loading, and
nothing in the run established that this one should have.

So it is inconclusive, not negative, and the difference matters -- the whole
question is whether textures stream through these functions, and a null result
that might just be the wrong asset cannot answer it.

**The measurement that does not depend on any one asset**: tally every distinct
store pointer that comes through, with counts. If the texture store never appears
across a whole session then textures do not stream here, whatever any single
beard was doing. If it does appear, the silence was about that file and not about
the path.

Two things are also fixed with it. `+0x2BAB784` is now watched as well -- LML
hooks two of these and we had taken one, which on its own could explain the
silence -- and 424 loads for a whole session was already low enough to suggest
that one of them covers a small part of what the game streams.

### Answered: textures do not stream through those two functions

2026-09-02, 794 loads through both hooked slots, from exactly two stores:

```
store module +0x5A8ACF0  base 275431  373 load(s)     MapTypesStore
store module +0x5A89F40  base 278031  421 load(s)     not yet named
```

**TxdStore, `+0x5A9DC50`, does not appear once.** So `+0x2BAB690` and
`+0x2BAB784` are the load methods of two store types and textures are not among
them -- which is the answer the single-asset run could not give, and it did not
depend on any beard loading.

It also confirms `MapTypesStore` at the address the name recipe derived: it is
real and in use.

**And it sharpens the question about LML.** Those two functions are exactly what
`vfs.asi` hooks in its second wave, so its stream folder reaches those two store
types this way -- and a texture in a stream folder must arrive by its other hook,
`+0x25F6314`, the path-to-device resolver.

Which contradicts something measured earlier and needs resolving rather than
papering over: `fileprobe` watched four file-device entry points across a full
session and saw `.rpf`, `.xml`, `.meta`, `.bin`, `.fxdb` and one `.PNG`, and no
`.ytd` at all. Either `+0x25F6314` is asked for paths those four never see, or
textures reach a stream folder some third way. That is the next thing to look at,
and it is a decompilation rather than a run.

**One obstacle to note before anyone tries**: LML hooks `+0x25F6314` too, and two
MinHook patches on one function is what killed the loading screen on 2026-09-02.
The vtable trick worked here because these were virtuals. Whether that one is
reachable the same way has not been checked.
