// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import java.util.Arrays;
import java.util.List;

/**
 * The launcher's options. VR ones go to files/vr_settings.txt (src/native/vr/settings.cpp reads it as the game starts);
 * the game's own go to RedMemories' "revived" preferences, which their Settings.apply reads. Defaults are the best
 * for the Quest 3: what the game uses until something is changed.
 */
final class Options {
    enum Kind { CHOICE, NUMBER }

    enum Store { VR, REVIVED_BOOL, REVIVED_INT }

    static final String VIEW = "View", CONTROLS = "Controls", SWINGING = "Swinging", HANDS = "Hands and haptics", COMFORT = "Comfort",
        PERFORMANCE = "Performance", GAME = "Game", SUPPORT = "Support";
    static final String[] PAGES = {VIEW, CONTROLS, SWINGING, HANDS, COMFORT, PERFORMANCE, GAME, SUPPORT};

    static final class Option {
        final String page, key, label, help, fallback, unit;
        final Kind kind;
        final Store store;
        final String[] names, values;
        final float min, max, step;

        Option(String page, String key, String label, String help, Store store, String fallback, String[] names,
               String[] values) {
            this.page = page;
            this.key = key;
            this.label = label;
            this.help = help;
            this.store = store;
            this.fallback = fallback;
            this.names = names;
            this.values = values;
            this.kind = Kind.CHOICE;
            this.unit = "";
            this.min = this.max = this.step = 0;
        }

        Option(String page, String key, String label, String help, String fallback, float min, float max, float step,
               String unit) {
            this.page = page;
            this.key = key;
            this.label = label;
            this.help = help;
            this.store = Store.VR;
            this.fallback = fallback;
            this.names = new String[0];
            this.values = new String[0];
            this.kind = Kind.NUMBER;
            this.unit = unit;
            this.min = min;
            this.max = max;
            this.step = step;
        }
    }

    private static final String[] ON_OFF = {"On", "Off"};
    private static final String[] ONE_ZERO = {"1", "0"};

