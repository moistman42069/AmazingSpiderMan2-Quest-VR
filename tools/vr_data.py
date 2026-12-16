# TASM2 Quest VR: the game data the port changes, made from the base APK's patch.obb at build time (build.py).
#  - text.pak / text.EN.lang: the touch screen's tutorial and help lines told the VR way (the game shows them at the
#    places it teaches each thing, so the VR hints come where the game's own did). Other languages keep their own.
#  - GameOptions_Android.json: the camera's field-of-view reduction off (a phone's saving: things at the edges of a
#    narrowed view are left out, and the headset sees far wider than a phone's screen).
#   python -I vr_data.py <patch.obb in> <patch.obb out>
import json, re, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import lang, obb

# UI section key -> the VR line. Kept short: the game's boxes were made for the touch lines' lengths.
# (0.6.4: jumping and swinging told so that it is true in both swing styles: in Physics a trigger never jumps)
TEXTS = {
    'UI/UI_HELP_MiniMap_Desc': 'Press Menu to check the MAP!',
    'UI/UI_HELP_Jump_Desc': 'A to Jump! Hold a trigger and pull that hand to Swing!',
    'UI/UI_HELP_WebAttack_Desc': 'Thwip at them (or press B) for a web attack!',
    'UI/UI_HELP_MeleeAttack_Desc': 'Punch with a fist: jab, hook, uppercut (or X)!',
    'UI/UI_HELP_RangeAttack_Desc': 'Thwip (or B) for a ranged attack / Keep your arm out (or hold B) to seal a stunned enemy!',
    'UI/UI_HELP_Dodge_Desc': 'Lean, or push a palm at them (or Y), to counterattack!',
    'UI/UI_Camera_Tip': 'TURN YOUR HEAD OR THE RIGHT STICK TO LOOK AROUND',
    'UI/UI_ART_TF': 'Punch Fast',
    'UI/UI_TUTO_fireweb': 'Thwip (or press B) to shoot web',
    'UI/UI_TUTO_Walk': 'Use the left stick to move',
    'UI/UI_TUTO_Fight': 'Punch (or press X) to attack',
    'UI/UI_TUTO_Avoid': 'Lean or push a palm (or Y) to avoid an attack',
    'UI/UI_TUTO_Rotate': 'Use the right stick to turn',
    'UI/UI_TUTO_Jump': 'Press A to jump',
    'UI/UI_TUTO_Swing': 'Hold a trigger, then pull that hand to web-sling',
    'UI/UI_TUTO_Dizzy': "Continuously attacking an enemy can stun them; after you stun an enemy, thwip and keep your arm "
                        "out (or hold B) to seal them in Spidey's web and get a combo reward.",
    'UI/UI_TUTO_Grapple': 'Thwip (or press B) to grapple',
    'UI/UI_TUTO_IGM': 'Press Menu to open the In-Game Menu',
    'UI/UI_TUTO_Waypoint': 'Tap the map on your phone to set a waypoint',
    'UI/UI_TUTO_Waypoint_End': 'Tap BACK (or press B) to return to the game',
    'UI/UI_TUTO_Camera_Tuto': 'Use the right stick to move the camera',
    'UI/UI_TUTO_Fly': 'Use the right stick to aim at the destination.',
    'SKILL/Skills_webleft_description_01': "Spidey's webs can pull him straight up: hold a trigger, yank that hand down.",
    'SKILL/Skills_webleft_description_02': "Spidey's webs pull him even higher: hold a trigger, yank that hand down.",
    'SKILL/Skills_webleft_description_03': "Increases Spidey's vertical swing distance when you yank a web down.",
    # with a controller (the port is one to the game) these show, each by its button's picture
    'PUB/Controller_UI_TUTO_fireweb': 'Thwip or press: shoot web',
    'PUB/Controller_UI_TUTO_Fight': 'Punch or press: attack',
    'PUB/Controller_UI_TUTO_Avoid': 'Lean, palm or press: avoid',
    'PUB/Controller_UI_TUTO_Rotate': 'Turn the camera',
    'PUB/Controller_UI_TUTO_Jump': '[A] Jump',
    'PUB/Controller_UI_TUTO_Swing': '[Hold a trigger, pull that hand] Web-swing',
    'PUB/Controller_UI_TUTO_Jump_Swing': '[A] Jump\n [Hold a trigger, pull that hand] Web-swing',
    'PUB/Controller_UI_TUTO_Grapple': 'Thwip or press: grapple',
    'PUB/Controller_UI_Dodge': 'Dodge (or move your head)',
    'PUB/Controller_UI_Special_Action': 'Special Action (right stick click)',
    'PUB/Controller_UI_Special_Combo': 'Special Combo (hold left stick click)',
    'PUB/Controller_UI_Skill_Tree': 'Skill Tree (in the menu)',
    'PUB/Controller_UI_Tuto_Combo1': 'Continuously attacking an enemy can stun them; get close to a dizzy enemy, thwip and keep '
                                     'your arm out, or hold ',
    'PUB/Controller_Press_Fast': 'Punch or press repeatedly',
    'PUB/Controller_Connect': 'Quest controllers ready!',
    'PUB/Controller_Disconnect': 'The Quest controllers were disconnected!',
    'MAIN_QUEST/Main_Quest_Alexsei_waves_tutorial01': 'Thwip at Aleksei (or press B) to keep him in place with your web!',
}

