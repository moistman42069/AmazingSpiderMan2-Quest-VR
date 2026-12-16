"""TASM2 Quest VR: the Quest APK from RedMemories' TASM2 Revived APK, in one pass.

  1. smali: build/smali-src (apktool d of the base APK, made once) copied to build/stage/apk, the package renamed
     (io.github.moistman42069.tasm2revr, the same length as the old name), the manifest made the Quest's (OpenXR, the
     immersive game activity, our 2D launcher), the game's GL context asked for as ES 3 (OpenXR's minimum);
  2. apktool b: the game's dex, resources and manifest;
  3. our Java (the launcher and the VR bridge) with javac + d8: classes3.dex;
  4. our native library (clang++ from the NDK): lib/arm64-v8a/libtasm2.so, the wrapper the game's Java loads; the
     real runtime is shipped as libtasmr.so with its package paths and soname patched in place;
  5. the APK: apktool's output + classes3.dex + the libraries + the game data (assets/obb, stored) + our texts, then
     zipalign and apksigner (keys/tasm2vr.jks, made on the first build), and checks of what is in it.

Usage: python -I tools/build.py [--skip-apk] [--native-only]
"""
import argparse
import hashlib
import os
import re
import secrets
import shutil
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE_APK = Path(os.environ.get("TASM2_BASE_APK", "D:/Downloads/TASM2Revived.apk"))
BASE_SHA256 = None  # filled from notes/base_apk.sha256 when present (checked, not required)
JDK = Path("C:/RACQuest/toolchain/jdk17")
SDK = Path("C:/SM2Quest/toolchain/android")
NDK = SDK / "ndk/29.0.14206865"
BUILD_TOOLS = SDK / "build-tools/36.0.0"
ANDROID_JAR = SDK / "platforms/android-37.0/android.jar"
OPENXR = Path("C:/JakQuest/toolchain/openxr-android")
APKTOOL = ROOT / "toolchain/apktool.jar"

OLD_PKG = "com.redmemories.amazingspiderman2"
NEW_PKG = "io.github.moistman42069.tasm2revr"
assert len(OLD_PKG) == len(NEW_PKG)
JAVA_PKG = NEW_PKG + ".vr"

VERSION_FILE = ROOT / "VERSION"
BUILD = ROOT / "build"
STAGE = BUILD / "stage"
OUT = ROOT / "dist"


def run(cmd, cwd=None, env=None, quiet=False):
    shown = []  # never a password in a log
    for i, c in enumerate(str(c) for c in cmd):
        secret = c.startswith("pass:") or (i > 0 and str(cmd[i - 1]) in ("-storepass", "-keypass"))
        shown.append(("pass:***" if c.startswith("pass:") else "***") if secret else c)
    print("+", " ".join(shown), flush=True)
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env, capture_output=quiet, text=True)
    if r.returncode != 0:
        if quiet:
            print(r.stdout[-4000:], r.stderr[-4000:])
        sys.exit(f"failed ({r.returncode}): {cmd[0]}")
    return r


def java_env():
    env = dict(os.environ)
    env["JAVA_HOME"] = str(JDK)
    env["PATH"] = str(JDK / "bin") + os.pathsep + env.get("PATH", "")
    return env


def version():
    text = VERSION_FILE.read_text(encoding="utf8").strip()
    m = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", text)
    if not m:
        sys.exit("VERSION must be MAJOR.MINOR.PATCH")
    major, minor, patch = map(int, m.groups())
    return text, 100000 + major * 10000 + minor * 100 + patch


# ---------------------------------------------------------------- 1. smali

def decode_base():
    src = BUILD / "smali-src"
    if (src / "apktool.yml").is_file():
        return src
    if not BASE_APK.is_file():
        sys.exit(f"the base APK is missing: {BASE_APK}")
    run([JDK / "bin/java.exe", "-jar", APKTOOL, "d", "-f", "--no-assets", "-o", src, BASE_APK], env=java_env())
    return src


def replace_once(text, old, new, what):
    n = text.count(old)
    if n != 1:
        sys.exit(f"{what}: expected 1 match, found {n}")
    return text.replace(old, new)


