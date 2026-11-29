// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
import Foundation
import Observation

/// One of the runtime's settings the launcher shows (src/nx/runtime/settings.txt holds them all: the key, its section
/// in the .ini, its values and whether it applies only when the game next starts).
struct SettingDef: Identifiable {
    enum Kind {
        case controllerMap
        case text
        case toggle
        case choice([(value: String, label: String)])
        case networkAdapter // a choice of the Mac's adapters, listed when the settings show
        case key(String)    // a control's keys (key_<id>, kbm.c): "" for the game's default, these keys
    }
    let key: String
    let section: String
    let title: String
    let detail: String
    let kind: Kind
    let defaultValue: String
    var nextLaunch = false
    var id: String { key }
}

struct SettingGroup: Identifiable {
    let title: String
    let symbol: String
    let settings: [SettingDef]
    var id: String { title }
}

enum SettingsCatalog {
    static let controllerControls: [(key: String, title: String, fallback: String)] = [
        ("south", "Bottom (A / Cross)", "B"),
        ("east", "Right (B / Circle)", "A"),
        ("west", "Left (X / Square)", "Y"),
        ("north", "Top (Y / Triangle)", "X"),
        ("lb", "Left bumper", "L"),
        ("rb", "Right bumper", "R"),
        ("lt", "Left trigger", "ZL"),
        ("rt", "Right trigger", "ZR"),
        ("ls", "Left stick click", "L3"),
        ("rs", "Right stick click", "R3"),
        ("back", "Back / Share", "Minus"),
        ("start", "Start / Options", "Plus"),
        ("up", "D-pad up", "Up"),
        ("down", "D-pad down", "Down"),
        ("left", "D-pad left", "Left"),
        ("right", "D-pad right", "Right")
    ]
    static let controllerButtons = "A B X Y L R ZL ZR Plus Minus L3 R3 Up Down Left Right None".components(separatedBy: " ")

    static let languages = [
        "Japanese", "English (US)", "French", "German", "Italian", "Spanish", "Chinese", "Korean", "Dutch",
        "Portuguese", "Russian", "Taiwanese", "English (UK)", "French (Canada)", "Spanish (Latin America)",
        "Chinese (simplified)", "Chinese (traditional)", "Portuguese (Brazil)",
    ]

