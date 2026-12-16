# Names the "profile:" lines of a TASM2 Quest VR log (src/native/core/profile.cpp): which of the game's functions, of
# RedMemories' runtime's and of the port's the frame's time goes to.
# Usage: python -I tools/prof_sym.py "<log file>" [how many, default 40]
#   libtasm2aot.so*: the game's function (its address in the game's own library, as everywhere in HANDOFF.md)
#   libtasmr.so:     the runtime's function (re/host.dis)
#   libtasm2.so:     the port's (dist/TASM2QuestVR-<version>-libtasm2-symbols.so or build/native-lib's own)
import bisect
import re
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIAS = 0x1000000


def aot_table():
    data = (ROOT / "re/bin/libtasm2aot.so").read_bytes()
    phoff, phnum = struct.unpack_from("<Q", data, 0x20)[0], struct.unpack_from("<H", data, 0x38)[0]
    segs = []
    for i in range(phnum):
        typ, _, off, va, _, fsz, _, _ = struct.unpack_from("<IIQQQQQQ", data, phoff + i * 56)
        if typ == 1:
            segs.append((va, va + fsz, off))

    def at(va):
        for lo, hi, off in segs:
            if lo <= va < hi:
                return off + va - lo
        raise SystemExit("prof_sym: another libtasm2aot.so")
    n = 46158  # aot_function_count
    guest = struct.unpack_from("<%dI" % n, data, at(0xB0A4))
    host = struct.unpack_from("<%dQ" % n, data, at(0x70A6F58))
    rows = sorted((h, g - BIAS) for g, h in zip(guest, host) if h)
    return [r[0] for r in rows], [r[1] for r in rows]


def host_symbols():
    addr, name = [], []
    for line in open(ROOT / "re/host.dis", encoding="utf-8", errors="replace"):
        m = re.match(r"^([0-9a-f]{16}) <(.*)>:", line)
        if m:
            addr.append(int(m.group(1), 16))
            name.append(m.group(2))
    return addr, name


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__ or "prof_sym.py <log>")
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    places = defaultdict(Counter)
    callers = defaultdict(Counter)  # (lib, place) -> caller key ("off" same lib, "lib+off" another)
    shares = []
    for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
        m = re.search(r"profile: (\d+) samples (.*)", line)
        if m:
            shares.append(m.group(0))
            continue
        m = re.search(r"profile: called (\S+) ([0-9a-f]+): (.*)", line)
        if m:
            for key, n in re.findall(r"(\S+)\*(\d+)", m.group(3)):
                callers[(m.group(1), int(m.group(2), 16))][key] += int(n)
            continue
        m = re.search(r"profile: (\S+): (.*)", line)
        if m:
            for off, n in re.findall(r"([0-9a-f]+)\*(\d+)", m.group(2)):
                places[m.group(1)][int(off, 16)] += int(n)
    if not shares:
        sys.exit("prof_sym: no profile lines in that log")
    for s in shares[-12:]:
        print(s)
    for lib, c in places.items():
        total = sum(c.values())
        print("\n%s: %d samples in its hottest places" % (lib, total))
        out = Counter()
        if lib.startswith("libtasm2aot"):
            hosts, guests = aot_table()
            for off, n in c.items():
                # (a place is 64 bytes: the function its first byte is in, or the one that begins inside it)
                k = bisect.bisect_right(hosts, off + 63) - 1
                out["game 0x%x" % guests[k] if k >= 0 else "?"] += n
        elif lib == "libtasmr.so":
            addr, name = host_symbols()
            for off, n in c.items():
                k = bisect.bisect_right(addr, off + 63) - 1
                out[name[k] if k >= 0 else "?"] += n
        elif lib == "libtasm2.so":
            version = (ROOT / "VERSION").read_text().strip()
            so = ROOT / ("dist/TASM2QuestVR-%s-libtasm2-symbols.so" % version)
            exe = Path("C:/Program Files/LLVM/bin/llvm-symbolizer.exe")
            for off, n in c.items():
                name = "0x%x" % off
                if so.is_file() and exe.is_file():
                    r = subprocess.run([str(exe), "--obj=%s" % so, "0x%x" % (off + 32)], capture_output=True, text=True)
                    name = (r.stdout.splitlines() or [name])[0]
                out[name] += n
        else:
            for off, n in c.items():
                out["0x%x" % off] += n
        for name, n in out.most_common(top):
            print("  %5d  %4.1f%%  %s" % (n, 100.0 * n / total, name[:150]))
    # 0.6.1: the callers of the hottest places (the game's: its own addresses)
    if callers:
        hosts, guests = aot_table()
        def game(off):
            k = bisect.bisect_right(hosts, off) - 1
            return "game 0x%x+0x%x" % (guests[k], off - hosts[k]) if k >= 0 else "0x%x" % off
        print("\ncallers of the hottest places:")
        for (lib, place), c in sorted(callers.items(), key=lambda kv: -sum(kv[1].values()))[:15]:
            where = game(place) if lib.startswith("libtasm2aot") else "%s 0x%x" % (lib, place)
            print("  %s (%d samples with a caller):" % (where, sum(c.values())))
            for key, n in c.most_common(6):
                who = game(int(key, 16)) if "+" not in key and lib.startswith("libtasm2aot") else key
                print("      %5d  %s" % (n, who))


if __name__ == "__main__":
    main()
