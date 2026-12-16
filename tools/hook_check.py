"""The port's guest hooks (src/native/vr/game_events.cpp) against the game's ARM32 binary, as RedMemories' runtime will
see them. hooks::install_at moves the TWO instructions at a hook's address into a trampoline and writes
"ldr pc, [pc, #-4]; .word trampoline" over them; it calls fatal() (the whole game aborts at load: 0.3.0) when one
of them uses the PC in a way it cannot move. This mirrors its install_fn rule (and guest.cpp's runtime_can_move), and
also checks the words each hook expects and that no branch in the game lands on the second moved instruction.

Usage: python -I tools/hook_check.py [guest.so]   (default: build/native-lib/libtasm2arm32.so, else re/bin's)
Exit 1 on any problem.
"""
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# RedMemories' own hooks (their game_hooks::install: the 24 hooks::install_at calls in libtasmr.so, read from its
# disassembly in session 7). A port hook on one of them, or overlapping its moved pair, would move their jump.
RUNTIME_HOOKS = [0xA865E0, 0x3B1BAC, 0x3E9154, 0x626410, 0x330ED4, 0x61A08C, 0x61A094, 0x61A09C, 0x1B42F0, 0x1B656C,
                 0x1568BC, 0x1ABABC, 0xF83810, 0x13BFF8, 0x1D69D4, 0x5439A0, 0x1CCAB4, 0x20EA3C, 0x20E48C, 0x39AD64,
                 0x43D758, 0x1CAD68, 0xF83DA8, 0xF83B88]


def can_move(w):
    if (w & 0x0F7F0000) == 0x051F0000:
        return True  # ldr rX, [pc, #imm]
    if (w & 0x0FFF0FF0) == 0x008F0000 and (w >> 28) == 0xE and (w & 0xF) != 0xC:
        return True  # add rX, pc, rY
    if (w >> 24) == 0xEA:
        return True  # b (always)
    if (w & 0x0E000000) == 0x0A000000:
        return False
    if (w & 0x000F0000) == 0x000F0000:
        return False
    if (w & 0x0000F000) == 0x0000F000:
        return False
    if (w & 0x0000000F) == 0x0000000F:
        return False
    return True