    static let groups: [SettingGroup] = [
        SettingGroup(title: "Profile", symbol: "person.crop.circle", settings: [
            SettingDef(key: "offline_player_name", section: "User", title: "Offline player name",
                       detail: "Up to 32 UTF-8 bytes. Leave blank to use the profile name.",
                       kind: .text, defaultValue: "", nextLaunch: true),
        ]),
        SettingGroup(title: "Display", symbol: "display", settings: [
            SettingDef(key: "fullscreen", section: "Display", title: "Start in full screen",
                       detail: "F11 or Option-Return switches while you play.", kind: .toggle, defaultValue: "0",
                       nextLaunch: true),
            SettingDef(key: "docked", section: "Display", title: "TV mode",
                       detail: "The console in its dock. Off plays as handheld, at 1280×720.", kind: .toggle,
                       defaultValue: "1", nextLaunch: true),
            SettingDef(key: "adapt_aspect", section: "Graphics", title: "Fill wide windows",
                       detail: "Widens the world to the window, the interface stays 16:9.", kind: .toggle,
                       defaultValue: "1", nextLaunch: true),
            SettingDef(key: "language", section: "Display", title: "Game language", detail: "",
                       kind: .choice(languages.enumerated().map { (String($0.offset), $0.element) }),
                       defaultValue: "1", nextLaunch: true),
            SettingDef(key: "stats", section: "Display", title: "Show stats",
                       detail: "Frames a second, frame times, and the processor, memory and GPU load, in a corner of "
                           + "the game. F12 switches it while you play.", kind: .toggle, defaultValue: "0"),
            SettingDef(key: "stats_corner", section: "Display", title: "Stats corner", detail: "",
                       kind: .choice([("tl", "Top left"), ("tr", "Top right"), ("bl", "Bottom left"),
                                      ("br", "Bottom right")]), defaultValue: "tl"),
            SettingDef(key: "tv_resolution", section: "Display", title: "TV mode picture",
                       detail: "The picture the game is told the TV shows in TV mode. A Switch game is told 1920×1080.",
                       kind: .choice([("0", "1920×1080"), ("1", "Follow the display"), ("2", "3840×2160")]),
                       defaultValue: "1", nextLaunch: true),
        ]),
        SettingGroup(title: "Graphics", symbol: "paintbrush.pointed", settings: [
            // renderer and vulkan_driver in one picker (GameSettings.rendererChoice): Vulkan through a driver, or Metal
            SettingDef(key: "renderer", section: "Graphics", title: "Renderer",
                       detail: "Automatic runs Vulkan on KosmicKrisp where it is installed and the Mac runs it (macOS 26 or later), else on the bundled MoltenVK. KosmicKrisp is Mesa's Vulkan driver for Apple silicon: the app carries it when it was built with a LunarG Vulkan SDK installed, else it is taken from the SDK or Homebrew's mesa. The game's log says which driver ran and why. Native Metal is in development: it bypasses Vulkan, but game compatibility is incomplete and unsupported GPU operations stop the run.",
                       kind: .choice([(GameSettings.vulkanAuto, "Vulkan (automatic)"),
                                      (GameSettings.vulkanMoltenVK, "Vulkan (MoltenVK)"),
                                      (GameSettings.vulkanKosmicKrisp, "Vulkan (KosmicKrisp, experimental)"),
                                      (GameSettings.metal, "Metal (experimental)")]),
                       defaultValue: GameSettings.vulkanAuto, nextLaunch: true),
            SettingDef(key: "metal_cache_mb", section: "Graphics", title: "Metal surface cache",
                       detail: "512 MiB keeps the opening landscape's working textures in memory. Smaller caches save memory but can repeatedly reload them. Metal only; other renderer allocations are separate.",
                       kind: .choice([("128", "128 MiB"), ("256", "256 MiB"), ("512", "512 MiB (recommended)"), ("768", "768 MiB"), ("1024", "1024 MiB")]),
                       defaultValue: "512", nextLaunch: true),
            SettingDef(key: "resolution", section: "Graphics", title: "Resolution",
                       detail: "Scale the 3D scene, keeping the interface at its normal resolution. 1× follows the game. Above 1× the game gets more graphics memory and uses at least 6 GB of memory.",
                       kind: .choice([("0.25", "0.25×"), ("0.5", "0.5×"), ("0.75", "0.75×"), ("1", "1× (console)"),
                                      ("1.5", "1.5×"), ("2", "2×"), ("3", "3×"), ("4", "4×")]),
                       defaultValue: "1", nextLaunch: true),
            SettingDef(key: "fps_limit", section: "Performance", title: "Frame rate",
                       detail: "F4 turns the limit off and on while you play.",
                       kind: .choice([("game", "As the game asks (60)"), ("30", "30 FPS"), ("100", "100 FPS"), ("120", "120 FPS"),
                                      ("0", "Unlimited")]),
                       defaultValue: "game"),
            SettingDef(key: "smooth_motion", section: "Performance", title: "Smooth motion (experimental)",
                       detail: "Experimental interpolation with 60 Hz game logic. Uses the frame rate chosen above when it exceeds "
                           + "60 FPS; otherwise targets 120. Requires GPU headroom.",
                       kind: .toggle, defaultValue: "0", nextLaunch: true),
            SettingDef(key: "vsync", section: "Graphics", title: "VSync", detail: "Waits for the display: no tearing.",
                       kind: .toggle, defaultValue: "1"),
            SettingDef(key: "frame_pacing", section: "Performance", title: "Frame pacing",
                       detail: "With VSync on: the game's next frame can also wait until the frame before is on the "
                           + "display, so frames don't queue for it. A display whose refresh is no whole fraction of "
                           + "the game's frame is never waited for.",
                       kind: .choice([("0", "Timer"), ("1", "Display (recommended)"), ("2", "Display and hold")]),
                       defaultValue: "1"),
            SettingDef(key: "anisotropy", section: "Graphics", title: "Texture filtering",
                       detail: "Sharper textures at a glancing angle.",
                       kind: .choice([("0", "As the game asks"), ("1", "Off"), ("2", "2×"), ("4", "4×"), ("8", "8×"), ("16", "16×")]),
                       defaultValue: "0", nextLaunch: true),
            SettingDef(key: "shadows", section: "Graphics", title: "Shadows",
                       detail: "Toggle shadow maps and shadow post-processing in the engine.", kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "bloom", section: "Graphics", title: "Bloom", detail: "Bright lights glow.", kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "depth_of_field", section: "Graphics", title: "Depth of field", detail: "The game's focus blur.", kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "vignette", section: "Graphics", title: "Vignette", detail: "The game's vignette pass.", kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "fog", section: "Graphics", title: "Fog", detail: "Depth and height fog.", kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "lod_scale", section: "Graphics", title: "Model detail",
                       detail: "Lower values make the game switch models to their simpler detail earlier, which lowers "
                           + "the vertex cost of a frame.",
                       kind: .choice([("1", "Game"), ("0.6", "Reduced"), ("0.35", "Low"), ("0.2", "Lowest")]),
                       defaultValue: "1", nextLaunch: true),
            SettingDef(key: "anti_aliasing", section: "Graphics", title: "Anti-aliasing",
                       detail: "The game's own shader anti-aliasing pass. Off takes the plain variant.",
                       kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "lens_flares", section: "Graphics", title: "Lens flares",
                       detail: "The game's lens flare passes. Off turns both off in the engine.",
                       kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "shadow_map_scale", section: "Graphics", title: "Shadow map scale",
                       detail: "The engine's shadow map size. Lower values scale it down, which lowers the cost of "
                           + "the shadow passes.",
                       kind: .choice([("1", "Game"), ("0.5", "Half"), ("0.25", "Quarter")]),
                       defaultValue: "1", nextLaunch: true),
            SettingDef(key: "shadow_cascades", section: "Graphics", title: "Shadow cascades",
                       detail: "The most shadow cascades the engine draws. Fewer lower the cost of shadows.",
                       kind: .choice([("0", "Game"), ("1", "1"), ("2", "2"), ("3", "3"), ("4", "4")]),
                       defaultValue: "0", nextLaunch: true),
            SettingDef(key: "field_env_effects", section: "Graphics", title: "Environment effects",
                       detail: "The field's environment effects. Off turns their passes off in the engine.",
                       kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "dynamic_resolution", section: "Graphics", title: "Dynamic resolution",
                       detail: "Adjust scene quality to completed GPU work. Resolution is the maximum scale.", kind: .toggle, defaultValue: "0", nextLaunch: true),
            SettingDef(key: "dynamic_resolution_min", section: "Graphics", title: "Minimum render scale",
                       detail: "The lower limit for dynamic resolution.",
                       kind: .choice([("0.25", "0.25×"), ("0.5", "0.5×"), ("0.625", "0.625×"), ("0.75", "0.75×"), ("1", "1×")]), defaultValue: "0.5", nextLaunch: true),
            SettingDef(key: "dynamic_resolution_fps", section: "Graphics", title: "Dynamic resolution target",
                       detail: "GPU frame budget. Does not change the game's speed or frame-rate limit.",
                       kind: .choice([("30", "30 FPS"), ("60", "60 FPS"), ("90", "90 FPS"), ("120", "120 FPS")]), defaultValue: "60", nextLaunch: true),
            SettingDef(key: "texture_lod_bias", section: "Graphics", title: "Texture detail",
                       detail: "Coarser mipmaps reduce sampling detail. Texture allocations stay the same.",
                       kind: .choice([("0", "Game"), ("1", "Reduced"), ("2", "Low"), ("3", "Lowest")]), defaultValue: "0", nextLaunch: true),
            SettingDef(key: "presentation_filter", section: "Graphics", title: "Window scaling filter",
                       detail: "Resizing the final image. The game upscales the scene separately.",
                       kind: .choice([("1", "Linear"), ("0", "Nearest")]), defaultValue: "1"),
            SettingDef(key: "vulkan_video", section: "Graphics", title: "Vulkan Video decode",
                       detail: "H.264 movies decode on the GPU where the driver has Vulkan Video. Experimental.",
                       kind: .toggle, defaultValue: "0", nextLaunch: true),
        ]),
        SettingGroup(title: "Controls", symbol: "gamecontroller", settings: [
            SettingDef(key: "keyboard_mouse_enabled", section: "Keyboard and mouse", title: "Keyboard and mouse input",
                       detail: "Controller activity takes priority. Keyboard and mouse resume after the controller is idle.", kind: .toggle, defaultValue: "1"),
            SettingDef(key: "native_mouse_camera", section: "Keyboard and mouse", title: "Experimental mouse camera",
                       detail: "The mouse turns the camera directly, like a PC game, and the game's motion controls are not "
                           + "needed. Turn it off to use the regular mouse aim below, which works like motion controls.",
                       kind: .toggle, defaultValue: "0"),
            SettingDef(key: "mouselook_sensitivity", section: "Keyboard and mouse", title: "Camera sensitivity",
                       detail: "How far the experimental mouse camera turns horizontally.",
                       kind: .choice([("25", "25%"), ("50", "50%"), ("75", "75%"), ("100", "100%"),
                                      ("125", "125%"), ("150", "150%"), ("200", "200%"), ("300", "300%"),
                                      ("400", "400%"), ("600", "600%"), ("800", "800%"), ("1000", "1000%")]),
                       defaultValue: "100"),
            SettingDef(key: "mouselook_vertical_sensitivity", section: "Keyboard and mouse",
                       title: "Camera vertical sensitivity",
                       detail: "The up and down turn of the experimental mouse camera, compared to the horizontal one.",
                       kind: .choice([("50", "50%"), ("75", "75%"), ("100", "Same"), ("125", "125%"),
                                      ("150", "150%"), ("200", "200%")]),
                       defaultValue: "100"),
            SettingDef(key: "mouselook_screen_space", section: "Keyboard and mouse",
                       title: "Screen-space camera turn",
                       detail: "The experimental mouse camera moves the same distance on screen on both axes. The "
                           + "horizontal turn is divided by the cosine of the vertical angle, up to three times at "
                           + "the steep ends.",
                       kind: .toggle, defaultValue: "0"),
            SettingDef(key: "input_rate", section: "Keyboard and mouse", title: "Input rate",
                       detail: "How often the mouse and keyboard are collected between the display's passes. A higher "
                           + "rate lowers the mouse's latency, at a small CPU cost.",
                       kind: .choice([("60", "60 Hz"), ("100", "100 Hz"), ("125", "125 Hz"),
                                      ("144", "144 Hz"), ("240", "240 Hz")]), defaultValue: "100"),
            SettingDef(key: "gamepad_menu_layout", section: "Controllers", title: "Xbox/PlayStation layout in menus",
                       detail: "Bottom button confirms in menus and activates visible A-button interaction prompts. Gameplay restores its own layout when the prompt disappears. Prompts keep Nintendo labels.", kind: .toggle, defaultValue: "0"),
        ]),
        SettingGroup(title: "Controller input", symbol: "gamecontroller", settings: [
            SettingDef(key: "gamepad_deadzone", section: "Controllers", title: "Stick dead zone", detail: "Ignore small stick movements around the center.",
                       kind: .choice([("0", "0%"), ("5", "5%"), ("10", "10%"), ("15", "15%"), ("20", "20%"), ("25", "25%"), ("30", "30%"), ("40", "40%")]), defaultValue: "20"),
            SettingDef(key: "gamepad_rumble", section: "Controllers", title: "Rumble",
                       detail: "How strongly your controller vibrates when the game asks. Off turns it off.",
                       kind: .choice([("0", "Off"), ("40", "Light"), ("70", "Medium"), ("100", "Full")]),
                       defaultValue: "100"),
            SettingDef(key: "gamepad_swap_ab", section: "Controllers", title: "Swap A and B",
                       detail: "A and B trade places in play, for Xbox and PlayStation layouts.",
                       kind: .toggle, defaultValue: "0"),
            SettingDef(key: "gamepad_background", section: "Controllers", title: "Background input",
                       detail: "The controllers still play the game while its window is not focused.",
                       kind: .toggle, defaultValue: "0"),
            SettingDef(key: "gamepad_joycon_pair", section: "Controllers", title: "Pair Joy-Cons",
                       detail: "A left and right Joy-Con play together. Restart the game after changing this.",
                       kind: .choice([("0", "Separate"), ("1", "Together")]), defaultValue: "1"),
            SettingDef(key: "gamepad_map", section: "Controllers", title: "Controller buttons",
                       detail: "Gameplay mappings. The optional menu layout swaps A/B and X/Y in menus.", kind: .controllerMap, defaultValue: ""),
        ]),
        SettingGroup(title: "Keyboard and mouse", symbol: "keyboard", settings: [
            SettingDef(key: "mouse_aim", section: "Keyboard and mouse", title: "Mouse aim",
                       detail: "The regular way to aim with the mouse: click in the game's window and it aims the way "
                           + "motion controls do (turn the game's motion controls on). Left Option lets the mouse go, "
                           + "and the game's menu does too. The experimental mouse camera replaces this while it is on.",
                       kind: .toggle, defaultValue: "1"),
            SettingDef(key: "mouse_sensitivity", section: "Keyboard and mouse", title: "Mouse sensitivity",
                       detail: "How far the mouse turns the aim. The game's own motion sensitivity applies on top.",
                       kind: .choice([("25", "25%"), ("50", "50%"), ("75", "75%"), ("100", "100%"), ("125", "125%"),
                                      ("150", "150%"), ("200", "200%"), ("300", "300%"), ("400", "400%"),
                                      ("600", "600%"), ("800", "800%"), ("1000", "1000%")]),
                       defaultValue: "100"),
            SettingDef(key: "mouse_sensitivity_y", section: "Keyboard and mouse", title: "Vertical sensitivity",
                       detail: "The up and down aim, compared to left and right.",
                       kind: .choice([("50", "50%"), ("75", "75%"), ("100", "Same"), ("125", "125%"), ("150", "150%")]),
                       defaultValue: "100"),
            SettingDef(key: "mouse_invert_y", section: "Keyboard and mouse", title: "Invert vertical aim", detail: "",
                       kind: .toggle, defaultValue: "0"),
        ] + SettingsCatalog.keys.map { id, title, fallback in
            SettingDef(key: "key_\(id)", section: "Keyboard and mouse", title: title, detail: "", kind: .key(fallback),
                       defaultValue: "")
        }),
        SettingGroup(title: "Keys in menus", symbol: "keyboard", settings: [
            SettingDef(key: "mouse_in_menus", section: "Keyboard and mouse", title: "Mouse in menus",
                       detail: "The game's menus let the mouse go: point at a button and the menu's cursor goes there, "
                           + "click to pick it. The keys below are the menus' own while one is up.",
                       kind: .toggle, defaultValue: "1"),
        ] + SettingsCatalog.menuKeys.map { id, title, fallback in
            SettingDef(key: "menu_key_\(id)", section: "Keyboard and mouse", title: title, detail: "",
                       kind: .key(fallback), defaultValue: "")
        }),
        SettingGroup(title: "LAN play", symbol: "network", settings: [
            SettingDef(key: "network", section: "Network", title: "Network",
                       detail: "Lets the game use your connection. LAN play and online play need it.",
                       kind: .toggle, defaultValue: "0"),
            SettingDef(key: "lan_adapter", section: "Network", title: "LAN adapter",
                       detail: "Where the game looks for LAN and local-play lobbies. Pick ZeroTier's adapter to play "
                           + "with friends on your ZeroTier network as if you were on one LAN.",
                       kind: .networkAdapter, defaultValue: ""),
        ]),
        SettingGroup(title: "Shaders", symbol: "sparkles", settings: [
            SettingDef(key: "memory_fit_mode", section: "Performance", title: "Low memory start",
                       detail: "Auto stops Raiders when its guest pool exceeds the available memory budget. Start anyway keeps the full guest pool and lets macOS manage memory and swap. This does not reduce the game's memory needs and may be slow or fail.",
                       kind: .choice([("0", "Auto"), ("1", "Start anyway (8 GB Macs)")]),
                       defaultValue: "0", nextLaunch: true),
            SettingDef(key: "pipeline_threads", section: "Performance", title: "Shader compiler workers",
                       detail: "Fewer workers reduce simultaneous shader compilation and its peak memory use. Two is a starting point for an 8 GB Mac.",
                       kind: .choice([("0", "Auto"), ("1", "1"), ("2", "2"), ("4", "4")]),
                       defaultValue: "0", nextLaunch: true),
            SettingDef(key: "async_pipelines", section: "Performance", title: "Compile shaders in the background",
                       detail: "No pause when something new appears: it shows up a few frames late instead.",
                       kind: .toggle, defaultValue: "0"),
            SettingDef(key: "pipeline_libraries", section: "Performance", title: "Pipeline libraries",
                       detail: "Links the parts of a pipeline that compile once. Off makes each pipeline compile its shaders whole.",
                       kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "pipeline_optimize", section: "Performance", title: "Pipeline optimization",
                       detail: "A pipeline linked from libraries is optimized in the background, for faster GPU "
                           + "drawing. Off keeps the fast link and skips the second compile, at some drawing speed.",
                       kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "quick_pipelines", section: "Performance", title: "Quick first draws",
                       detail: "Compiles a quick pipeline for a new draw and replaces it with an optimized one in the background. Needs Pipeline libraries off.",
                       kind: .toggle, defaultValue: "0", nextLaunch: true),
            SettingDef(key: "prepare_shaders", section: "Performance", title: "Shaders of earlier runs",
                       detail: "Made before the game starts for no stutter, or while it plays to start sooner.",
                       kind: .choice([("2", "Before starting"), ("1", "While playing"), ("0", "Off")]),
                       defaultValue: "2", nextLaunch: true),
            SettingDef(key: "pipeline_warm", section: "Performance", title: "Pipeline warming",
                       detail: "Shaders found during preparation are compiled into the driver's cache before a draw "
                           + "asks for them. All parts is a long first compile that later runs take from the cache.",
                       kind: .choice([("0", "Off"), ("1", "Large parts only"), ("2", "All parts")]),
                       defaultValue: "1", nextLaunch: true),
            SettingDef(key: "startup_pipeline_seed", section: "Performance", title: "Startup shader seed",
                       detail: "Uses the prepared pipeline seed in the game's data folder when no shader cache exists yet. Works with Shaders of earlier runs set to Before starting.",
                       kind: .toggle, defaultValue: "1", nextLaunch: true),
            SettingDef(key: "memory_gb", section: "Performance", title: "Memory",
                       detail: "The memory the game sees. A game that runs out on the console's amount needs more.",
                       kind: .choice([("0", "Console's (3.2 GB)"), ("6", "6 GB (4.8 GB)"), ("8", "8 GB (6.8 GB)"),
                                      ("10", "10 GB (8 GB)"), ("12", "12 GB (experimental)")]),
                       defaultValue: "0", nextLaunch: true),
            SettingDef(key: "precise_float", section: "Performance", title: "Shader math",
                       detail: "Fast lets Metal optimize the game's shaders. Exact rounds as the Switch does.",
                       kind: .choice([("2", "Fast (recommended)"), ("1", "Exact"), ("0", "Fast everywhere")]),
                       defaultValue: "2"),
        ]),
    ]