def patch_lang(data):
    secs = lang.parse(data)
    done = set()
    for sec in secs:
        name, keys, vals = sec[0], sec[1], sec[2]
        for i, k in enumerate(keys):
            full = name + '/' + k.decode('latin-1')
            if full in TEXTS:
                vals[i] = TEXTS[full].encode('utf-8'); done.add(full)
    missing = sorted(set(TEXTS) - done)
    if missing: raise SystemExit('vr_data: text keys not found: %s' % missing)
    out = lang.build(secs)
    back = lang.parse(out)
    if len(back) != len(secs): raise SystemExit('vr_data: the rebuilt text does not read back')
    return out, len(done)

def patch_options(text):
    n = 0
    def fov(m):
        nonlocal n; n += 1
        return m.group(1) + 'false'
    text = re.sub(r'("EnableFovReduction"\s*:\s*)true', fov, text)
    json.loads(text)  # still JSON
    if n == 0: raise SystemExit('vr_data: no EnableFovReduction in GameOptions_Android.json')
    return text, n

def make(src, dst):
    blob = Path(src).read_bytes()
    entries, eocd, tail = obb.read_all(blob)
    by = {e['name']: e for e in entries}
    tp = by['text.pak']
    t_entries, t_eocd, t_tail = obb.read_all(obb.content(tp))
    en = [e for e in t_entries if e['name'] == 'text.EN.lang'][0]
    new_lang, nt = patch_lang(obb.content(en))
    obb.replace(en, new_lang)
    obb.replace(tp, obb.write_all(t_entries, t_eocd, t_tail))
    go = by['GameOptions_Android.json']
    opts, nf = patch_options(obb.content(go).decode('utf-8'))
    obb.replace(go, opts.encode('utf-8'))
    out = obb.write_all(entries, eocd, tail)
    # read back: every entry there, the changed ones as made, the rest as they were
    e2, _, _ = obb.read_all(out)
    if [e['name'] for e in e2] != [e['name'] for e in entries]: raise SystemExit('vr_data: entries differ')
    t2, _, _ = obb.read_all(obb.content([e for e in e2 if e['name'] == 'text.pak'][0]))
    if obb.content([e for e in t2 if e['name'] == 'text.EN.lang'][0]) != new_lang: raise SystemExit('vr_data: text')
    if len(out) == len(blob): raise SystemExit('vr_data: same size as the original (the setup would not copy it)')
    Path(dst).write_bytes(out)
    print('vr_data: %d texts, %d FOV settings; patch.obb %d -> %d bytes' % (nt, nf, len(blob), len(out)))

if __name__ == '__main__':
    make(sys.argv[1], sys.argv[2])