def load(path):
    data = path.read_bytes()
    phoff = struct.unpack_from("<I", data, 0x1C)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    segs = []
    for i in range(phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, _, p_flags, _ = struct.unpack_from("<IIIIIIII", data, phoff + i * phentsize)
        if p_type == 1:
            segs.append((p_vaddr, p_offset, p_filesz, p_flags))
    return data, segs


def word_at(data, segs, va):
    for v, o, sz, _ in segs:
        if v <= va < v + sz - 3:
            return struct.unpack_from("<I", data, o + va - v)[0]
    return None


def hooks_from_source():
    text = (ROOT / "src/native/vr/game_events.cpp").read_text(encoding="utf8")
    found = []
    for m in re.finditer(r'list\.push_back\(\{\s*(0x[0-9a-fA-F]+)\s*,\s*"([^"]+)"\s*,\s*&\w+\s*,\s*(0x[0-9a-fA-F]+|0)'
                         r'\s*,\s*(0x[0-9a-fA-F]+|0)\s*\}\)', text):
        found.append((int(m.group(1), 16), m.group(2), int(m.group(3), 16), int(m.group(4), 16)))
    pushes = text.count("list.push_back(")
    if pushes != len(found):
        sys.exit(f"hook_check: {pushes} hooks in game_events.cpp, {len(found)} read (keep the one-line form)")
    return found


BIAS = 0x1000000  # the runtime maps the game at its file addresses + 16 MB (hooks::install_at adds it)


def aot_entries():
    """The guest function entries RedMemories' AOT library (libtasm2aot.so) has compiled, from its table (aot_function
    looks addresses up there; aot_route_to_runtime reroutes only an exact entry of it). Sorted, unbiased."""
    path = ROOT / "build/native-lib/libtasm2aot.so"
    if not path.is_file():
        path = ROOT / "re/bin/libtasm2aot.so"
    data = path.read_bytes()
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phnum = struct.unpack_from("<H", data, 0x38)[0]
    table = None
    for i in range(phnum):
        typ, _, off, va, _, fsz, _, _ = struct.unpack_from("<IIQQQQQQ", data, phoff + i * 56)
        if typ == 1 and va <= 0xB0A4 < va + fsz:
            table = off + 0xB0A4 - va
    if table is None:
        sys.exit("hook_check: the AOT table is not where it was (another libtasm2aot.so)")
    out = []
    while True:
        v = struct.unpack_from("<I", data, table + 4 * len(out))[0]
        if v == 0:
            break
        out.append(v - BIAS)
    if len(out) < 1000:
        sys.exit("hook_check: the AOT table reads short (another libtasm2aot.so)")
    return sorted(out)


def aot_hook_points():
    """The AOT library's own mid-function hook points (exports aot_hook_point_count: `mov w0, #n; ret`, and
    aot_hook_point: `adrp x8, page; add x8, x8, #off; ldr w0, [x8, w0, sxtw #2]; ret`). Unbiased. (2 in the shipped
    library: 0x3e9154 and 0x5439a0, RedMemories' own.)"""
    path = ROOT / "build/native-lib/libtasm2aot.so"
    if not path.is_file():
        path = ROOT / "re/bin/libtasm2aot.so"
    data = path.read_bytes()
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phnum = struct.unpack_from("<H", data, 0x38)[0]
    segs = []
    for i in range(phnum):
        typ, _, off, va, _, fsz, _, _ = struct.unpack_from("<IIQQQQQQ", data, phoff + i * 56)
        if typ == 1:
            segs.append((va, off, fsz))

    def word(va):
        for v, o, s in segs:
            if v <= va < v + s:
                return struct.unpack_from("<I", data, o + va - v)[0]
        sys.exit("hook_check: 0x%x is outside libtasm2aot.so" % va)

    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize, shnum = struct.unpack_from("<HH", data, 0x3A)
    secs = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    syms = {}
    for s in secs:
        if s[1] == 11:  # SHT_DYNSYM
            strtab = secs[s[6]]
            for k in range(s[5] // 24):
                name, _, _, _, value, _ = struct.unpack_from("<IBBHQQ", data, s[4] + k * 24)
                o = strtab[4] + name
                syms[data[o:data.index(b"\0", o)].decode()] = value
    if "aot_hook_point_count" not in syms or "aot_hook_point" not in syms:
        sys.exit("hook_check: libtasm2aot.so has no aot_hook_point exports (another library)")
    w = word(syms["aot_hook_point_count"])
    if (w & 0x7F800000) != 0x52800000:
        sys.exit("hook_check: aot_hook_point_count is not `mov w0, #n` (another library)")
    count = ((w >> 5) & 0xFFFF) << (16 * ((w >> 21) & 3))
    a = syms["aot_hook_point"]
    w1, w2 = word(a), word(a + 4)
    if (w1 & 0x9F000000) != 0x90000000 or (w2 & 0xFF800000) != 0x91000000:
        sys.exit("hook_check: aot_hook_point is not `adrp; add` (another library)")
    imm = (((w1 >> 5) & 0x7FFFF) << 2) | ((w1 >> 29) & 3)
    if imm & (1 << 20):
        imm -= 1 << 21
    table = (a & ~0xFFF) + (imm << 12) + (((w2 >> 10) & 0xFFF) << (12 if (w2 >> 22) & 1 else 0))
    out = [word(table + 4 * i) - BIAS for i in range(count)]
    if count > 64 or any(p <= 0 for p in out):
        sys.exit("hook_check: the AOT's hook points read wrong (another library)")
    return out


def branch_targets_into(data, segs, wanted):
    """Every B/BL (ARM, any condition) in the executable segments whose target is one of `wanted`."""
    hits = []
    for v, o, sz, flags in segs:
        if not flags & 1:
            continue
        words = struct.unpack_from(f"<{sz // 4}I", data, o)
        for k, w in enumerate(words):
            if (w & 0x0E000000) != 0x0A000000 or (w >> 28) == 0xF:
                continue
            off = w & 0x00FFFFFF
            if off & 0x00800000:
                off -= 0x01000000
            target = (v + 4 * k + 8 + 4 * off) & 0xFFFFFFFF
            if target in wanted:
                hits.append((v + 4 * k, target))
    return hits


def main():
    if len(sys.argv) > 1:
        guest = Path(sys.argv[1])
    else:
        guest = ROOT / "build/native-lib/libtasm2arm32.so"
        if not guest.is_file():
            guest = ROOT / "re/bin/libtasm2arm32.so"
    data, segs = load(guest)
    hooks = hooks_from_source()
    bad = 0
    for addr, name, e0, e1 in hooks:
        w0, w1 = word_at(data, segs, addr), word_at(data, segs, addr + 4)
        problems = []
        if addr & 3:
            problems.append("not ARM-aligned")
        for theirs in RUNTIME_HOOKS:
            if abs(theirs - addr) < 8:
                problems.append(f"overlaps RedMemories' own hook at 0x{theirs:x}")
        if sum(1 for a, _, _, _ in hooks if abs(a - addr) < 8) > 1:
            problems.append("overlaps another of the port's hooks")
        if w0 is None or w1 is None:
            problems.append("outside the binary")
        else:
            if e0 and w0 != e0:
                problems.append(f"holds {w0:08x}, expected {e0:08x}")
            if e1 and w1 != e1:
                problems.append(f"+4 holds {w1:08x}, expected {e1:08x}")
            if not e0 or not e1:
                problems.append("both words must be given (expect, expect2)")
            for w in (w0, w1):
                if not can_move(w):
                    problems.append(f"the runtime cannot move {w:08x} (it would abort the game)")
        if problems:
            bad += 1
            print(f"hook_check: {name} at 0x{addr:x}: " + "; ".join(problems))
        else:
            print(f"hook_check: {name} at 0x{addr:x}: {w0:08x} {w1:08x} can be moved")
    # Every hook must be an AOT function entry or one of the AOT's own hook points. RedMemories' aot::init (libtasmr.so
    # 0xc0918..0xc0f18) checks each installed hook so and, for any other address, logs "l'hook a ... non e' in
    # recomp/hooks.txt: motore ricompilato spento, tutto col JIT" and returns before setting the AOT up: the WHOLE game
    # then runs on the JIT (0.4.0, 0.5.0: 0x2ed3fc; 0.5.2, 0.5.3: 0x326ca4). A "route" hook on the function's entry does
    # not help: rt_call (0xc175c) runs an entry hook that returns false and then the AOT copy (0xc18d0), which never
    # meets the patched words inside. Hook a function called at that point instead (filter by the return address).
    import bisect
    entries = aot_entries()
    entry_set = set(entries)
    points = set(aot_hook_points())
    for addr, name, _, _ in hooks:
        if addr in entry_set or addr in points:
            continue
        bad += 1
        k = bisect.bisect_right(entries, addr) - 1
        inside = f"inside the AOT function at 0x{entries[k]:x}" if k >= 0 else "not in the AOT's table"
        print(f"hook_check: {name} at 0x{addr:x} is {inside}, not an entry or an AOT hook point: the runtime would turn "
              "the whole AOT engine off (everything on the JIT). Hook a function's entry instead.")
    into = branch_targets_into(data, segs, {a + 4 for a, _, _, _ in hooks})
    for src, target in into:
        bad += 1
        print(f"hook_check: a branch at 0x{src:x} lands on 0x{target:x}, inside a hook's moved pair")
    if bad:
        sys.exit(1)
    print(f"hook_check: {len(hooks)} hooks fit RedMemories' runtime ({guest.name})")


if __name__ == "__main__":
    main()