    /// The controls the keyboard and mouse press (settings.txt's list kbm), and the game's default keys of each (kbm.c)
    static let keys: [(String, String, String)] = [
        ("ls_up", "Move forward", "W"), ("ls_down", "Move back", "S"), ("ls_left", "Move left", "A"),
        ("ls_right", "Move right", "D"), ("zr", "Shoot (ZR)", "Mouse Left"), ("r", "Sub weapon (R)", "Mouse Right"),
        ("zl", "Swim (ZL)", "Left Shift"), ("b", "Jump (B)", "Space, Backspace"),
        ("r3", "Special weapon (R stick)", "E"), ("x", "Map (X)", "Tab"), ("y", "Camera behind you (Y)", "R"),
        ("a", "A", "F, Return"), ("l", "L", "Q"), ("l3", "L stick click", "C"), ("up", "This way! (D-pad up)", "Up"),
        ("down", "Booyah! (D-pad down)", "Down"), ("left", "D-pad left", "Left"), ("right", "D-pad right", "Right"),
        ("plus", "Plus", "P"), ("minus", "Minus", "M"), ("rs_up", "Camera up", "I"), ("rs_down", "Camera down", "K"),
        ("rs_left", "Camera left", "J"), ("rs_right", "Camera right", "L"), ("cursor", "Free the mouse", "Left Alt"),
    ]

