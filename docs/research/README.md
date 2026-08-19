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