VR_MANIFEST_TOP = """
    <uses-feature android:glEsVersion="0x00030002" android:required="true"/>
    <uses-feature android:name="android.hardware.vr.headtracking" android:required="true" android:version="1"/>
    <uses-feature android:name="android.hardware.touchscreen" android:required="false"/>
    <uses-feature android:name="android.hardware.gamepad" android:required="false"/>
    <uses-permission android:name="org.khronos.openxr.permission.OPENXR"/>
    <uses-permission android:name="org.khronos.openxr.permission.OPENXR_SYSTEM"/>
    <uses-permission android:name="android.permission.REQUEST_INSTALL_PACKAGES"/>
    <uses-permission android:name="android.permission.READ_EXTERNAL_STORAGE"/>
    <queries>
        <provider android:authorities="org.khronos.openxr.runtime_broker;org.khronos.openxr.system_runtime_broker"/>
        <intent><action android:name="org.khronos.openxr.OpenXRRuntimeService"/></intent>
        <intent><action android:name="org.khronos.openxr.OpenXRApiLayerService"/></intent>
    </queries>
"""

VR_MANIFEST_APP = f"""
        <meta-data android:name="com.oculus.supportedDevices" android:value="quest2|questpro|quest3|quest3s"/>
        <meta-data android:name="com.oculus.trade_cpu_for_gpu_amount" android:value="-1"/>
        <activity android:name="{JAVA_PKG}.LauncherActivity" android:exported="true" android:theme="@android:style/Theme.DeviceDefault.NoActionBar" android:configChanges="orientation|screenSize|screenLayout|keyboard|keyboardHidden|navigation|uiMode">
            <layout android:defaultWidth="1180dp" android:defaultHeight="760dp"/>
            <intent-filter>
                <action android:name="android.intent.action.MAIN"/>
                <category android:name="android.intent.category.LAUNCHER"/>
            </intent-filter>
        </activity>
        <provider android:name="{JAVA_PKG}.FileShare" android:authorities="{NEW_PKG}.vrfiles" android:exported="false" android:grantUriPermissions="true"/>
"""

# The game's activity is the immersive one. As Meta's panel-to-immersive pattern and the owner's other ports (SH3): its own
# process and its own task, so it is always its task's root. The game's GL2JNIActivity loads the native library only when
# isTaskRoot(), and GameActivity finish()es itself otherwise: started inside the 2D panel's task (0.1.0), it closed at
# once with no log.
GAME_ACTIVITY_VR = f""" android:process=":game" android:taskAffinity="{NEW_PKG}.game" android:launchMode="singleTask" android:excludeFromRecents="true" android:screenOrientation="landscape">
            <meta-data android:name="com.oculus.vr.focusaware" android:value="true"/>
            <intent-filter>
                <action android:name="android.intent.action.MAIN"/>
                <category android:name="org.khronos.openxr.intent.category.IMMERSIVE_HMD"/>
                <category android:name="com.oculus.intent.category.VR"/>
            </intent-filter>
        </activity>"""


def patch_manifest(path, ver_name, ver_code):
    text = path.read_text(encoding="utf8")
    text = text.replace(OLD_PKG, NEW_PKG)
    # versions (apktool.yml carries them too)
    # the Quest's entries, before <application>
    text = replace_once(text, "    <application ", VR_MANIFEST_TOP + "    <application ", "manifest <application>")
    text = replace_once(text, 'android:label="@string/icon_label" android:networkSecurityConfig',
                        'android:label="Amazing Spider-Man 2 VR" android:networkSecurityConfig', "app label")
    text = replace_once(text, 'android:debuggable="false" ', 'android:debuggable="false" android:extractNativeLibs="true" '
                        'android:isGame="true" ', "application attributes")
    # RedMemories' setup screen is no longer the launcher (ours is): its MAIN/LAUNCHER filter goes.
    m = re.search(r'(<activity [^>]*android:name="com\.redmemories\.asm2\.SetupActivity"[^>]*>)(.*?)(</activity>)', text, re.S)
    if not m:
        sys.exit("manifest: no SetupActivity")
    text = text[:m.start()] + m.group(1).replace('android:screenOrientation="sensorLandscape"',
                                                   'android:screenOrientation="landscape"') + "\n        </activity>" + text[m.end():]
    if "android.intent.category.LAUNCHER" in text:
        sys.exit("manifest: another LAUNCHER activity is left")
    # the game's activity: immersive on the Quest
    m = re.search(r'<activity ([^>]*)android:name="com\.gameloft\.android\.ANMP\.GloftASHM\.GameActivity"([^>]*)/>', text)
    if not m:
        sys.exit("manifest: no GameActivity")
    attrs = (m.group(1) + 'android:name="com.gameloft.android.ANMP.GloftASHM.GameActivity"' + m.group(2))
    attrs = attrs.replace(' android:screenOrientation="sensorLandscape"', "")
    text = text[:m.start()] + "<activity " + attrs + GAME_ACTIVITY_VR + text[m.end():]
    # our launcher and provider, at the end of <application>
    text = replace_once(text, "    </application>", VR_MANIFEST_APP + "    </application>", "manifest </application>")
    path.write_text(text, encoding="utf8")