    /// The same controls' keys in the game's menus (menu_key_<id>, kbm.c's menu_defaults)
    static let menuKeys: [(String, String, String)] = [
        ("a", "Pick (A)", "Return, Space, F"), ("b", "Back (B)", "Backspace, Mouse Right"), ("l", "Tab left (L)", "Q"),
        ("r", "Tab right (R)", "E"), ("x", "X", "X, Tab"), ("y", "Y", "Y"), ("zl", "ZL", "Z"), ("zr", "ZR", "C"),
        ("up", "Up", "Up, W"), ("down", "Down", "Down, S"), ("left", "Left", "Left, A"), ("right", "Right", "Right, D"),
        ("plus", "Plus", "P"), ("minus", "Minus", "M"), ("l3", "L stick click", "Left Shift"),
        ("r3", "R stick click", "Left Ctrl"), ("rs_up", "Right stick up", "I"), ("rs_down", "Right stick down", "K"),
        ("rs_left", "Right stick left", "J"), ("rs_right", "Right stick right", "L"),
    ]

    static var all: [SettingDef] { groups.flatMap(\.settings) }
}

/// The game's .ini, read and written as settings change. The runtime makes the file at the game's first start; until
/// then the launcher writes the keys it sets into a new one, which the runtime fills in.
@Observable
@MainActor
final class GameSettings {
    private(set) var file: IniFile
    let url: URL
    /// Raiders has fewer graphics options than Splatoon 3: its page leaves out what only Splatoon 3's hooks act on
    let isRaiders: Bool
    private(set) var error: String?

