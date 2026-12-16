# 0.6.4: every hint the headset shows is in assets/hints.txt (the launcher's Hints page and the VR menu's Hints tab read
# it), the VR menu's All controls tab reads assets/controls.txt, and the build packs both.
# Usage: python -I tools/test_hints.py     Exit 0 when every check holds.
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def literal_texts(source):
    """{key: text} of every g_menu.hint("key", "text" "more" ..., now) in a C++ source (adjacent literals joined)."""
    out = {}
    for m in re.finditer(r'g_menu\.hint\(\s*"([^"]+)"\s*,((?:\s*"(?:[^"\\]|\\.)*")+)\s*,', source):
        parts = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(2))
        out[m.group(1)] = "".join(parts).replace('\\"', '"')
    return out


def norm(s):
    return " ".join(s.split())


def main():
    failed = 0
    hints = (ROOT / "assets/hints.txt").read_text(encoding="utf8")
    lines = {norm(l) for l in hints.splitlines() if l.strip() and not l.startswith("## ")}
    found = {}
    for f in sorted((ROOT / "src/native/vr").glob("*.cpp")):
        found.update(literal_texts(f.read_text(encoding="utf8")))
    calls = sum(len(re.findall(r"g_menu\.hint\(", f.read_text(encoding="utf8")))
                for f in (ROOT / "src/native/vr").glob("*.cpp"))
    if calls != len(found):
        print(f"FAIL: {calls} g_menu.hint calls, {len(found)} read (a text not made of plain literals?)")
        failed += 1
    for key, text in sorted(found.items()):
        if norm(text) not in lines:
            print(f"FAIL: {key}: not in assets/hints.txt: {text!r}")
            failed += 1
        else:
            print(f"ok   {key}")
    if not hints.lstrip().startswith("## "):
        print("FAIL: hints.txt must begin with a '## ' section")
        failed += 1
    java = ROOT / "src/java/io/github/moistman42069/tasm2revr/vr"
    igo = (java / "InGameOptions.java").read_text(encoding="utf8")
    for want in ('"controls.txt"', '"hints.txt"'):
        if want not in igo:
            print(f"FAIL: InGameOptions.java does not read {want}")
            failed += 1
    if 'readAsset("hints.txt")' not in (java / "LauncherActivity.java").read_text(encoding="utf8"):
        print("FAIL: the launcher has no Hints page")
        failed += 1
    build = (ROOT / "tools/build.py").read_text(encoding="utf8")
    m = re.search(r"TEXT_ASSETS = \[([^\]]*)\]", build)
    if not m or '"hints.txt"' not in m.group(1) or '"controls.txt"' not in m.group(1):
        print("FAIL: tools/build.py does not pack hints.txt and controls.txt")
        failed += 1
    print(f"test_hints: {len(found)} hints checked, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
