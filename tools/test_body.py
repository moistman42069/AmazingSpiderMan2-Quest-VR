# Builds tests/body_state_test.cpp (vr/body_state.h: the game's states to what he does, the tracker, the fall meter, the
# touch's and landings' strengths, the head's level yaw, the player's chest) for the PC (LLVM for Windows' clang++) and
# runs it.
# Usage: python -I tools/test_body.py     Exit 0 when every case holds.
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLANG = Path("C:/Program Files/LLVM/bin/clang++.exe")


def main():
    if not CLANG.is_file():
        sys.exit("test_body: no clang++ at %s" % CLANG)
    out = ROOT / "build/tests"
    out.mkdir(parents=True, exist_ok=True)
    exe = out / "body_state_test.exe"
    cmd = [str(CLANG), "-std=c++20", "-O1", "-Wall", "-Wno-unused-function", "-Wno-missing-braces",
           "-D_CRT_SECURE_NO_WARNINGS", "-I", str(ROOT / "src/native"), "-I", str(ROOT / "src/native/xr"),
           str(ROOT / "tests/body_state_test.cpp"), "-o", str(exe)]
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit("test_body: the build failed")
    sys.exit(subprocess.run([str(exe)]).returncode)


if __name__ == "__main__":
    main()
