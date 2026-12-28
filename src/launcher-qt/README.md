# The Qt launcher

The Windows and Linux launcher: Qt 6 with Qt Quick. `main.cpp` sets it up, `AppModel` holds its state, and the pages are in `qml/`. The build steps are in [build.md](../../build.md#build-the-qt-launcher).

## Drawing

The plates, splats and halftone behind the pages are drawn in C++ (`inkpaint.cpp`), not with QML `Canvas`.

A `Canvas` rasterises in JavaScript on the GUI thread and repaints whenever its size changes. The halftone was one path of about 10,000 dots: 0.2 s to fill at 900 px wide, 1.7 s at 1920 px. The window's first frame came after about 3 s, because the halftone filled once at the first size and again after the compositor's resize. Each interactive resize stalled for 0.6 s on average, up to 1.25 s.

- `HudPlate` is a `BorderImage` whose image comes from `image://inkplate/...`. The image is rendered once per color, cut and scale, then nine-sliced, so resizing a plate does not repaint it.
- `SplatMark` is an `Image` from `image://inkmask/...`, a mask tinted once per color. Resizing and rotating it only scale the image.
- `Halftone` renders its dots on a worker thread and stretches the last image while a new size renders.

All three are images, not custom scene-graph geometry. That keeps them working on Qt Quick's software backend, which `scripts/package_linux_appimage.py` uses for its headless check. With these, the first frame comes after about 0.45 s, and a resize costs the GUI thread under 1 ms.

Draw new launcher art the same way. Use an image or a provider, and don't use a `Canvas` whose size follows the window.

## Tray

`tray.cpp` adds a system tray icon. Its menu has Open, Play or Stop, Online, Settings and Quit. With the tray on (Settings, "Keep running in the tray"), closing the window hides it, and "Minimize while playing" takes the window off the taskbar.

Quitting while a game runs asks first, because quitting ends the game. The launcher owns the game process and its LinkSol presence.

Without a tray, the window closes and minimizes as before. Stock GNOME has no tray, and a headless run has none either.

Only one launcher runs per user and settings location. A second start sends `show` to the first over a local socket, which brings its window back from the tray, and then the second start exits. Runs with `INKYPAINT_SCREENSHOT` set skip this check, so the packager's headless check works next to a running launcher.

## Started by a game library

`inkypaint.exe --library DIR [--allow-mod MOD]... [--play]` works on a folder that a game library such as the Infinity Launcher keeps, in the layout of `scripts/launcher_cli.py`: `work/`, `save/`, `mods/`, `logs/` and `inkypaint.ini`. The launcher's own preferences go to `launcher/` in it, so a normal Inkypaint on the same PC shares nothing with it.

- Settings are written to `inkypaint.ini` without sections, because the library reads and writes the same keys that way. What is set in either place counts for the next start.
- The folder can't be changed, and there are no game shortcuts and no updater: these are the library's.
- `--allow-mod` names a mod that may run code (`DM_PLUGINS`, [PLUGINS.md](../../dm/pc/PLUGINS.md)). Such a mod takes the game online, so the launcher does not sign in to LinkSol and hides the Online page, the support logs and the overlay's Friends and Matchmaking tabs.
- `--play` starts the game at once without a window. The launcher stays for the overlay and ends with the game, with its exit code. Closing the window during a game does the same. When the game can't start, the window opens and says why.
- Escape's close request has no window to ask in then: a toast points to the overlay's "Close the Game".
- With a launcher already running on the folder, `--play` asks that one to play, and waits until the game ends.

## Damaged game copies

When `nx_extract` stops because files of the NSP fail the NCA's hash check, `prepare_pc_title.py` prints a `damaged` progress event with the count and the first 200 files. The launcher shows them and asks whether to continue anyway. Cancel is the default, because the better fix is a good copy. Continue runs the same preparation with `--allow-damaged`. The script lists the files written as read in `extract/damaged-files.txt`, so the state survives restarts. While that file exists, the Files page shows a warning, a crash names the damaged files as the likeliest cause, and support logs include the list. A truncated or malformed package is never offered this way: `--allow-damaged` cannot read it ([packing reference](../../docs/reference/packing.md#the-pc-launchers-preparation-stops-at-files-fail-the-ncas-hash-check)).

`INKYPAINT_DAMAGED_SAMPLE=ask` (the popup) or `=install` (the Files page warning) shows sample data, for screenshots.

## Game builds without online play

LinkSol online play exists only for the builds in `Grid0::supportedBuilds` (12.0.1 and 11.3.0). The runtime accepts the launcher's sign-in only for them (`is_grid0_compatible_build` in `dm/pc/aot/runtime/account_local.cpp`), and LinkSol publishes its patches only for them. Preparation still accepts another update, such as 12.0.0, and that game runs offline. The launcher reads the installed build from the main NSO's header. For any other build, it shows the version from `control.nacp` and a warning on the Play, Online and Files pages, and Play starts the game offline without signing in. A direct launch (a Steam or desktop shortcut) shows no page, so the game log's first line names the build instead.

## Closing the game from the game

With the mouse free and the in-game overlay closed, Escape in the game writes `<work dir>/<title ID>.quit-request`. While the game runs, the launcher checks for it every 250 ms, removes it, brings its window back and asks "Close <game>?". Keep Playing is the default and minimizes the launcher again. Leftover files are removed when the game starts and when it ends. This popup is separate from the tray's quit question, which quits the launcher. `INKYPAINT_QUIT_SAMPLE=1` shows it without a game.

## Controllers

`controllerinput.cpp` reads gamepads with SDL3 (gamepad subsystem only; Qt keeps its own windowing) and turns them into the launcher's keyboard focus model. `focusnav.cpp` does the mapping:

- The d-pad and left stick walk the Tab focus chain, after 400 ms and then every 100 ms. Sliders, combo boxes and text fields keep their arrow keys.
- A (or Cross) presses the focused control as Space, or as Return in a text field.
- B (or Circle) and Back send Escape.
- L and R send Backtab and Tab.

Every control that is reachable by keyboard is therefore reachable by controller, with the same lime focus edge.

The pads are open only while the launcher is the active app and its window is shown. When the game is in front, or the window is hidden in the tray, the launcher releases them, so the game can claim Steam and Deck devices exclusively. `controller.cmake` uses the system SDL3 or builds 3.4.18 statically. `tests/launcher_controller.cpp` drives a virtual SDL gamepad against a window on the offscreen platform.

### Stick calibration

Analog sticks do not reach equally far in every direction, so the Controls page records how far each stick of a pad actually reaches and the runtime reshapes input onto the circular gate the game expects: Dolphin's `ReshapableInput` idea (directional calibration, no global sensitivity multiplier).

- **Collecting.** `stickcalibration.{h,cpp}` and `qml/StickCalibrationCard.qml` on the Controls page: Start sweeps the left stick while the user rotates it in wide circles, Next does the right stick, Save stores the result. The card draws the boundary as it grows, against the gate and the profile's deadzones, with the live raw position; Retry restarts the stick being collected, Cancel discards the sweep and unsaved edits. `controllerinput.cpp` reads the axes with the same normalization the runtime's SDL3 poll uses, so what is collected is what run time sees.
- **The math and the file** are `dm/pc/aot/runtime/stick_calibration.{h,cpp}`, compiled into the launcher unchanged and into the runtime too: 32 boundary samples per stick (the largest radius seen at each of 32 angles, chords chained as in Dolphin's `UpdateCalibrationData`), a center from the stick's first rest samples, ray/chord interpolation of the boundary radius at the input's angle, then the inner and then the outer deadzone.
- **The file** is `<work dir>/<title ID>.stickcal`, beside the settings ini (`DM_PC_STICKCAL` points the runtime at another one). Ini-style with `version=1`, one section per controller keyed by the SDL GUID plus the pad's serial when it reports one (else vendor:product:name): both sticks' enable flags, the inner and outer deadzone, and each stick's center and 32 radii. A section that cannot be read leaves that controller uncalibrated, saving replaces only the selected controller's section, and a sweep may be stored only after it reaches at least 24 of the 32 sectors and pushes past radius 0.30.
- **Applying.** `Sdl3GamepadManager::poll_pad` and the GLFW fallback in `engine.cpp` call `stickcal::store().process(...)` in place of the plain radial deadzone. With a saved profile the input is centered, reshaped onto the gate and deadzoned by the profile — which replaces, and never stacks with, the `gamepad_deadzone` setting; without one the old path runs bit-for-bit as before. The store reloads the file when it changes, so a calibration saved while the game runs applies without a restart, and a controller without a profile is untouched.
- **Limits.** Two pads of the same model without serial numbers share one profile (the GUID is then the only identity). The GLFW fallback applies a profile only where both sides report the same GUID string; SDL3 polls whenever it is present, so that mismatch is rare and falls back to the plain deadzone.
- **Tests.** `inkypaint-aot-stick-cal-test` (`dm/pc/aot/tests/stick_calibration_test.cpp`): twelve scenarios from the layout through persistence, the legacy pipeline bit-for-bit, invalid files and the live reload.

## In-game overlay

Shift+Tab or Home in the game opens an overlay drawn inside the game window, as Steam's is. It has three tabs:

- **Friends**: who is online and what they're playing; offline friends are collapsed. You can accept or deny incoming requests and add a friend.
- **Matchmaking**: the LinkSol website's matchmaking tab, with your own room first.
- **Quick**: the performance HUD and Discord presence switches, the logs folder, and a button back to the launcher.

While the overlay is closed, short toasts appear in the corner. They fire when a friend comes online or starts playing, when a friend request arrives, and when your room changes (you join one, someone joins, or the match starts).

### Why it is built this way

- **The launcher draws the UI, the game composites it.** The UI is native Qt Quick in the launcher's own components (Theme, HudPlate, HudCard, InkButton, PlayerRow and the rest), not a web view and not a second UI toolkit inside the game. The game only blits a premultiplied RGBA texture over its frame. A separate always-on-top window over the game would fail on exclusive fullscreen and on Wayland, and couldn't take the game's controller input.
- **Shared memory, not a socket.** `dm/pc/overlay/overlay_shm.h` is the whole protocol:
  - `OverlayHost` creates the file (user-only permissions, in the runtime directory, named with the launcher's pid and a random suffix) and passes its path in `INKYPAINT_OVERLAY_SHM`. The file is deleted when the game ends.
  - Frames go through a lock-free triple buffer: the launcher writes a buffer that is neither `published` nor `reading`. Input comes back through a ring of events: mouse, wheel, GLFW keys, text, and controller `NavCode`s. Both sides keep a heartbeat.
  - Game exit is detected from the `QProcess`, never from the heartbeat, because the heartbeat stops while the game window is minimised.
- **Offscreen rendering in the main QML engine.** `OverlayPanel.qml` is created in the same `QQmlEngine` as the main window, so `app`, `tray`, `Theme` and the image providers all work. It renders through `QQuickRenderControl`:
  - With QRhi, it renders into a `QRhiTexture` render target and reads back with `QRhiResourceUpdateBatch::readBackTexture`. An offscreen frame ends synchronously, so the pixels are ready after `endFrame()`. `<rhi/qrhi.h>` needs `Qt6::GuiPrivate`.
  - With `QT_QUICK_BACKEND=software` (the AppImage's headless check), it renders into a `QImage` through `QQuickRenderTarget::fromPaintDevice`.
  - The window is sized in frame pixels (at most 2560×1440), so input coordinates map 1:1. The panel lays out about 1000 logical px tall and is scaled up by `scale` (1.08 at 1080p, 1.44 at 1440p).
  - It renders only when the scene changed, at most about 60 fps, and nothing at all while the overlay is closed and no toast shows. Then a 33 ms tick only reads the input ring and writes the heartbeat.
  - A toast frame is transparent outside the toast. `toast_active` goes to 1 only once that frame is published, so the game never shows a stale panel frame as a toast.
- **One controller model.** The game owns the controller while it plays, so the overlay never opens SDL pads. The game sends `NavCode`s instead:
  - Up/Down/Left/Right, Accept and Back go through the same `FocusNav::send` the launcher's SDL pads use, into the offscreen window. Every overlay control is therefore reached the same way as in the launcher.
  - PrevTab and NextTab switch tabs, and Action refreshes matchmaking.
  - Escape (B) closes the overlay by setting `request_close`.
  - The offscreen window never gets a real activation. `OverlayHost` sends it a FocusIn on each open, and again whenever input finds nothing focused. Qt Quick accepts that only while no launcher window has the app's focus, which is the case while the game is in front.
- **Data sources.**
  - Friends come from `OnlineModel`. While the game runs, the overlay refreshes them through `refreshIfStale` every 30 s, or every 10 s while it is open; it adds no API calls of its own.
  - Matchmaking calls the website's JSON API (`GET /matchmaking/data` and the same POST actions as its page) on `https://linksol.doughston.dev`, or on `INKYPAINT_WEB_URL` if set. It sends the LinkSol BaaS access token as a bearer, and `Grid0Session::webCall` signs in again once on a 401.
  - Matchmaking polls every 3 s while the overlay is open, every 15 s while the game runs (for toasts), and never without a game.
  - The overlay shows controls only where the view allows them: moderator-only actions for moderators, Start and Pause on queues you're in. Adding bots is moderator-only, as on LinkSol; the room's host or a moderator can kick them. The website's `confirm()` prompts become a second press of the same button, which also works on a controller.

### Self-test

`INKYPAINT_OVERLAY_SELFTEST=<path>` is for testing only. The launcher starts as usual, but:

- it creates the shm file at `<path>` with no game, using sample friends and matchmaking data (the panel shows "TEST DATA");
- it hides its window, as "Minimize while playing" does;
- it shows one toast.

A fake game then maps the file. It sets `view_width`/`view_height` and `visible`, pushes events into the ring, and copies frames out by the triple-buffer rules. Such a client is about 100 lines of C++ against `overlay_shm.h` and is not kept in the repository. Run it once normally and once with `QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software`. Under the offscreen platform, the self-test also clears the platform's stale focus window, which a desktop session doesn't have.