def patch_apktool_yml(path, ver_name, ver_code):
    text = path.read_text(encoding="utf8")
    text = re.sub(r"versionCode: \d+", f"versionCode: {ver_code}", text)
    text = re.sub(r"versionName: \S+", f"versionName: {ver_name}-vr", text)
    path.write_text(text, encoding="utf8")


GL3_OLD = """    aput v4, v12, v3

    const/4 v3, 0x1

    const/4 v4, 0x2

    aput v4, v12, v3
"""
GL3_NEW = GL3_OLD.replace("const/4 v4, 0x2", "const/4 v4, 0x3")

# 0.6.4 THE EXIT CRASH (every exit and pause in the owner's logs: IllegalArgumentException at EGLImpl.eglDestroyContext from
# com.gameloft.glf.j.a, dex pc 23). The game's context factory makes its extra shared contexts and surfaces in arrays of
# getNumExtraContext()+1 slots; when one fails it copies them into shorter arrays it never stores back, so its destroy
# loop meets null slots, and gles_jni throws for a null context or surface. Its destroy now passes over a null one (and
# an index past the surfaces' array), as the main context too.
EGL_DESTROY_CTX_OLD = """    aget-object v1, v1, v0

    invoke-interface {p1, p2, v1}, Ljavax/microedition/khronos/egl/EGL10;->eglDestroyContext(Ljavax/microedition/khronos/egl/EGLDisplay;Ljavax/microedition/khronos/egl/EGLContext;)Z
"""
EGL_DESTROY_CTX_NEW = """    aget-object v1, v1, v0

    if-eqz v1, :tvr_no_context

    invoke-interface {p1, p2, v1}, Ljavax/microedition/khronos/egl/EGL10;->eglDestroyContext(Ljavax/microedition/khronos/egl/EGLDisplay;Ljavax/microedition/khronos/egl/EGLContext;)Z

    :tvr_no_context
"""
EGL_DESTROY_SURF_OLD = """    aget-object v1, v1, v0

    invoke-interface {p1, p2, v1}, Ljavax/microedition/khronos/egl/EGL10;->eglDestroySurface(Ljavax/microedition/khronos/egl/EGLDisplay;Ljavax/microedition/khronos/egl/EGLSurface;)Z

    add-int/lit8 v0, v0, 0x1
"""
EGL_DESTROY_SURF_NEW = """    if-eqz v1, :tvr_no_surface

    array-length v2, v1

    if-ge v0, v2, :tvr_no_surface

    aget-object v1, v1, v0

    if-eqz v1, :tvr_no_surface

    invoke-interface {p1, p2, v1}, Ljavax/microedition/khronos/egl/EGL10;->eglDestroySurface(Ljavax/microedition/khronos/egl/EGLDisplay;Ljavax/microedition/khronos/egl/EGLSurface;)Z

    :tvr_no_surface
    const/4 v2, 0x0

    add-int/lit8 v0, v0, 0x1
"""
EGL_DESTROY_MAIN_OLD = """    :cond_0
    invoke-interface {p1, p2, p3}, Ljavax/microedition/khronos/egl/EGL10;->eglDestroyContext(Ljavax/microedition/khronos/egl/EGLDisplay;Ljavax/microedition/khronos/egl/EGLContext;)Z
"""
EGL_DESTROY_MAIN_NEW = """    :cond_0
    if-eqz p3, :tvr_no_main_context

    invoke-interface {p1, p2, p3}, Ljavax/microedition/khronos/egl/EGL10;->eglDestroyContext(Ljavax/microedition/khronos/egl/EGLDisplay;Ljavax/microedition/khronos/egl/EGLContext;)Z

    :tvr_no_main_context
"""
# 0.6.4 THE SCREEN-RECORDING FREEZE: the game's GL view paused itself (GLSurfaceView.onPause, its EGL torn down, the
# game's onPause) whenever the Android WINDOW lost focus, and came back only when the window had it again. In the headset
# the window is never seen: Meta's recorder, the Quest menu and the system keyboard take that focus, and it need not come
# back (the game frozen, the headset holding its last picture). The window's focus is now always "had": a lost focus
# changes nothing. Pausing follows the activity (onPause/onResume: the headset off, the app left) and, for the Quest
# menu, the port holds the game itself while the headset does not give it the controllers (tasm2vr.cpp hold_frame).
FOCUS_OLD = """    sput-boolean p1, Lcom/gameloft/glf/GL2JNIView;->a:Z
"""
FOCUS_NEW = """    const/4 v0, 0x1

    sput-boolean v0, Lcom/gameloft/glf/GL2JNIView;->a:Z
"""
FOCUS_LOST_OLD = """    :cond_1
    invoke-virtual {p0}, Lcom/gameloft/glf/GL2JNIView;->a()V

    goto :goto_0
.end method"""
FOCUS_LOST_NEW = """    :cond_1
    goto :goto_0
.end method"""


