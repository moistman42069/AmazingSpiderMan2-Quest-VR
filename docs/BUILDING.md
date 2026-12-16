# Building TASM2 Quest VR

`tools/build.py` makes the Quest APK from **RedMemories' TASM2 Revived APK** in one pass. This repository has only the
port's own code: the game, its data and RedMemories' runtime come from **your own copy of that APK**, and nothing of
them is ever committed here.

## What you need

| What | Version | Where build.py looks |
| --- | --- | --- |
| Windows 10 or 11 | (the script calls `.exe`/`.bat` tools and the NDK's `windows-x86_64` prebuilt) | |
| Python | 3.10 or newer | `python` on PATH (run everything with `python -I`) |
| TASM2 Revived APK by RedMemories | **v1.9.1** (1,541,695,661 bytes) | `TASM2_BASE_APK` environment variable (or the `BASE_APK` default at the top of build.py) |
| JDK | 17 | `JDK` at the top of build.py |
| Android SDK | build-tools **36.0.0**, platform **android-37.0** | `SDK` at the top of build.py |
| Android NDK | **29.0.14206865** | `SDK/ndk/29.0.14206865` |
| OpenXR loader for Android | the Khronos AAR, unpacked (`prefab/modules/headers/include`, `jni/arm64-v8a/libopenxr_loader.so`) | `OPENXR` at the top of build.py |
| apktool | 3.0.x (`apktool.jar`) | `toolchain/apktool.jar` in the repository root (ignored by git) |
| glslangValidator | any recent | `GLSLANG` in tools/shader_check.py and tools/port_shader_check.py |
| LLVM for Windows (PC tests only) | clang++ | `C:/Program Files/LLVM/bin` |

The paths at the top of `tools/build.py` (JDK, SDK, OPENXR) are the author's machine's: set them for yours. They name
toolchain folders only.

Get the TASM2 Revived APK from [RedMemories' releases](https://github.com/RedMemories/TheAmazingSpiderman2Revived/releases).
The port is made for **v1.9.1**: the wrapper finds the runtime's internals by name and checks their first bytes as the
game starts (a different runtime build turns the matching features off and says so in the log), and the guest hooks
are checked against that build's game binary at build time. A newer TASM2 Revived (1.10 came out in December 2026)
needs `tools/gen_host.py` run on its runtime and every hook checked again before it can be used.

## Build

```
set TASM2_BASE_APK=D:\path\to\TASM2Revived.apk
python -I tools/build.py                 # the whole APK: dist/TASM2QuestVR-<VERSION>.apk
python -I tools/build.py --native-only   # only build/native-lib/libtasm2.so (quick compile check)
```

What it does, in order:

1. **smali**: `apktool d` of the base APK (once, into `build/smali-src`), copied to a stage; the package renamed to
   `io.github.moistman42069.tasm2revr` (the same length as RedMemories', so the runtime's paths can be patched in
   place); the manifest made the Quest's (OpenXR, the immersive game activity in its own `:game` process and task, the
   2D launcher, `com.oculus.supportedDevices` quest2/questpro/quest3/quest3s); the game's GL context asked for as ES 3;
   the exit crash (null EGL contexts) and the window-focus pause patched in the game's own smali.
2. **apktool b**: the game's dex, resources and manifest.
3. **Java**: the launcher, the VR menu and the bridge (`src/java`), `javac --release 8` against `android.jar`, then
   `d8`: `classes3.dex`.
4. **Native**: `src/native` with the NDK's clang++ into `lib/arm64-v8a/libtasm2.so`, the wrapper the game's Java
   loads; RedMemories' runtime is shipped as `libtasmr.so` with its package paths and soname patched.
5. **Checks**: `tools/shader_check.py` (the GL layer's shader injection against every one of the game's shaders,
   which it reads from `re/data/x/effects`: extract them with `tools/obb.py`, or the check has nothing to test) and
   `tools/hook_check.py` (every guest hook at an AOT function entry the runtime can move, against the game's binary).
6. **The game's data**: `assets/obb/*` from the base APK, stored; `patch.obb` rebuilt by `tools/vr_data.py` (the
   tutorial lines told the VR way in English, the camera's FOV reduction off).
7. **The APK**: everything assembled with `assets/*.txt` under `assets/vr/`, zipaligned, signed with
   `keys/tasm2vr.jks` (made on the first build, its random password in `keys/keystore.properties`), then verified
   (the libraries, the stored data, the manifest, the `:game` process, zipalign, apksigner) and its SHA-256 printed.

The APK is about 1.5 GB: the game's data is inside it.

> [!WARNING]
> **Keep `keys/` private and backed up.** Android installs an update only over an APK signed with the same key, and
> the launcher's updater checks the signer too. An APK you build with your own key installs fine, but cannot update
> (or be updated by) the released one: uninstall first (your saves go with it).

## Tests on a PC

Each `tools/test_*.py` compiles its `tests/*.cpp` with LLVM's clang++ against the port's own sources and runs it:

```
python -I tools/test_camera.py    # eye views, flips, cutscene cameras
python -I tools/test_body.py      # body state, chest, reach
python -I tools/test_motion.py    # punches, web shots, dodges, flips, gating
python -I tools/test_web.py       # web strands, pull, sound-driven haptics
python -I tools/test_warp.py      # SpaceWarp motion and room deltas
python -I tools/test_gl_stereo.py # the GL layer against a real GLES driver (ANGLE from VS Code; GLES_HEADERS)
python -I tools/test_hints.py     # every hint the headset shows is in assets/hints.txt
```

and the rest (`test_civ`, `test_cutscene`, `test_ik`, `test_minimap`, `test_scene`, `test_touch`). `test_ik` checks the
IK's skeleton table against a dump of Spider-Man's skeleton made from the game's data, which is not published: without
it that test cannot run. `tools/port_shader_check.py` compiles the port's own GLSL.

## Other tools

| Tool | What it is for |
| --- | --- |
| `tools/obb.py` | Lists or extracts Gameloft's `.obb`/`.pak` containers (a ZIP with XOR'd headers) from your own APK |
| `tools/lang.py` | Reads and writes the game's `.lang` text tables (used by `vr_data.py`) |
| `tools/vr_data.py` | The game data the port changes, made at build time from the base APK's `patch.obb` |
| `tools/gen_host.py` | Regenerates `src/native/core/host_offsets.h` from a TASM2 Revived runtime's symbol table |
| `tools/hook_check.py` | The guest hooks against the game's binary, by the runtime's install rule |
| `tools/prof_sym.py` | Names the `profile:` lines of a player's log (where the frame's time goes) |
| `tools/arm32_*.py`, `tools/elf_xref.py` | Small helpers for finding strings and their users in the game's ARM binary |
| `scripts/gen_docs.py` | Writes docs/OPTIONS.md, CONTROLS.md, CHANGELOG.md and HINTS.md from the app's own texts |