    // ---- View
    static final Option CAMERA = new Option(VIEW, "camera", "Camera",
        "First person: you are Spider-Man, seeing through his eyes, his body below you. Third person: the game's own "
            + "camera behind him, around your head. In the game, change it in the VR menu.",
        Store.VR, "1", new String[] {"First person", "Third person"}, new String[] {"1", "0"});
    static final Option VIEW_MODE = new Option(VIEW, "view", "Start in",
        "3D: the city around you. Big screen: the game on a cinema screen in front of you.",
        Store.VR, "0", new String[] {"3D", "Big screen"}, new String[] {"0", "1"});
    static final Option BODY_FADE = new Option(VIEW, "body_fade", "Body fade at the eyes",
        "First person: the parts of his body that come right up to your eyes (his own head and mask) fade out in a "
            + "fine dither instead of filling the view. His arms, body and legs stay, in every suit.",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option FP_BODY = new Option(VIEW, "fp_body", "First-person body",
        "Full body: Spider-Man's whole body follows yours, his arms your hands, the view in his head, locked to him in "
            + "swings and fights. Neck camera: the view sits on his neck and only turns with your head (moving your head "
            + "does not move it), his body as the game animates it: a calmer, seated-style view.",
        Store.VR, "1", new String[] {"Full body", "Neck camera"}, new String[] {"1", "0"});
    static final Option PHONE = new Option(VIEW, "phone_menus", "Phone behind your hip",
        "Reach behind your hip and hold the grip: Spider-Man's phone comes out in that hand. Tap it with your other hand's "
            + "finger; the holding hand's stick chooses, A opens, B goes back. Let go of the grip to put it away. Never in a "
            + "fight. Off: no phone; a tap of Menu still opens the game's menu.",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option PHONE_WIDTH = new Option(VIEW, "phone_width", "Phone size",
        "The phone's length, held sideways in your hand. A real phone is about 0.16; larger is easier to read.", "0.18",
        0.15f, 0.60f, 0.01f, "m");
    static final Option MUSIC_VOLUME = new Option(VIEW, "music_volume", "Phone music volume",
        "The phone's Music app plays your own songs over the game, with shuffle and repeat, and keeps playing with the "
            + "phone put away. Put them (MP3, M4A, OGG, FLAC, WAV) in Internal storage/Music/TASM2 Quest VR with the "
            + "headset's Files app or a PC over USB (the phone's Music app asks once for access), or in Android/data/"
            + "io.github.moistman42069.tasm2revr/files/Music (no question asked).", "60", 0, 100, 5, "%");
    static final Option WORLD_SCALE = new Option(VIEW, "world_scale", "World scale",
        "How many of the game's units are a metre of your room: how far your head moves the view.", "100", 20, 500, 10,
        "units/m");
    static final Option LEVEL = new Option(VIEW, "level_horizon", "Keep the horizon level",
        "Third person and cutscenes around you: the game camera's own tilt is taken out (in cutscenes its look up or "
            + "down too: you look yourself), so your head alone tilts the view.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option CUTSCENES = new Option(VIEW, "cutscenes", "Cutscenes",
        "Around you in 3D: the story's own cameras, in 3D all round you; look anywhere and lean in, and each camera cut "
            + "takes you with it. Spider-Man is seen as the game animates him. On a screen: the cutscene as the game "
            + "shows it, on a big screen fixed in the room. Either way, point at Skip and pull the trigger to skip.",
        Store.VR, "0", new String[] {"Around you in 3D", "On a screen"}, new String[] {"0", "1"});
    static final Option HUD_DISTANCE = new Option(VIEW, "hud_distance", "HUD distance",
        "The game's health, combo and prompts, on a pane that follows your gaze lazily.", "1.5", 0.6f, 4.0f, 0.1f, "m");
    static final Option HUD_WIDTH = new Option(VIEW, "hud_width", "HUD width", "", "1.25", 0.4f, 4.0f, 0.05f, "m");
    static final Option MINIMAP = new Option(VIEW, "minimap", "Minimap",
        "Near objectives: the map shows when you come close to an objective and hides while you swing far from one. "
            + "On your wrist: turn the underside of your wrist to you and look at it. Always: on the HUD all the time, "
            + "as the game has it.", Store.VR, "0", new String[] {"Near objectives", "On your wrist", "Always"},
        new String[] {"0", "1", "2"});
    static final Option SCREEN_DISTANCE = new Option(VIEW, "screen_distance", "Big screen distance", "", "2.4", 1.0f,
        6.0f, 0.1f, "m");
    static final Option SCREEN_WIDTH = new Option(VIEW, "screen_width", "Big screen width", "", "2.8", 1.0f, 8.0f, 0.1f,
        "m");

    // ---- Controls
    static final Option TURN = new Option(CONTROLS, "turn", "Turning",
        "The right stick. Smooth turns as long as you push it; snap turns a step at a time.", Store.VR, "0",
        new String[] {"Smooth", "Snap"}, new String[] {"0", "1"});
    static final Option TURN_SPEED = new Option(CONTROLS, "turn_speed", "Smooth turn speed", "", "1.0", 0.3f, 2.5f,
        0.1f, "x");
    static final Option SNAP = new Option(CONTROLS, "snap_degrees", "Snap turn angle", "", Store.VR, "45",
        new String[] {"30\u00b0", "45\u00b0", "60\u00b0", "90\u00b0"}, new String[] {"30", "45", "60", "90"});
    static final Option MOVE_BY_HEAD = new Option(CONTROLS, "move_by_head", "Move where you look",
        "First person: forward on the left stick is where your head faces.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option GESTURES = new Option(CONTROLS, "gestures", "Motion combat",
        "Grip is always a fist: throw it to attack. Jabs, hooks and uppercuts all count, each landing as your fist "
            + "stops on the one you throw it at; a hard one hits harder in your hand. In a fight, pull a trigger with "
            + "that hand open to web the one you point at. Nothing is thrown while you swing, fall or climb.",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option HEAD_DODGE = new Option(CONTROLS, "head_dodge", "Dodge with your head",
        "A quick lean or duck dodges, and counters when Spidey-sense flashes.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option PALM_COUNTER = new Option(CONTROLS, "palm_counter", "Counter with your palm",
        "In a fight, push an open hand out at them to counter (or dodge) when Spidey-sense flashes, as Y does.",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option PUNCH_SPEED = new Option(CONTROLS, "punch_speed", "Punch speed needed",
        "How fast a fist must be thrown to count (and it must travel 15 cm or more). Lower if punches are missed, "
            + "higher if they come by accident.", "2.0", 0.8f, 3.5f, 0.1f, "m/s");
    // 0.6.4 (the owner: "a spot to change to web attached webs, air attached webs, or physics/swinging options that match
    // the og game"): how a web swing starts, and where a web holds. Both on the Controls page, first of its swing rows.
    static final Option SWING_STYLE = new Option(SWINGING, "swing_style", "Swing style",
        "Physics: pull a trigger with that hand open to shoot a web where it points; it flies and sticks, your hand "
            + "closes on it; then pull that hand toward you to swing on it. Hold the trigger to swing, let go to fly "
            + "off. A jumps. The game's own: the trigger jumps and swings at once, as the game does. (Third person "
            + "always swings the game's own way.)",
        Store.VR, "0", new String[] {"Physics", "The game's own"}, new String[] {"0", "1"});
    static final Option WEB_ATTACH = new Option(SWINGING, "web_attach", "Webs attach",
        "Physics swinging. Anywhere: as the game, a web holds in the air too, the sky included (it sticks to a building it meets on the "
            + "way). Buildings only: a web must hit something within 40 m (a building, a wall, the street), or it "
            + "falls away and nothing swings.",
        Store.VR, "0", new String[] {"Anywhere", "Buildings only"}, new String[] {"0", "1"});
    static final Option SWING_ZIP = new Option(SWINGING, "swing_zip", "Yank to web zip",
        "Physics swinging: pull hard on a web that holds and it throws you to where it sticks. The stronger the yank, the "
            + "faster you fly.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option SWING_BOOST = new Option(SWINGING, "swing_boost", "Swing momentum",
        "Physics swinging. Boosted: each swing carries you a little higher than you came from, so you gain speed. Real: as high "
            + "as you came from, no higher, and slower.", Store.VR, "1", new String[] {"Boosted", "Real"}, ONE_ZERO);
    static final Option SWING_STEER = new Option(SWINGING, "swing_steer", "Steer swings with your web hand",
        "While a trigger holds a swing and the stick is left alone, point that hand the way to go.", Store.VR, "1",
        ON_OFF, ONE_ZERO);
    static final Option AIR_FLIP = new Option(SWINGING, "air_flip", "Hold A to flip in the air",
        "In the air (jumping, falling, letting go of a web), hold A to flip. On the ground A only jumps.", Store.VR, "1",
        ON_OFF, ONE_ZERO);
    static final Option SPIDEY_SENSE = new Option(CONTROLS, "spidey_sense", "Spider-Sense (slow motion)",
        "Hold an open hand still at your temple for a moment: you hear and feel the Spider-Sense, and everything slows "
            + "down for 3 seconds. It uses no button, so nothing else changes.", Store.VR, "0",
        new String[] {"Off", "On"}, new String[] {"0", "1"});
    static final Option SPIDEY_COOLDOWN = new Option(CONTROLS, "spidey_sense_cooldown", "Spider-Sense rest",
        "How long until you can use it again. Both hands tick faintly when it is ready.", "20", 5f, 120f, 5f, "s");
    static final Option LEFT_HANDED = new Option(CONTROLS, "left_handed", "Left-handed",
        "Swaps the sticks and face buttons. The phone comes out in whichever hand takes it.", Store.VR, "0",
        new String[] {"Off", "On"}, new String[] {"0", "1"});
    static final Option DEADZONE = new Option(CONTROLS, "deadzone", "Stick deadzone", "", "0.15", 0.0f, 0.6f, 0.01f, "");

    // ---- Hands and haptics
    static final Option HAND_TOUCH = new Option(HANDS, "hand_touch", "Hands touch the world",
        "Your hands stop at walls and the fingers curl over what they press against, as in Half-Life: Alyx. Costs a "
            + "small copy of the scene's depth each frame (about a quarter of a millisecond of the graphics chip).",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option HAPTICS = new Option(HANDS, "haptics", "Vibration", "All of the controllers' vibration.",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option HAPTIC_STRENGTH = new Option(HANDS, "haptic_strength", "Vibration strength", "", "1.0", 0.0f,
        1.5f, 0.05f, "x");
    static final Option HAPTIC_COMBAT = new Option(HANDS, "haptic_combat", "Combat",
        "Punches and the moment they land, web shots, dodges, counters, finishers, and the blows you take.", Store.VR, "1", ON_OFF,
        ONE_ZERO);
    static final Option HAPTIC_SWING = new Option(HANDS, "haptic_swing", "Web swinging",
        "The web leaving your wrist, catching and going taut, its pull while you swing (most at the bottom of the arc), the "
            + "snap of letting go, web pulls, jumps, walls, flips and the wind of a dive.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option HAPTIC_TOUCH = new Option(HANDS, "haptic_touch", "Touch", "Your hands meeting a surface.",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option HAPTIC_MENU = new Option(HANDS, "haptic_menu", "Menus and phone",
        "The pointer finding a screen and taps.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option HAPTIC_SOUND = new Option(HANDS, "haptic_sound", "Explosions and crashes",
        "The game's big sounds shake your hands, in play and in cutscenes.", Store.VR, "1", ON_OFF, ONE_ZERO);

    // ---- Comfort
    static final Option VIGNETTE = new Option(COMFORT, "vignette", "Comfort vignette",
        "The edges of the view darken while you turn or move fast.", Store.VR, "0", new String[] {"Off", "On"},
        new String[] {"0", "1"});
    static final Option VIGNETTE_STRENGTH = new Option(COMFORT, "vignette_strength", "Vignette strength", "", "0.5",
        0.1f, 1.0f, 0.05f, "");
    static final Option SNAP_BLINK = new Option(COMFORT, "snap_blink", "Blink on snap turns",
        "With snap turning: a quick blink hides the turn.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option HINTS = new Option(COMFORT, "hints", "Hints",
        "A short note the first time something new comes up: swinging, fighting, the phone, the views. The game's own "
            + "tutorials are told the VR way too.", Store.VR, "1", ON_OFF, ONE_ZERO);

    // ---- Performance
    static final Option RENDER_HEIGHT = new Option(PERFORMANCE, "render_height", "Game resolution",
        "How many dots each eye's picture has, in the headset's own shape. Each eye shows the game's whole wide "
            + "picture, so 1440p keeps the middle sharp. Higher is sharper and costs more.", Store.VR, "1440",
        new String[] {"720p", "900p", "1080p", "1260p", "1440p"}, new String[] {"720", "900", "1080", "1260", "1440"});
    static final Option REFRESH = new Option(PERFORMANCE, "refresh", "Refresh rate",
        "72 Hz is the closest to the 60 frames a second the game was made and tested for, with the most headroom. "
            + "80, 90 and 120 Hz are smoother when the headset keeps up.", Store.VR, "72",
        new String[] {"72 Hz", "80 Hz", "90 Hz", "120 Hz"}, new String[] {"72", "80", "90", "120"});
    static final Option FOVEATION = new Option(PERFORMANCE, "foveation", "Fixed foveated rendering",
        "The game's scene drawn with fewer pixels towards the edges of the lenses, where they blur it anyway. Saves "
            + "the graphics chip up to a third of its work at High; Highest can show at the far edges.", Store.VR, "3",
        new String[] {"Off", "Low", "Medium", "High", "Highest"}, new String[] {"0", "1", "2", "3", "4"});
    static final Option FOVEATION_DYNAMIC = new Option(PERFORMANCE, "foveation_dynamic", "Dynamic foveation",
        "Foveation eases off (never under Low) while frames are on time and comes back up to the level above when "
            + "the graphics chip falls behind: the sharpest picture the frame rate allows.", Store.VR, "1", ON_OFF,
        ONE_ZERO);
    static final Option CPU_LEVEL = new Option(PERFORMANCE, "cpu_level", "Processor speed",
        "The headset's processor clock while the game runs. Boost keeps the city and its people on time; the lower "
            + "levels save battery and heat and may miss frames.", Store.VR, "3",
        new String[] {"Power saving", "Sustained low", "Sustained high", "Boost"}, new String[] {"0", "1", "2", "3"});
    static final Option GPU_LEVEL = new Option(PERFORMANCE, "gpu_level", "Graphics speed",
        "The headset's graphics clock while the game runs. Boost draws each eye on time at higher resolutions; the "
            + "lower levels save battery and heat and may miss frames.", Store.VR, "3",
        new String[] {"Power saving", "Sustained low", "Sustained high", "Boost"}, new String[] {"0", "1", "2", "3"});
    static final Option SHARED_SHADOWS = new Option(PERFORMANCE, "shared_shadows", "Draw shadows once for both eyes",
        "The sun's shadow map is the same for both eyes: the right eye uses the left's instead of drawing it again. "
            + "Saves a third or more of the right eye's draws in the city, with no difference to the picture.",
        Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option SPACE_WARP = new Option(PERFORMANCE, "space_warp", "Smoother motion (SpaceWarp)",
        "The game's city takes longer to run than a 72 Hz display allows. With this the game makes every other picture "
            + "and the headset makes the ones between from how each pixel moved (Application SpaceWarp): 72 smooth "
            + "pictures a second, your head always at the full rate. Auto turns it on only while the game's frames are "
            + "late. Fast moving things can show a slight wobble at their edges; turn it off if that bothers you.",
        Store.VR, "2", new String[] {"Off", "On", "Auto"}, new String[] {"0", "1", "2"});
    static final Option PROFILE = new Option(PERFORMANCE, "profile", "Frame time in the log",
        "For the first few minutes of play the log says where the game's time goes each frame (sampled, almost no "
            + "cost). Helps us make the game faster; nothing is shown in the headset.", Store.VR, "1", ON_OFF, ONE_ZERO);
    static final Option SHARPEN = new Option(PERFORMANCE, "sharpen", "Sharpening",
        "The headset sharpens the picture as it shows it: crisper text and edges at almost no cost.", Store.VR, "1",
        new String[] {"Off", "Normal", "Quality"}, new String[] {"0", "1", "2"});

    static final Option SHOW_PERF = new Option(PERFORMANCE, "show_perf", "Show performance",
        "A small line low in the view: frames a second, the refresh rate, the time the last frame took, frames the "
            + "headset had to show again (MISS) and the foveation level in use (FOV). For judging the settings on this "
            + "page and the Game page; off for play.", Store.VR, "0",
        new String[] {"Off", "On"}, new String[] {"0", "1"});

    // ---- Game (RedMemories' own settings)
    static final Option ANTI_ALIASING = new Option(GAME, "aa", "Anti-aliasing (4x MSAA)",
        "Smooth edges on the city and characters. Recommended: jagged edges shimmer in a headset.",
        Store.REVIVED_BOOL, "1", ON_OFF, ONE_ZERO);
    static final Option MOTION_BLUR = new Option(GAME, "blur", "Motion blur",
        "Off is recommended in VR: blur that does not follow your head is uncomfortable, and off is faster.",
        Store.REVIVED_INT, "0", new String[] {"Off", "Half", "Full"}, new String[] {"0", "50", "100"});
    static final Option HD_TEXTURES = new Option(GAME, "hd", "HD textures", "RedMemories' high-resolution textures.",
        Store.REVIVED_BOOL, "1", ON_OFF, ONE_ZERO);
    static final Option SUIT_WEBS = new Option(GAME, "webs", "Suit web pattern",
        "The raised web lines on every suit.", Store.REVIVED_BOOL, "1", ON_OFF, ONE_ZERO);
    // the game's own profile (GameOptions_Android.json), set by the port's hook on its option lookups (0.4.0)
    static final Option SHADOWS = new Option(GAME, "shadows", "Shadows",
        "The sun's shadows on the city and Spider-Man. Off while swinging drops them only while you swing, when the "
            + "city goes by fastest (the game's choice for its best phones): it saves the most when it is needed.",
        Store.VR, "2", new String[] {"Off", "Off while swinging", "On"}, new String[] {"0", "2", "1"});
    static final Option PEOPLE_SHADOWS = new Option(GAME, "people_shadows", "Shadows of people",
        "Pedestrians', enemies' and quest characters' shadows. Off saves a little on busy streets.", Store.VR, "1",
        ON_OFF, ONE_ZERO);
    static final Option DETAIL_DISTANCE = new Option(GAME, "detail_distance", "Detail distance",
        "How far buildings keep their full detail before simpler models take over. Far looks best from the rooftops "
            + "and costs the graphics chip and memory the most; Near saves the most.", Store.VR, "2",
        new String[] {"Near", "Game's own", "Far"}, new String[] {"0", "1", "2"});
    static final Option GAME_FOV = new Option(GAME, "game_fov", "Drawn around you",
        "Third person: how wide the game draws the city round its camera. In the headset you look further round than "
            + "its camera sees, and it leaves out what its camera does not see: wider keeps buildings and sky from going "
            + "missing at the edges of your view, at some cost to the graphics chip. First person always draws just "
            + "what your eyes see, so this does not change it.",
        Store.VR, "1.5", new String[] {"Game's own", "Wide", "Wider", "Widest"},
        new String[] {"1.0", "1.3", "1.5", "1.7"});
    static final Option VIEW_DISTANCE = new Option(GAME, "view_distance", "View distance",
        "How far the city is drawn. Far (the game's best-phone value) shows the skyline a quarter further for little "
            + "cost, since the far city is its simplest models.", Store.VR, "1",
        new String[] {"Game's own", "Far"}, new String[] {"0", "1"});
    static final Option CROWDS = new Option(GAME, "crowds", "Crowds and traffic",
        "How many people and cars fill the streets, and how much of the traffic thinks for itself. The processor is what "
            + "holds the frame rate back in VR, and the streets are its biggest cost: Light (the game's own values for "
            + "lower-end phones) is the default for the smoothest play; Normal and Busy fill the city more.", Store.VR, "0",
        new String[] {"Light", "Normal", "Busy"}, new String[] {"0", "1", "2"});
    static final Option EFFECTS = new Option(GAME, "effects", "Particle effects",
        "Sparks, smoke, dust and debris. Reduced draws half as many particles and drops the smallest: it saves the "
            + "graphics chip in big fights and explosions.", Store.VR, "1",
        new String[] {"Reduced", "Full"}, new String[] {"0", "1"});

    // ---- Support
    // The owner (0.6.3): the eye test STAYS in the launcher in public releases too (testing). Never hide or remove it.
    static final Option EYE_TEST = new Option(SUPPORT, "eye_test", "Eye test (for finding 3D faults)",
        "Leave it Off to play. Left eye in both: the picture drawn first, shown to both eyes. Left view drawn twice: both "
            + "eyes should match exactly; whatever differs is a fault of the second drawing. Right eye in both: the second "
            + "drawing alone. The game's own: its picture before the port changes it, one picture for both eyes. Each "
            + "eye's own frustum: 0.6.3's 3D, each eye's picture turned and narrowed to that eye (Off now draws the game's "
            + "own picture from each eye's place, in 3D).", Store.VR, "0",
        new String[] {"Off", "Left eye in both", "Left view drawn twice", "Right eye in both", "The game's own",
            "Each eye's own frustum"},
        new String[] {"0", "1", "2", "3", "4", "5"});
    static final Option LOGS_TO_DOWNLOADS = new Option(SUPPORT, "logs_to_downloads", "Logs in your Downloads",
        "The launcher copies the logs and every crash report to Download/TASM2 Quest VR, where the Files app (and a PC "
            + "over USB) finds them: \"TASM2 Quest VR - logs.txt\" has everything to send when something goes wrong.",
        Store.VR, "1", ON_OFF, ONE_ZERO);

    /**
     * Options the game sets up as it starts (its screen, the headset's rate and foveation, RedMemories' own): changed
     * in the headset's VR options, they take effect the next time the game starts. The others take effect at once.
     */
    static boolean nextStart(Option o) {
        return (o.page.equals(PERFORMANCE) && o != SHOW_PERF && o != FOVEATION && o != FOVEATION_DYNAMIC
                   && o != SHARED_SHADOWS && o != PROFILE)
            || o.page.equals(GAME);  // 0.6.2: the view (3D or the big screen) applies at once too
    }

    /**
     * Defaults changed since an earlier version: a value still at the old default moves to the new one as the game
     * starts (a choice the player made stays). DEFAULTS_VERSION counts the changes; the file keeps the one applied.
     */
    static final int DEFAULTS_VERSION = 9;
    static final String[][] DEFAULT_CHANGES = {
        // {key, old default, new default, first version with the new one}
        {"foveation", "2", "3", "4"},
        {"punch_speed", "1.7", "2.0", "4"},
        {"crowds", "1", "0", "5"},
        {"render_height", "1080", "1260", "6"},
        {"detail_distance", "1", "2", "7"},
        {"render_height", "1260", "1440", "8"},
        {"phone_width", "0.30", "0.18", "9"},  // 0.6.4: a real phone's length (0.6.3: the flat menu's width)
    };

    static final List<Option> ALL = Arrays.asList(CAMERA, VIEW_MODE, BODY_FADE, FP_BODY, PHONE, PHONE_WIDTH, MUSIC_VOLUME,
        WORLD_SCALE, LEVEL,
        CUTSCENES, HUD_DISTANCE, HUD_WIDTH, MINIMAP, SCREEN_DISTANCE, SCREEN_WIDTH, TURN, TURN_SPEED, SNAP, MOVE_BY_HEAD, GESTURES,
        HEAD_DODGE, PALM_COUNTER, PUNCH_SPEED, SPIDEY_SENSE, SPIDEY_COOLDOWN, LEFT_HANDED, DEADZONE,
        SWING_STYLE, WEB_ATTACH, SWING_ZIP, SWING_BOOST, SWING_STEER, AIR_FLIP, HAND_TOUCH, HAPTICS, HAPTIC_STRENGTH,
        HAPTIC_COMBAT, HAPTIC_SWING, HAPTIC_TOUCH, HAPTIC_MENU, HAPTIC_SOUND, VIGNETTE, VIGNETTE_STRENGTH, SNAP_BLINK, HINTS,
        RENDER_HEIGHT, REFRESH, FOVEATION, FOVEATION_DYNAMIC, CPU_LEVEL, GPU_LEVEL, SHARED_SHADOWS, SPACE_WARP, SHARPEN, SHOW_PERF, PROFILE,
        ANTI_ALIASING, MOTION_BLUR, HD_TEXTURES, SUIT_WEBS, SHADOWS, PEOPLE_SHADOWS, DETAIL_DISTANCE, GAME_FOV, VIEW_DISTANCE,
        CROWDS, EFFECTS, EYE_TEST, LOGS_TO_DOWNLOADS);

    private Options() {}
}
