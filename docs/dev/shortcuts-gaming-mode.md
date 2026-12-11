# Direct launch, Steam and gaming mode

On a prepared game's Play page, **Game shortcuts…** creates a desktop shortcut or adds the selected game to a
Steam account. Windows uses a `.lnk`, Linux a `.desktop` file, and macOS a small `.app`. The shortcut contains only
the launcher's location, the title ID and the data directory. Keep the launcher installed at that location;
recreate the shortcut after moving it. Moving or removing the data directory also requires recreating it.

The shortcut invokes Inkypaint's windowless runner, using the same runtime deployment, game settings, logging and
LinkSol credential handoff as Play. It stays alive until the game exits so Steam can track the running game and its
controller layout. It creates no launcher window, game chooser or updater, and never restores the launcher. Escape
closes the game directly. Exit codes propagate to the parent. Configure online play and sign in in the normal
launcher first; an online configuration without saved credentials fails instead of silently launching offline.
No password is placed in a shortcut, Steam's files or the process arguments.

The underlying interface, on all three desktop platforms, is:

```sh
inkypaint --launch-game 0100C2500FC20000 --data-dir "/path/to/data"
inkypaint --launch-game 0400380020056000 --data-dir "/path/to/data"
```

On macOS, `inkypaint` here means the main executable inside `inkypaint.app/Contents/MacOS/`. Desktop shortcuts
execute it directly rather than asking Launch Services to activate an already-open launcher instance. Settings
and game selection in the interactive launcher are preserved.

## Steam entries and artwork

Exit Steam completely before adding a game, then choose the account in **Game shortcuts…**. If detection does not
find the desired installation, select its `Steam/userdata/<account number>` directory. Linux detection includes
the conventional and Flatpak installations; Windows uses the current user's Steam registry path; macOS uses
Application Support. Accounts are identified by their numeric directory rather than guessed from the last login.

The shared exporter preserves unrelated entries and unknown binary VDF fields. Re-exporting the same launcher,
title and data directory updates that entry while retaining its app ID, tags and controller/overlay preferences.
It saves the previous database as `config/shortcuts.vdf.inkypaint.bak` and replaces the database through a temporary
file. It refuses to modify Steam's database while Steam is running. Start Steam again after export.

The exporter tries the game's public Wikipedia page-image endpoint and its Wikimedia-hosted thumbnail. It
requires no API key. If this is unavailable, it uses bundled game branding, or a title card if branding is absent.
**Choose artwork…** accepts the player's own image and takes precedence over automatic retrieval. Portrait,
landscape, hero and logo-sized PNGs are installed in the account's `config/grid` directory. These are fitted
versions of one source image; they are not independently curated SteamGridDB assets. Cached images stay outside
the repository in the launcher's application-data artwork folder. Artwork remains its owner's work.

## SteamOS / gamescope (Qt launcher)

The Windows/Linux launcher uses fullscreen gaming mode when `GAMESCOPE_WAYLAND_DISPLAY` is present,
`XDG_CURRENT_DESKTOP` names gamescope, or `STEAM_GAMEPADUI=1`. Pass `--gaming-mode` to force this behavior.
It lowers the desktop minimum window size, hides instead of minimizing while playing, and returns fullscreen
when the game ends. Escape in the game closes it directly in this mode, avoiding a second launcher confirmation
window competing with the game for gamescope focus. Direct game shortcuts never return to the launcher.

The Qt launcher reads SDL gamepads for navigation. D-pad/left stick move through the focus chain; A/Cross
activates, B/Circle goes back, and shoulders move to the previous/next control. Switch controllers use the button
labels SDL reports. Left/right adjust editable controls; a combo box uses normal arrow navigation. Shoulders can
leave an editable control. Buttons, switches, choices and sidebar items have visible focus borders, and settings
scroll to the focused control. Modal dialogs keep Qt's focus trapping. Controller handles are released when the
launcher is hidden or loses application focus, leaving the runtime access to the device. The macOS SwiftUI
launcher retains its existing keyboard/accessibility navigation; SDL launcher navigation is in the Qt frontend.

## Steam Input and motion

The runtime accepts Steam Input's gamepad/keyboard/mouse output when launched through Steam. This is SDL input
compatibility, not the Steamworks native action API; no Steam app ID, SDK library or action manifest is bundled.
The runtime now opts into SDL's native Steam Controller HIDAPI driver before starting gamepads, respecting
`SDL_JOYSTICK_HIDAPI_STEAM=0` if the user overrides it. Its existing accelerometer/gyro path handles the sensors
SDL exposes. SDL's defaults cover Steam Deck HIDAPI and recognized ROG Ally built-in sensor fusion; sensor access
still depends on OS drivers and permissions.

Steam Input may expose a virtual Xbox controller with no raw motion sensors. For native gyro, disable Steam Input
for this shortcut and let SDL read the physical device, where supported. Alternatively, map gyro to mouse in
Steam and enable the game's mouse aiming. The runtime log lists the controller and enabled sensors, or reports
that it exposes no sensors. Neither an Xbox-style virtual controller nor enabling a hint can create missing
hardware sensor data.

References: [SDL Steam Controller hint](https://wiki.libsdl.org/SDL3/SDL_HINT_JOYSTICK_HIDAPI_STEAM),
[Steam Deck hint](https://wiki.libsdl.org/SDL3/SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK),
[SDL sensor fusion](https://wiki.libsdl.org/SDL3/SDL_HINT_GAMECONTROLLER_SENSOR_FUSION),
[Valve's input integration guide](https://partner.steamgames.com/doc/features/steam_controller/getting_started_for_devs).

## Verification

`inkypaint-test-shortcuts` checks binary VDF preservation and malformed input, stable repeat exports, argument
quoting and native desktop export. It does not modify a real Steam library. It can also be compiled directly:

```sh
clang++ -std=c++17 -Isrc/launcher/Shortcuts/include tests/launcher_shortcuts.cpp -o /tmp/inky-shortcuts
/tmp/inky-shortcuts
```

The Qt `launcher_direct` test uses a synthetic subprocess, isolated settings and temporary data. It verifies game
selection, missing-credential rejection, stdin closure, environment cleanup and exit propagation without a GUI.
`launcher_controller` uses SDL virtual gamepads to exercise focus traversal, activation, modal dismissal and
device-handle release. Existing runtime `gamepad` and `kbm` tests cover controller sensors and mouse motion.
Physical Deck/Ally/Steam Controller and real gamescope/Steam-overlay behavior need device testing on their hosts.

`python3 tests/launcher_direct.py <launcher executable>` checks the real Swift or Qt direct entry point with a
synthetic shell runtime and an invalid Qt platform plugin, verifying that it runs without initializing a GUI.