def stage_smali(ver_name, ver_code):
    src = decode_base()
    dst = STAGE / "apk"
    shutil.rmtree(dst, ignore_errors=True)
    shutil.copytree(src, dst)
    changed = 0
    for folder in ("smali", "smali_classes2"):
        for f in (dst / folder).rglob("*.smali"):
            b = f.read_bytes()
            if OLD_PKG.encode() in b:
                f.write_bytes(b.replace(OLD_PKG.encode(), NEW_PKG.encode()))
                changed += 1
    if changed < 15:
        sys.exit(f"only {changed} smali files named the package: not the base APK this script knows")
    # the game's GL context: ES 3 (OpenXR's minimum; the game's GLSL ES 1.00 shaders run as they are)
    j = dst / "smali/com/gameloft/glf/j.smali"
    jt = replace_once(j.read_text(encoding="utf8"), GL3_OLD, GL3_NEW, "GL context version")
    jt = replace_once(jt, EGL_DESTROY_CTX_OLD, EGL_DESTROY_CTX_NEW, "j's destroy: extra contexts")
    jt = replace_once(jt, EGL_DESTROY_SURF_OLD, EGL_DESTROY_SURF_NEW, "j's destroy: extra surfaces")
    jt = replace_once(jt, EGL_DESTROY_MAIN_OLD, EGL_DESTROY_MAIN_NEW, "j's destroy: the main context")
    j.write_text(jt, encoding="utf8")
    view = dst / "smali/com/gameloft/glf/GL2JNIView.smali"
    m = re.search(r"\.method public onWindowFocusChanged\(Z\)V.*?\.end method", view.read_text(encoding="utf8"), re.S)
    if not m:
        sys.exit("smali: no GL2JNIView.onWindowFocusChanged")
    vt = view.read_text(encoding="utf8")
    body = replace_once(m.group(0), FOCUS_OLD, FOCUS_NEW, "the view's focus: always had")
    body = replace_once(body, FOCUS_LOST_OLD, FOCUS_LOST_NEW, "the view's focus: a lost focus pauses nothing")
    view.write_text(vt[:m.start()] + body + vt[m.end():], encoding="utf8")
    # RedMemories' setup screen starts the game: a new task (NEW_TASK | CLEAR_TASK, with NO_ANIMATION as before), and the
    # panel's task goes (finishAndRemoveTask), Meta's panel-to-immersive transition.
    setup = dst / "smali_classes2/com/redmemories/asm2/SetupActivity.smali"
    text = setup.read_text(encoding="utf8")
    m = re.search(r"\.method private startGame\(\)V.*?\.end method", text, re.S)
    if not m:
        sys.exit("smali: no SetupActivity.startGame")
    body = m.group(0)
    body = replace_once(body, "const/high16 v1, 0x10000\n", "const v1, 0x10018000\n", "startGame's flags")
    body = replace_once(body, "Lcom/redmemories/asm2/SetupActivity;->finish()V",
                        "Lcom/redmemories/asm2/SetupActivity;->finishAndRemoveTask()V", "startGame's finish")
    setup.write_text(text[:m.start()] + body + text[m.end():], encoding="utf8")
    # The game's activity reports a Java crash to the launcher (GameHooks, ours): first thing in onCreate.
    game = dst / "smali/com/gameloft/android/ANMP/GloftASHM/GameActivity.smali"
    super_call = "    invoke-super {p0, p1}, Lcom/gameloft/glf/GL2JNIActivity;->onCreate(Landroid/os/Bundle;)V\n"
    hook = f"    invoke-static {{p0}}, L{JAVA_PKG.replace('.', '/')}/GameHooks;->onCreate(Landroid/app/Activity;)V\n\n"
    game.write_text(replace_once(game.read_text(encoding="utf8"), super_call, hook + super_call, "GameActivity.onCreate"),
                    encoding="utf8")
    patch_manifest(dst / "AndroidManifest.xml", ver_name, ver_code)
    patch_apktool_yml(dst / "apktool.yml", ver_name, ver_code)
    print(f"smali: {changed} files renamed to {NEW_PKG}")
    return dst