    init(url: URL, isRaiders: Bool = false) {
        self.url = url
        self.isRaiders = isRaiders
        file = IniFile.load(url)
    }

    /// The graphics options that act through the 0100 executable's own hooks alone (its LOD bind and vignette
    /// binder have no twin in Raiders, and the framerate hooks drive smooth motion and dynamic resolution
    /// there) do nothing in Raiders, so its page doesn't list them. Every other setting is the runtime's or
    /// works through both executables' hooks, for any game
    static let splatoonOnly: Set<String> = [
        "adapt_aspect", "vignette", "smooth_motion", "lod_scale",
        "dynamic_resolution", "dynamic_resolution_min", "dynamic_resolution_fps",
    ]
    func appliesToGame(_ key: String) -> Bool { !isRaiders || !Self.splatoonOnly.contains(key) }

    var exists: Bool { FileManager.default.fileExists(atPath: url.path) }

    func reload() { file = IniFile.load(url) }

    var smoothMotionEnabled: Bool { (file.value("smooth_motion") ?? "0") != "0" }

    /// The Renderer picker's values: the runtime's renderer (0 Vulkan, 1 Metal) with, for Vulkan, its vulkan_driver
    /// (auto, moltenvk, kosmickrisp), both in [Graphics]
    static let vulkanAuto = "0", vulkanMoltenVK = "0:moltenvk", vulkanKosmicKrisp = "0:kosmickrisp", metal = "1"
    private var rendererChoice: String {
        if (file.value("renderer") ?? "0") == "1" { return Self.metal }
        switch file.value("vulkan_driver") ?? "auto" {
        case "moltenvk": return Self.vulkanMoltenVK
        case "kosmickrisp": return Self.vulkanKosmicKrisp
        default: return Self.vulkanAuto
        }
    }

