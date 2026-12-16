"""The port's shader injection against the game's own shaders, offline: each of the game's GLSL ES 1.00 shaders
(re/data/x/effects/*.glsl, from effects.pak) is compiled with glslangValidator as it is and then as the port's GL layer
rewrites it (gl_layer.cpp inject() for vertex shaders, inject_fragment() for fragment shaders, mirrored here line for
line). A shader that compiled before and does not after is a fault of the injection.

Usage: python -I tools/shader_check.py
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EFFECTS = ROOT / "re/data/x/effects"
GLSLANG = Path("C:/RACQuest/toolchain/android/emulator/lib64/vulkan/glslangValidator.exe")
WORK = ROOT / "build/shader-check"


def find_main(s, start=0):
    """gl_layer.cpp find_main: the 'main' of 'void main(' outside comments."""
    i, n, prev = start, len(s), ""
    while i < n:
        ch = s[i]
        if ch == '/' and i + 1 < n and s[i + 1] == '/':
            while i < n and s[i] != '\n':
                i += 1
            continue
        if ch == '/' and i + 1 < n and s[i + 1] == '*':
            end = s.find("*/", i + 2)
            i = n if end < 0 else end + 2
            continue
        if ch.isalpha() or ch == '_':
            j = i
            while j < n and (s[j].isalnum() or s[j] == '_'):
                j += 1
            word = s[i:j]
            if word == "main" and prev == "void":
                k = j
                while k < n and s[k].isspace():
                    k += 1
                if k < n and s[k] == '(':
                    return i
            prev = word
            i = j
            continue
        if not ch.isspace():
            prev = ""
        i += 1
    return -1


def rename_mains(s):
    """gl_layer.cpp rename_mains: every 'void main(' renamed vr_main_ (one may be in each branch of an #if)."""
    frm, any_ = 0, False
    while True:
        at = find_main(s, frm)
        if at < 0:
            break
        s = s[:at] + "vr_main_" + s[at + 4:]
        frm = at + 8
        any_ = True
    return s if any_ else None


def inject_vertex(src):
    if "gl_Position" not in src or "vr_eye_corr" in src:
        return src
    out = rename_mains(src)
    if out is None:
        return src
    return (out + "\n"
            "uniform highp mat4 vr_eye_corr;\n"
            "void main()\n"
            "{\n"
            "    vr_main_();\n"
            "    highp vec4 vr_p = gl_Position;\n"
            "    highp vec4 vr_q = vr_eye_corr * vr_p;\n"
            "    if (vr_p.w > 0.0 && vr_p.z >= vr_p.w * 0.9999) vr_q.z = vr_q.w * (vr_p.z / vr_p.w);\n"
            "    gl_Position = vr_q;\n"
            "}\n")


def inject_fragment(src):
    if "vr_fade" in src or "gl_FragDepth" in src:
        return src
    if "CharDiffuseColor" not in src and "SilhouetteColor" not in src:
        return src
    out = rename_mains(src)
    if out is None:
        return src
    return (out + "\n"
            "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
            "#define VR_P highp\n"
            "#else\n"
            "#define VR_P mediump\n"
            "#endif\n"
            "uniform VR_P vec4 vr_fade;\n"
            "void main()\n"
            "{\n"
            "    if (vr_fade.z > 0.5 && gl_FragCoord.z < vr_fade.y) {\n"
            "        VR_P float vr_t = clamp((vr_fade.y - gl_FragCoord.z) / max(vr_fade.y - vr_fade.x, 0.0001), 0.0, 1.0);\n"
            "        VR_P vec2 vr_a = floor(mod(gl_FragCoord.xy, 4.0));\n"
            "        VR_P vec2 vr_h = floor(vr_a * 0.5);\n"
            "        VR_P vec2 vr_l = vr_a - vr_h * 2.0;\n"
            "        VR_P float vr_b = (mod(2.0 * vr_l.x + 3.0 * vr_l.y, 4.0) * 4.0 + mod(2.0 * vr_h.x + 3.0 * vr_h.y, 4.0)"
            " + 0.5) / 16.0;\n"
            "        if (vr_t >= vr_b) discard;\n"
            "    }\n"
            "    vr_main_();\n"
            "}\n")


def stage_of(name):
    low = name.lower()
    if re.search(r"(_fp|fp|_fs|fs|frag|_ps|ps)\.glsl$", low) or "fs_" in low:
        return "frag"
    if re.search(r"(_vp|vp|_vs|vs|vert)\.glsl$", low) or "vs_" in low:
        return "vert"
    return None


def read_shader(path):
    """A shader's text; many of effects.pak's are stored with every byte XOR 0xAB (the engine undoes it)."""
    raw = path.read_bytes()
    head = raw[:64]
    if head and sum(32 <= b < 127 or b in (9, 10, 13) for b in head) < len(head) * 0.9:
        decoded = bytes(b ^ 0xAB for b in raw)
        if sum(32 <= b < 127 or b in (9, 10, 13) for b in decoded[:64]) >= len(head) * 0.9:
            raw = decoded
    return raw.decode("utf8", errors="replace")


def compiles(text, stage, tag):
    text = re.sub(r"[^\x00-\x7f]", " ", text)  # the game's comments hold non-ASCII bytes the reference compiler refuses
    if not text.lstrip().startswith("#version"):
        text = "#version 100\n" + text
    path = WORK / f"{tag}.{stage}"
    path.write_text(text, encoding="utf8", newline="\n")
    r = subprocess.run([str(GLSLANG), str(path)], capture_output=True, text=True)
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def main():
    if not GLSLANG.is_file():
        sys.exit(f"no glslangValidator at {GLSLANG}")
    WORK.mkdir(parents=True, exist_ok=True)
    tested = broken = skipped = unchanged = 0
    for f in sorted(EFFECTS.glob("*.glsl")):
        stage = stage_of(f.name)
        if stage is None:
            skipped += 1
            continue
        src = read_shader(f)
        ok, _ = compiles(src, stage, f.stem + ".orig")
        if not ok:
            skipped += 1  # needs the engine's own defines to compile at all
            continue
        out = inject_fragment(src) if stage == "frag" else inject_vertex(src)
        if out == src:
            unchanged += 1
            continue
        tested += 1
        ok2, log = compiles(out, stage, f.stem + ".vr")
        if not ok2:
            broken += 1
            print(f"BROKEN by the injection: {f.name}\n{log}\n")
    print(f"{tested} shaders compiled before and after the injection, {broken} broken by it, {unchanged} left as they "
          f"are, {skipped} not compilable alone or not a stage")
    sys.exit(1 if broken else 0)


if __name__ == "__main__":
    main()