def build_base(stage_dir):
    out = BUILD / "base-unsigned.apk"
    if out.exists():
        out.unlink()
    run([JDK / "bin/java.exe", "-jar", APKTOOL, "b", "-f", "-o", out, stage_dir], env=java_env())
    return out


# ---------------------------------------------------------------- 3. our Java

def build_java():
    src = ROOT / "src/java"
    classes = BUILD / "java-classes"
    shutil.rmtree(classes, ignore_errors=True)
    classes.mkdir(parents=True)
    files = sorted(src.rglob("*.java"))
    if not files:
        sys.exit("no Java sources in src/java")
    run([JDK / "bin/javac.exe", "-encoding", "UTF-8", "--release", "8", "-nowarn", "-Xlint:-options",
         "-classpath", ANDROID_JAR, "-d", classes] + files, env=java_env())
    dex_dir = BUILD / "java-dex"
    shutil.rmtree(dex_dir, ignore_errors=True)
    dex_dir.mkdir()
    class_files = sorted(classes.rglob("*.class"))
    run([BUILD_TOOLS / "d8.bat", "--release", "--min-api", "24", "--lib", ANDROID_JAR, "--output", dex_dir]
        + class_files, env=java_env())
    dex = dex_dir / "classes.dex"
    if not dex.is_file():
        sys.exit("d8 made no classes.dex")
    return dex


# ---------------------------------------------------------------- 4. native

def ndk_bin(name):
    return NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin" / name


NATIVE_SOURCES = [
    "src/native/core/log.cpp",
    "src/native/core/wrap.cpp",
    "src/native/core/got.cpp",
    "src/native/core/host.cpp",
    "src/native/core/crash.cpp",
    "src/native/core/profile.cpp",
    "src/native/gl/gl_layer.cpp",
    "src/native/gl/skin_ik.cpp",
    "src/native/audio/sound_feel.cpp",
    "src/native/vr/tasm2vr.cpp",
    "src/native/vr/vr_menu.cpp",
    "src/native/vr/game_events.cpp",
    "src/native/vr/game_options.cpp",
    "src/native/vr/settings.cpp",
    "src/native/vr/motion.cpp",
    "src/native/vr/overlay.cpp",
    "src/native/vr/player.cpp",
    "src/native/vr/minimap.cpp",
    "src/native/vr/civilians.cpp",
    "src/native/vr/cutscene.cpp",
    "src/native/vr/engine_camera.cpp",
    "src/native/vr/space_warp.cpp",
    "src/native/vr/space_warp_math.cpp",
    "src/native/vr/phone.cpp",
    "src/native/vr/spidey_sense.cpp",
    "src/native/vr/swing_drive.cpp",
    "src/native/game/guest.cpp",
    "src/native/xr/xr_openxr.cpp",
]