    func value(_ def: SettingDef) -> String {
        if def.key == "renderer" { return rendererChoice }
        return file.value(def.key) ?? def.defaultValue
    }

    func set(_ def: SettingDef, _ value: String) {
        guard self.value(def) != value else { return }
        if def.key == "renderer" {
            let parts = value.split(separator: ":", maxSplits: 1).map(String.init)
            file.set("renderer", parts.first == "1" ? "1" : "0", section: def.section)
            /* Metal keeps the Vulkan driver chosen before, for when Vulkan is picked again */
            if parts.first != "1" { file.set("vulkan_driver", parts.count > 1 ? parts[1] : "auto", section: def.section) }
        } else {
            file.set(def.key, value, section: def.section)
        }
        if def.key == "smooth_motion" && value == "0" {
            file.set("fps_limit", "game", section: "Performance")
        }
        do {
            try file.save(to: url)
            error = nil
        } catch {
            self.error = "Couldn't save the settings: \(error.localizedDescription)"
        }
    }

    /// A key the catalog doesn't show (the online settings), in section when the file doesn't have it yet
    func setRaw(_ key: String, _ value: String, section: String) {
        guard file.value(key) != value else { return }
        file.set(key, value, section: section)
        do {
            try file.save(to: url)
            error = nil
        } catch {
            self.error = "Couldn't save the settings: \(error.localizedDescription)"
        }
    }

