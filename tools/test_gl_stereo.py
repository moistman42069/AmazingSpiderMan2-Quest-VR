# Builds tests/gl_stereo_test.cpp (it includes src/native/gl/gl_layer.cpp whole) with src/native/gl/skin_ik.cpp for the PC
# (LLVM for Windows' clang++) and runs it on a real OpenGL ES 3 driver: ANGLE's libEGL.dll and libGLESv2.dll, which VS
# Code (or any Electron app) has, on its software Vulkan device. Each case draws the same frames of a small fake game
# through the layer and with plain GL calls, once for each eye, and compares the pictures dot by dot.
# Usage: python -I tools/test_gl_stereo.py [--list] [--out FOLDER (pictures of what differs)] [--gl d3d11] [case ...]
# ANGLE_DIR: the folder of the two DLLs. GL_LAYER_SRC: another src/native to take the layer from (an older one, to see
# the cases that failed on it). Exit 0 when every case holds, or (said so) when there is no ANGLE here.
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LLVM = Path("C:/Program Files/LLVM/bin")
HEADERS = Path(os.environ.get("GLES_HEADERS", "C:/SM2Quest/toolchain/android/ndk/29.0.14206865/toolchains/llvm/prebuilt/"
                              "windows-x86_64/sysroot/usr/include"))
NATIVE = Path(os.environ.get("GL_LAYER_SRC", ROOT / "src/native"))
DLLS = ("libEGL.dll", "libGLESv2.dll")


def find_angle():
    if os.environ.get("ANGLE_DIR"):
        folders = [Path(os.environ["ANGLE_DIR"])]
    else:
        folders = []
        home = Path(os.environ.get("LOCALAPPDATA", "C:/none"))
        for base in (home / "Programs/Microsoft VS Code", Path("C:/Program Files/Microsoft VS Code")):
            if base.is_dir():
                folders += [base] + sorted(p for p in base.iterdir() if p.is_dir())
    for f in folders:
        if all((f / d).is_file() for d in DLLS) and (f / "vk_swiftshader.dll").is_file():
            return f
    return None


def import_library(dll, out):
    r = subprocess.run([str(LLVM / "llvm-readobj.exe"), "--coff-exports", str(dll)], capture_output=True, text=True)
    names = re.findall(r"^\s+Name: ((?:gl|egl)[A-Z]\w*)$", r.stdout, re.M)
    if not names:
        sys.exit("test_gl_stereo: no exports read from %s" % dll)
    d = out / (dll.stem + ".def")
    d.write_text("LIBRARY %s\nEXPORTS\n%s\n" % (dll.name, "\n".join(names)))
    lib = out / (dll.stem + ".lib")
    subprocess.run([str(LLVM / "llvm-dlltool.exe"), "-m", "i386:x86-64", "-d", str(d), "-l", str(lib)], check=True)
    return lib


def main():
    if not (LLVM / "clang++.exe").is_file():
        sys.exit("test_gl_stereo: no clang++ at %s" % LLVM)
    angle = find_angle()
    if angle is None or not (HEADERS / "GLES3/gl32.h").is_file():
        print("test_gl_stereo: SKIPPED, nothing tested: no %s here" %
              ("ANGLE (libEGL.dll, libGLESv2.dll, vk_swiftshader.dll: VS Code has them; or set ANGLE_DIR)" if angle is None
               else "GLES headers (%s)" % HEADERS))
        sys.exit(0)
    out = ROOT / "build/tests"
    inc = out / "gles_include"
    (inc / "sys").mkdir(parents=True, exist_ok=True)
    for d in ("EGL", "GLES3", "KHR"):
        shutil.copytree(HEADERS / d, inc / d, dirs_exist_ok=True)
    # (Android's: sizes and offsets are "long", 64 bits there, 32 on Windows)
    khr = inc / "KHR/khrplatform.h"
    khr.write_text(re.sub(r"(signed\s+long)\s+int(\s+khronos_(?:u?intptr|u?ssize)_t;)", r"\1 long int\2", khr.read_text()))
    # what Android has and Windows has not, as far as gl_layer.cpp asks
    (inc / "unistd.h").write_text("#pragma once\ntypedef int pid_t;\npid_t gettid();\n")
    (inc / "sys/syscall.h").write_text("#pragma once\n")
    libs = [import_library(angle / d, out) for d in DLLS]
    exe = out / "gl_stereo_test.exe"
    cmd = [str(LLVM / "clang++.exe"), "-std=c++20", "-O1", "-g", "-Wall", "-Wno-unused-function", "-Wno-missing-braces",
           "-Wno-language-extension-token", "-D_CRT_SECURE_NO_WARNINGS", "-DNOMINMAX", "-DEGL_NO_PLATFORM_SPECIFIC_TYPES",
           "-I", str(NATIVE), "-isystem", str(inc), str(ROOT / "tests/gl_stereo_test.cpp"),
           str(NATIVE / "gl/skin_ik.cpp"), *map(str, libs), "-o", str(exe)]
    if subprocess.run(cmd).returncode != 0:
        sys.exit("test_gl_stereo: the build failed")
    env = dict(os.environ)
    env["PATH"] = str(angle) + os.pathsep + env.get("PATH", "")
    try:
        r = subprocess.run([str(exe), *sys.argv[1:]], env=env, timeout=1200)
    except subprocess.TimeoutExpired:
        sys.exit("test_gl_stereo: no end after 20 minutes")
    sys.exit(r.returncode)


if __name__ == "__main__":
    main()