def build_native(ver_name):
    # (0.6.4's phone.cpp was once left out of the list: its PC test built it by itself, the link would have failed)
    missed = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "src/native").rglob("*.cpp")
                    if p.relative_to(ROOT).as_posix() not in NATIVE_SOURCES)
    if missed:
        sys.exit("build: not in NATIVE_SOURCES: " + ", ".join(missed))
    obj_dir = BUILD / "native-obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    cxx = ndk_bin("clang++.exe")
    target = "--target=aarch64-linux-android29"
    flags = [target, "-std=c++20", "-O2", "-fPIC", "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections",
             "-Wall", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-missing-braces", "-g",
             f"-I{ROOT / 'src/native'}", f"-I{ROOT / 'src/native/xr'}",
             f"-I{OPENXR / 'prefab/modules/headers/include'}", "-DXR_USE_GRAPHICS_API_OPENGL_ES",
             "-DXR_USE_PLATFORM_ANDROID", f"-DTASM2VR_PACKAGE=\"{NEW_PKG}\"",
             f"-DTASM2VR_VERSION=\"{ver_name}\""]
    objs = []
    for s in NATIVE_SOURCES:
        src = ROOT / s
        obj = obj_dir / (src.stem + ".o")
        objs.append(obj)
        deps = [src, VERSION_FILE] + list((ROOT / "src/native").rglob("*.h"))
        if obj.exists() and obj.stat().st_mtime > max(d.stat().st_mtime for d in deps):
            continue
        run([cxx] + flags + ["-c", src, "-o", obj])
    lib_dir = BUILD / "native-lib"
    lib_dir.mkdir(parents=True, exist_ok=True)
    loader = OPENXR / "jni/arm64-v8a/libopenxr_loader.so"
    so = lib_dir / "libtasm2.so"
    run([cxx, target, "-shared", "-o", so] + objs + [
        f"-L{loader.parent}", "-lopenxr_loader", "-lEGL", "-lGLESv3", "-landroid", "-llog", "-ldl", "-lm",
        "-static-libstdc++", "-Wl,--gc-sections", "-Wl,-z,max-page-size=16384", "-Wl,--no-undefined",
        "-Wl,-soname,libtasm2.so", "-Wl,--exclude-libs,ALL", "-Wl,--build-id=sha1"])
    stripped = lib_dir / "libtasm2.stripped.so"
    run([ndk_bin("llvm-strip.exe"), "--strip-unneeded", "-o", stripped, so])
    return stripped, loader


def elf_dynamic_string(data, tag):
    """The file offset of the string DT_<tag> names (64-bit little-endian ELF)."""
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    loads = []
    dyn = None
    for i in range(phnum):
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            "<IIQQQQQQ", data, phoff + i * phentsize)
        if p_type == 1:
            loads.append((p_vaddr, p_offset, p_filesz))
        if p_type == 2:
            dyn = (p_offset, p_filesz)

    def v2o(v):
        for va, off, sz in loads:
            if va <= v < va + sz:
                return off + v - va
        sys.exit("ELF: address outside its segments")
    strtab = None
    value = None
    for k in range(dyn[0], dyn[0] + dyn[1], 16):
        t, v = struct.unpack_from("<qQ", data, k)
        if t == 5:
            strtab = v
        if t == tag:
            value = v
    return v2o(strtab) + value


REAL_RUNTIME_SHA256 = None  # checked against re/bin/libtasm2.so's at first build (notes/runtime.sha256)


def patch_runtime():
    """RedMemories' runtime (lib/arm64-v8a/libtasm2.so in the base APK) as libtasmr.so: its 11 package paths renamed
    (same length) and its soname made libtasmr.so, so that it and our wrapper are two libraries to the linker."""
    with zipfile.ZipFile(BASE_APK) as z:
        data = bytearray(z.read("lib/arm64-v8a/libtasm2.so"))
        aot = z.read("lib/arm64-v8a/libtasm2aot.so")
        guest = z.read("lib/arm64-v8a/libtasm2arm32.so")
    digest = hashlib.sha256(data).hexdigest()
    pinned = ROOT / "notes/runtime.sha256"
    if pinned.is_file() and pinned.read_text().strip() != digest:
        sys.exit("the base APK's runtime is not the one this build knows (notes/runtime.sha256)")
    count = data.count(OLD_PKG.encode())
    if count != 11:
        sys.exit(f"the runtime names the package {count} times, not 11")
    data = bytearray(bytes(data).replace(OLD_PKG.encode(), NEW_PKG.encode()))
    off = elf_dynamic_string(data, 14)  # DT_SONAME
    if data[off:off + 12] != b"libtasm2.so\0":
        sys.exit("the runtime's soname is not libtasm2.so")
    data[off:off + 12] = b"libtasmr.so\0"
    out = BUILD / "native-lib/libtasmr.so"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    (BUILD / "native-lib/libtasm2aot.so").write_bytes(aot)
    (BUILD / "native-lib/libtasm2arm32.so").write_bytes(guest)
    return out


# ---------------------------------------------------------------- 5. the APK

TEXT_ASSETS = ["whats_new.txt", "credits.txt", "controls.txt", "hints.txt", "third_party_notices.txt"]


