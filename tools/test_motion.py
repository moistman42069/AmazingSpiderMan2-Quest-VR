# Builds tests/motion_test.cpp with src/native/vr/motion.cpp for the PC (LLVM for Windows' clang++) and runs it.
# Usage: python -I tools/test_motion.py     Exit 0 when every case holds.
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLANG = Path("C:/Program Files/LLVM/bin/clang++.exe")


def main():
    if not CLANG.is_file():
        sys.exit("test_motion: no clang++ at %s" % CLANG)
    out = ROOT / "build/tests"
    out.mkdir(parents=True, exist_ok=True)
    exe = out / "motion_test.exe"
    cmd = [str(CLANG), "-std=c++20", "-O1", "-Wall", "-Wno-unused-function", "-Wno-missing-braces",
           "-D_CRT_SECURE_NO_WARNINGS", "-I", str(ROOT / "src/native"), "-I", str(ROOT / "src/native/xr"),
           str(ROOT / "tests/motion_test.cpp"), str(ROOT / "src/native/vr/motion.cpp"), "-o", str(exe)]
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit("test_motion: the build failed")
    # every case in both swing styles: 0 Physics (the default), 1 The game's own
    bad = [style for style in ("0", "1") if subprocess.run([str(exe), style]).returncode != 0]
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
