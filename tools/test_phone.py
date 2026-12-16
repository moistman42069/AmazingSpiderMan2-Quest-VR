# Builds tests/phone_test.cpp + src/native/vr/phone.cpp (its mesh, its hold; no GL) for the PC and runs it, then
# tests/PhoneJavaTest.java (the music player's order, the synthesized sounds) with the build's JDK (JDK17 overrides).
# Usage: python -I tools/test_phone.py     Exit 0 when every case holds.
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLANG = Path("C:/Program Files/LLVM/bin/clang++.exe")
JDK = Path(os.environ.get("JDK17", "C:/RACQuest/toolchain/jdk17"))
JAVA = ROOT / "src/java/io/github/moistman42069/tasm2revr/vr"


def java_test(out):
    classes = out / "phone_java"
    classes.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([str(JDK / "bin/javac.exe"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d",
                        str(classes), str(JAVA / "MusicQueue.java"), str(JAVA / "SfxSynth.java"),
                        str(ROOT / "tests/PhoneJavaTest.java")])
    if r.returncode != 0:
        sys.exit("test_phone: the Java test's build failed")
    return subprocess.run([str(JDK / "bin/java.exe"), "-cp", str(classes),
                           "io.github.moistman42069.tasm2revr.vr.PhoneJavaTest"]).returncode


def main():
    if not CLANG.is_file():
        sys.exit("test_phone: no clang++ at %s" % CLANG)
    out = ROOT / "build/tests"
    out.mkdir(parents=True, exist_ok=True)
    exe = out / "phone_test.exe"
    cmd = [str(CLANG), "-std=c++20", "-O1", "-Wall", "-Wno-unused-function", "-Wno-missing-braces",
           "-D_CRT_SECURE_NO_WARNINGS", "-DTVR_PHONE_NO_GL", "-I", str(ROOT / "src/native"),
           "-I", str(ROOT / "src/native/xr"), str(ROOT / "tests/phone_test.cpp"), str(ROOT / "src/native/vr/phone.cpp"),
           "-o", str(exe)]
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit("test_phone: the build failed")
    code = subprocess.run([str(exe)]).returncode
    sys.exit(java_test(out) or code)


if __name__ == "__main__":
    main()