def keystore():
    keys = ROOT / "keys"
    keys.mkdir(exist_ok=True)
    ks = keys / "tasm2vr.jks"
    props = keys / "keystore.properties"
    if ks.is_file() and props.is_file():
        pw = props.read_text(encoding="utf8").split("=", 1)[1].strip()
        return ks, pw
    pw = secrets.token_urlsafe(24)
    run([JDK / "bin/keytool.exe", "-genkeypair", "-keystore", ks, "-alias", "tasm2vr", "-keyalg", "RSA", "-keysize",
         "4096", "-validity", "36500", "-storepass", pw, "-keypass", pw, "-dname", "CN=TASM2 Quest VR"], env=java_env(),
        quiet=True)
    props.write_text(f"password={pw}\n", encoding="utf8")
    return ks, pw


def make_patch_obb():
    """The game's patch.obb with the port's changes (tools/vr_data.py: the VR tutorial lines, no FOV reduction)."""
    out_dir = BUILD / "vr-data"
    out_dir.mkdir(parents=True, exist_ok=True)
    orig = out_dir / "patch.orig.obb"
    made = out_dir / "patch.obb"
    if not orig.is_file():
        with zipfile.ZipFile(BASE_APK) as z, z.open("assets/obb/patch.obb") as src, open(orig, "wb") as dst:
            shutil.copyfileobj(src, dst, 8 << 20)
    tools = [ROOT / "tools" / n for n in ("vr_data.py", "lang.py", "obb.py")]
    if not made.is_file() or any(t.stat().st_mtime > made.stat().st_mtime for t in tools):
        run([sys.executable, "-I", ROOT / "tools/vr_data.py", orig, made])
    return made


