"""The port's own GLSL (raw strings beginning "#version" in src/native), each compiled with glslangValidator: a vertex
shader where it writes gl_Position, else a fragment shader. Usage: python -I tools/port_shader_check.py"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GLSLANG = Path("C:/RACQuest/toolchain/android/emulator/lib64/vulkan/glslangValidator.exe")
WORK = ROOT / "build/port-shader-check"


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    found = failed = 0
    for cpp in sorted((ROOT / "src/native").rglob("*.cpp")):
        text = cpp.read_text(encoding="utf-8", errors="replace")
        for i, m in enumerate(re.finditer(r'R"(\w*)\((#version[^\n]*\n.*?)\)\1"', text, re.S)):
            body = m.group(2)
            if "%" in body.split("\n", 1)[0]:
                continue  # a printf template, filled at run time
            stage = "vert" if "gl_Position" in body else "frag"
            path = WORK / f"{cpp.stem}_{i}.{stage}"
            path.write_text(body, encoding="utf-8")
            r = subprocess.run([str(GLSLANG), str(path)], capture_output=True, text=True)
            found += 1
            line = text.count("\n", 0, m.start()) + 1
            if r.returncode != 0:
                failed += 1
                print(f"BROKEN {cpp.relative_to(ROOT)}:{line} ({stage})\n{r.stdout.strip()}")
            else:
                print(f"ok {cpp.relative_to(ROOT)}:{line} ({stage})")
    print(f"{found} of the port's shaders, {failed} broken")
    return 1 if failed or not found else 0


if __name__ == "__main__":
    sys.exit(main())
