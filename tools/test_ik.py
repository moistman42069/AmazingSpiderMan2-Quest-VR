# Checks gl/skin_ik.cpp's skeleton table against notes/swarm/session13/spiderman_skeleton.json (names, parents, slots,
# bind poses, inverse binds), takes vr/overlay.cpp's hand (the touch's: its tables and finger_points, as written there)
# into build/tests/overlay_hand.inc, then builds tests/skin_ik_test.cpp (it includes src/native/gl/skin_ik.cpp and that)
# for the PC (LLVM for Windows' clang++) and runs it: it also checks the touch's hand is the hand skin_ik poses.
# Usage: python -I tools/test_ik.py     Exit 0 when every case holds.
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLANG = Path("C:/Program Files/LLVM/bin/clang++.exe")
JSON = ROOT / "notes/swarm/session13/spiderman_skeleton.json"
CPP = ROOT / "src/native/gl/skin_ik.cpp"
OVERLAY = ROOT / "src/native/vr/overlay.cpp"

NUM = r"(-?[0-9.]+(?:e[-+]?[0-9]+)?)f"


def check_table():
    j = json.loads(JSON.read_text())
    src = CPP.read_text(encoding="utf-8")
    rows = re.findall(r'\{"([A-Za-z0-9_]+)", (-?\d+), (-?\d+), \{' + NUM + ", " + NUM + ", " + NUM + r"\}, \{" +
                      NUM + ", " + NUM + ", " + NUM + ", " + NUM + r"\}\},", src)
    joints = j["joints"]
    if len(rows) != len(joints):
        sys.exit("test_ik: the table has %d joints, the JSON %d" % (len(rows), len(joints)))
    worst_p = worst_q = 0.0
    for row, x in zip(rows, joints):
        name, parent, slot = row[0], int(row[1]), int(row[2])
        if name != x["name"] or parent != x["parent_index"] or slot != x["skin_slot"]:
            sys.exit("test_ik: joint %s differs from the JSON's (%s, %s, %s)" % (name, x["name"], x["parent_index"],
                                                                              x["skin_slot"]))
        p = [float(v) for v in row[3:6]]
        q = [float(v) for v in row[6:10]]
        worst_p = max(worst_p, max(abs(a - b) for a, b in zip(p, x["bind_abs_pos"])))
        worst_q = max(worst_q, max(abs(a - b) for a, b in zip(q, x["bind_abs_quat_xyzw"])))
    m = re.search(r"const float kInverseBind\[kSlots_n\]\[12\] = \{(.*?)\n\};", src, re.S)
    if not m:
        sys.exit("test_ik: no kInverseBind in skin_ik.cpp")
    ib_rows = re.findall(r"\{([^{}]*)\},\s*// (\d+) (\S+)", m.group(1))
    slots = j["slots"]
    if len(ib_rows) != len(slots):
        sys.exit("test_ik: the table has %d inverse binds, the JSON %d" % (len(ib_rows), len(slots)))
    worst_ib = 0.0
    for (vals, sl, nm), s in zip(ib_rows, slots):
        v = [float(t.strip().rstrip("f")) for t in vals.split(",")]
        mm = s["inverse_bind_colmajor"]
        want = [mm[c * 4 + r] for c in range(4) for r in range(3)]
        if int(sl) != s["slot"] or nm != s["joint"] or len(v) != 12:
            sys.exit("test_ik: inverse bind row %s %s differs from the JSON's" % (sl, nm))
        worst_ib = max(worst_ib, max(abs(a - b) * (0.01 if i >= 9 else 1.0) for i, (a, b) in enumerate(zip(v, want))))
    print("table: %d joints, %d slots as the JSON's (worst: position %.1g, quaternion %.1g, inverse bind %.1g)" %
          (len(rows), len(ib_rows), worst_p, worst_q, worst_ib))
    if worst_p > 1e-3 or worst_q > 1e-6 or worst_ib > 1e-6:
        sys.exit("test_ik: the table's numbers are not the JSON's")


def overlay_hand(out):
    """vr/overlay.cpp's hand model, word for word, in a namespace of its own with the little it needs."""
    src = OVERLAY.read_text(encoding="utf-8")
    parts = []

    def find(start):
        i = src.find("\n" + start)
        if i < 0:
            sys.exit("test_ik: no `%s` in vr/overlay.cpp" % start)
        return i + 1

    def block(start):  # from the line starting `start` to the first line that starts with "}"
        i = find(start)
        j = src.find("\n}", i)
        k = src.find("\n", j + 1)
        return src[i:k if k >= 0 else len(src)] + "\n"

    def line(start):
        i = find(start)
        return src[i:src.find("\n", i)] + "\n"

    parts.append(line("float dot3("))
    parts.append(line("Vec3 cross3("))
    parts.append(block("Vec3 turn("))
    parts.append(block("constexpr Vec3 kHis["))
    parts.append(block("constexpr Vec3 kHinge["))
    parts.append(block("constexpr float kBend["))
    for start in ("constexpr Vec3 kThumbAxis", "constexpr float kThumbFlat", "constexpr Vec3 kWrist",
                  "constexpr float kBackMost", "Vec3 sized("):
        parts.append(line(start))
    parts.append(block("void finger_points("))
    head = ("// Made by tools/test_ik.py from src/native/vr/overlay.cpp (its hand, word for word): do not edit.\n"
            "namespace ov_hand {\n"
            "struct Vec3 {\n"
            "    float x, y, z;\n"
            "};\n"
            "inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }\n"
            "inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }\n"
            "inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }\n")
    out.write_text(head + "".join(parts) + "}  // namespace ov_hand\n", encoding="utf-8")


def main():
    check_table()
    if not CLANG.is_file():
        sys.exit("test_ik: no clang++ at %s" % CLANG)
    out = ROOT / "build/tests"
    out.mkdir(parents=True, exist_ok=True)
    exe = out / "skin_ik_test.exe"
    overlay_hand(out / "overlay_hand.inc")
    cmd = [str(CLANG), "-std=c++20", "-O1", "-Wall", "-Wno-unused-function", "-Wno-missing-braces",
           "-D_CRT_SECURE_NO_WARNINGS", "-I", str(ROOT / "src/native"), "-I", str(ROOT / "src/native/xr"),
           "-I", str(out), str(ROOT / "tests/skin_ik_test.cpp"), "-o", str(exe)]
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit("test_ik: the build failed")
    sys.exit(subprocess.run([str(exe)]).returncode)


if __name__ == "__main__":
    main()