def assemble(base_apk, dex3, libs, ver_name):
    OUT.mkdir(exist_ok=True)
    raw = BUILD / "unaligned.apk"
    with zipfile.ZipFile(base_apk) as base, zipfile.ZipFile(BASE_APK) as orig, \
            zipfile.ZipFile(raw, "w", allowZip64=True) as out:
        for info in base.infolist():
            if info.filename.startswith(("lib/", "META-INF/")) or info.filename == "classes3.dex":
                continue
            data = base.read(info.filename)
            zi = zipfile.ZipInfo(info.filename, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = info.compress_type
            out.writestr(zi, data)
        zi = zipfile.ZipInfo("classes3.dex", date_time=(2026, 1, 1, 0, 0, 0))
        zi.compress_type = zipfile.ZIP_DEFLATED
        out.writestr(zi, dex3.read_bytes())
        for name, path in libs.items():
            zi = zipfile.ZipInfo(f"lib/arm64-v8a/{name}", date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            out.writestr(zi, Path(path).read_bytes())
        # the game data, stored as in the base APK (SetupActivity reads them with openFd)
        patch_obb = make_patch_obb()
        for info in orig.infolist():
            if not info.filename.startswith("assets/"):
                continue
            if info.filename == "assets/obb/patch.obb":
                zi = zipfile.ZipInfo(info.filename, date_time=info.date_time)
                zi.compress_type = zipfile.ZIP_STORED
                zi.file_size = patch_obb.stat().st_size
                with open(patch_obb, "rb") as src, out.open(zi, "w") as dst:
                    shutil.copyfileobj(src, dst, 8 << 20)
                continue
            zi = zipfile.ZipInfo(info.filename, date_time=info.date_time)
            zi.compress_type = info.compress_type
            zi.file_size = info.file_size
            with orig.open(info) as src, out.open(zi, "w", force_zip64=info.file_size > 0x7FFFFFFF) as dst:
                shutil.copyfileobj(src, dst, 8 << 20)
        for name in TEXT_ASSETS:
            p = ROOT / "assets" / name
            if p.is_file():
                zi = zipfile.ZipInfo(f"assets/vr/{name}", date_time=(2026, 1, 1, 0, 0, 0))
                zi.compress_type = zipfile.ZIP_DEFLATED
                out.writestr(zi, p.read_bytes())
    aligned = BUILD / "aligned.apk"
    run([BUILD_TOOLS / "zipalign.exe", "-f", "-P", "16", "4", raw, aligned])
    final = OUT / f"TASM2QuestVR-{ver_name}.apk"
    ks, pw = keystore()
    run([BUILD_TOOLS / "apksigner.bat", "sign", "--ks", ks, "--ks-key-alias", "tasm2vr", "--ks-pass", f"pass:{pw}",
         "--key-pass", f"pass:{pw}", "--v1-signing-enabled", "true", "--v2-signing-enabled", "true",
         "--v3-signing-enabled", "true", "--out", final, aligned], env=java_env(), quiet=True)
    raw.unlink()
    aligned.unlink()
    return final


def verify(apk):
    with zipfile.ZipFile(apk) as z:
        names = {i.filename: i for i in z.infolist()}
    wanted = ["classes.dex", "classes2.dex", "classes3.dex", "resources.arsc", "AndroidManifest.xml",
              "lib/arm64-v8a/libtasm2.so", "lib/arm64-v8a/libtasmr.so", "lib/arm64-v8a/libtasm2aot.so",
              "lib/arm64-v8a/libtasm2arm32.so", "lib/arm64-v8a/libopenxr_loader.so",
              "assets/obb/main.obb", "assets/obb/patch.obb", "assets/obb/hd_textures.pak"]
    missing = [n for n in wanted if n not in names]
    if missing:
        sys.exit(f"{apk.name} lacks {missing}")
    for n in ("assets/obb/main.obb", "assets/obb/patch.obb", "assets/obb/hd_textures.pak"):
        if names[n].compress_type != zipfile.ZIP_STORED:
            sys.exit(f"{n} must be stored")
    tree = run([BUILD_TOOLS / "aapt2.exe", "dump", "xmltree", apk, "--file", "AndroidManifest.xml"], quiet=True).stdout
    for needle in ("com.oculus.intent.category.VR", "org.khronos.openxr.intent.category.IMMERSIVE_HMD",
                   "com.oculus.vr.focusaware", "android.hardware.vr.headtracking", "org.khronos.openxr.permission.OPENXR",
                   f"{JAVA_PKG}.LauncherActivity", NEW_PKG, "android.intent.category.LAUNCHER"):
        if needle not in tree:
            sys.exit(f"{apk.name}: the manifest lacks {needle}")
    if OLD_PKG in tree:
        sys.exit(f"{apk.name}: the manifest still names {OLD_PKG}")
    # the launch fix (0.2.0): the game's activity in its own ":game" process and task
    game = [e for e in re.split(r"\n\s*E: ", tree) if e.startswith("activity") and
            "com.gameloft.android.ANMP.GloftASHM.GameActivity" in e]
    if len(game) != 1 or ':process(0x01010011)=":game"' not in game[0] or f"{NEW_PKG}.game" not in game[0]:
        sys.exit(f"{apk.name}: GameActivity is not in its own :game process and task")
    print("manifest: GameActivity runs in :game, its own task")
    run([BUILD_TOOLS / "zipalign.exe", "-c", "-P", "16", "4", apk], quiet=True)
    run([BUILD_TOOLS / "apksigner.bat", "verify", apk], env=java_env(), quiet=True)
    badging = run([BUILD_TOOLS / "aapt2.exe", "dump", "badging", apk], quiet=True).stdout
    print(badging.splitlines()[0])
    digest = hashlib.sha256()
    with open(apk, "rb") as f:
        for chunk in iter(lambda: f.read(16 << 20), b""):
            digest.update(chunk)
    print(f"{apk}: {apk.stat().st_size / 1e9:.2f} GB, SHA-256 {digest.hexdigest()}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native-only", action="store_true", help="build the native library and stop")
    args = ap.parse_args()
    ver_name, ver_code = version()
    so, loader = build_native(ver_name)
    if args.native_only:
        print(so)
        return
    # the GL layer's shader injection against every one of the game's shaders (tools/shader_check.py mirrors
    # gl_layer.cpp's inject / inject_fragment: keep the two the same)
    run([sys.executable, "-I", ROOT / "tools/shader_check.py"])
    runtime = patch_runtime()
    # the port's guest hooks against the game's binary, by RedMemories' install rule (0.3.0: a hook on a blx made the
    # runtime abort the game at load)
    run([sys.executable, "-I", ROOT / "tools/hook_check.py", BUILD / "native-lib/libtasm2arm32.so"])
    dex3 = build_java()
    stage = stage_smali(ver_name, ver_code)
    base = build_base(stage)
    libs = {"libtasm2.so": so, "libtasmr.so": runtime, "libtasm2aot.so": BUILD / "native-lib/libtasm2aot.so",
            "libtasm2arm32.so": BUILD / "native-lib/libtasm2arm32.so", "libopenxr_loader.so": loader}
    apk = assemble(base, dex3, libs, ver_name)
    verify(apk)


if __name__ == "__main__":
    main()