    func toggle(_ def: SettingDef) -> Bool { value(def) != "0" }

    func applyGraphicsPreset(_ name: String) {
        guard ["Performance", "Balanced", "Quality"].contains(name) else { return }
        let fast = name == "Performance", high = name == "Quality"
        let values = [
            "resolution": fast ? "0.75" : high ? "1.5" : "1",
            "dynamic_resolution": high ? "0" : "1", "dynamic_resolution_min": fast ? "0.5" : "0.625",
            "dynamic_resolution_fps": "60", "shadows": fast ? "0" : "1", "bloom": fast ? "0" : "1",
            "depth_of_field": high ? "1" : "0", "vignette": fast ? "0" : "1", "fog": "1",
            "anisotropy": fast ? "1" : high ? "16" : "4", "texture_lod_bias": fast ? "1" : "0",
            "presentation_filter": "1", "smooth_motion": "0", "fps_limit": "game", "vsync": "1",
        ]
        for def in SettingsCatalog.all where appliesToGame(def.key) {
            if let value = values[def.key] { file.set(def.key, value, section: def.section) }
        }
        do { try file.save(to: url); error = nil }
        catch { self.error = "Couldn't save the settings: \(error.localizedDescription)" }
    }

    func controllerValue(_ control: String) -> String {
        let def = SettingsCatalog.all.first { $0.key == "gamepad_map" }!
        for token in value(def).split(whereSeparator: { $0.isWhitespace }) {
            let pair = token.split(separator: ":", maxSplits: 1)
            if pair.count == 2 && pair[0].lowercased() == control { return String(pair[1]) }
        }
        return SettingsCatalog.controllerControls.first { $0.key == control }?.fallback ?? "None"
    }
    func setControllerMapping(_ control: String, _ target: String) {
        guard SettingsCatalog.controllerControls.contains(where: { $0.key == control }),
              SettingsCatalog.controllerButtons.contains(target) else { return }
        let def = SettingsCatalog.all.first { $0.key == "gamepad_map" }!
        var tokens = value(def).split(whereSeparator: { $0.isWhitespace }).map(String.init)
        tokens.removeAll { $0.split(separator: ":").first?.lowercased() == control }
        tokens.append(control + ":" + target)
        set(def, tokens.joined(separator: " "))
    }

    func resetAll() {
        for def in SettingsCatalog.all where appliesToGame(def.key) { set(def, def.defaultValue) }
    }

    /// The label a choice shows, for the Play screen's summary.
    func label(_ key: String) -> String {
        guard let def = SettingsCatalog.all.first(where: { $0.key == key }) else { return "" }
        let v = value(def)
        switch def.kind {
        case .controllerMap: return "Custom buttons"
        case .text: return v
        case .toggle: return v == "0" ? "Off" : "On"
        case .choice(let options): return options.first { $0.value == v }?.label ?? v
        case .networkAdapter: return NetworkAdapter.choices().first { $0.value == v }?.label ?? v
        case .key(let fallback): return v == "None" ? "No key" : KeyNames.shown(v.isEmpty ? fallback : v)
        }
    }
}
