"""Is an image dump readable at the addresses we care about?

MinHook patches the first bytes of everything it hooks with a jump, and the
dumper copies those bytes like any others. A dump taken while the plugin is
hooked is blind at exactly the functions the plugin found interesting -- which
is how an hour of Ghidra analysis was wasted on 2026-08-23, on the one function
the dump had been taken to read.

    python tools/check-dump.py <dump.exe> [plugin.log] [rva ...]

Every address the plugin logged as hooked is checked, plus any RVA given. A
scan for jumps leaving the image was tried first and thrown away: encrypted and
padding bytes produce hundreds of thousands of false hits, and a check nobody
can trust is worse than no check.
"""

import re
import struct
import sys


# What a Microsoft x64 function tends to start with. Encrypted bytes almost
# never do, which is the point: "not zero" was not a test, it passed noise.
PROLOGUES = tuple(bytes.fromhex(h) for h in (
    "48895C24", "48894C24", "48895424", "48897424",
    "488BC4", "4C8BDC", "4883EC", "4881EC",
    "4053", "4055", "4056", "4057",
    "55488B", "534883", "564883", "574883",
    "CCCC",
))


def sections(path):
    with open(path, "rb") as f:
        head = f.read(0x2000)
    pe = struct.unpack_from("<I", head, 0x3C)[0]
    count = struct.unpack_from("<H", head, pe + 6)[0]
    opt = struct.unpack_from("<H", head, pe + 20)[0]
    base = struct.unpack_from("<Q", head, pe + 24 + 24)[0]
    out = []
    for i in range(count):
        o = pe + 24 + opt + i * 40
        name = head[o:o + 8].rstrip(b"\0").decode(errors="replace") or "(unnamed)"
        vsize, rva, rsize, ptr = struct.unpack_from("<IIII", head, o + 8)
        out.append((name, rva, vsize, ptr, rsize))
    return base, out


def hooked_rvas(log_path):
    """Every address the plugin said it hooked, as an RVA."""
    text = open(log_path, encoding="utf-8", errors="replace").read()
    base = re.search(r"RDR2\.exe base 0x([0-9A-Fa-f]+)", text)
    found = {}
    for match in re.finditer(r"hooked at (?:module \+)?0x([0-9A-Fa-f]+)", text):
        value = int(match.group(1), 16)
        if value > 0x100000000 and base:
            value -= int(base.group(1), 16)
        found[value] = True
    for match in re.finditer(r"\+0x([0-9A-Fa-f]+)[^\n]*hook", text):
        found[int(match.group(1), 16)] = True
    return sorted(found)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    dump = sys.argv[1]
    wanted = []
    for arg in sys.argv[2:]:
        if arg.lower().endswith(".log"):
            wanted += hooked_rvas(arg)
        else:
            wanted.append(int(arg, 0))

    base, secs = sections(dump)
    data = open(dump, "rb").read()
    print("image base 0x%X, %d bytes, %d address(es) to check" % (base, len(data), len(wanted)))

    bad = 0
    for rva in sorted(set(wanted)):
        hit = next((s for s in secs if s[1] <= rva < s[1] + max(s[2], s[4])), None)
        if hit is None:
            print("  +0x%-9X outside every section" % rva)
            continue
        head = data[hit[3] + (rva - hit[1]):][:8]
        shown = " ".join("%02X" % b for b in head)
        if head[:1] == bytes([0xE9]):
            note, ok = "HOOKED -- unreadable here", False
        elif not any(head):
            note, ok = "all zero -- not decrypted", False
        elif any(head.startswith(pro) for pro in PROLOGUES):
            note, ok = "function prologue", True
        else:
            note, ok = "not a prologue -- encrypted, or not a function start", False
        print("  +0x%-9X %s  %s" % (rva, shown, note))
        bad += 0 if ok else 1
    print("verdict: %s" % ("%d address(es) unusable" % bad if bad else "usable"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