## Where things are

```
src/native/core   the wrapper: JNI_OnLoad, the runtime's internals, GOT patching, logs, crash records, profiler
src/native/gl     the GL layer: record-and-replay stereo, per-eye projections, scene-sized targets, HUD routing
src/native/vr     the frame, camera, body IK, hands, gestures, swinging, flips, cutscenes, minimap, phone, menus,
                  haptics, SpaceWarp, settings (settings.h/.cpp read vr_settings.txt)
src/native/xr     the OpenXR session (xr.h, xr_openxr.cpp)
src/native/audio  sound-driven haptics (the runtime's OpenSL ES buffers)
src/native/game   guest hooks: the port's hooks into the game's code, through the runtime's own hook API
src/java/.../vr   LauncherActivity, Options (one list for the launcher and the headset), InGameOptions (the VR
                  menu), Config, GameHooks, LogExport, CrashReport, Updater, UpdatePolicy, FileShare
assets/           the launcher's texts: whats_new, controls, hints, credits, third_party_notices (UTF-8)
tests/            PC tests (C++), run by tools/test_*.py
```

Every option lives in `Options.java` (the launcher and the VR menu draw the same list) and is read by
`src/native/vr/settings.cpp` under the same key. A changed default of an existing option needs a `DEFAULT_CHANGES` row
and a higher `DEFAULTS_VERSION`, so players still at the old default move to the new one.
