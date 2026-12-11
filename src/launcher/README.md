# the macOS launcher!

Raiders' **Game Files** accepts a decrypted ExeFS/RomFS folder or a `.nup` v1 package. Choose **Choose NUP…** and
prepare the game to verify, extract and recompile it without decryption keys. See [NUP import](../../docs/dev/nup-import.md)
for supported packages and limits.

**Game shortcuts…** on Play creates a desktop app shortcut or adds the selected game to Steam with artwork.
Both run the game without a launcher window, retaining settings and secure LinkSol sign-in. See
[shortcuts and gaming mode](../../docs/dev/shortcuts-gaming-mode.md) for usage and Steam Input/gyro details.

the SwiftUI launcher for macOS 26 and later! it handles setting up Splatoon 3, starting it, and signing into LinkSol.
these are the main pages:

- **Play**: starts the game and stops it. It also shows the frame rate, resolution and shader settings.
- **Online**: online play on LinkSol, the community's servers. You sign in with your LinkSol account, see your friend
  code and your friends, add friends by code, and answer friend requests. It also downloads LinkSol's patches for the
  game's code and recompiles the game with them.
- **Settings**: edits the game's settings file, `<data>/recompiled/0100C2500FC20000/0100C2500FC20000.ini`.
- **Game Files**: sets the game up. You pick the base NSP, the 12.0.1 update and `prod.keys` (drag them in, or point
  at a folder), and it extracts and recompiles the game with a progress view. A stepped slider picks the recompiler's
  optimization from `O0` (the fastest recompile, the slowest game) to `O3` (the opposite), and the next prepare or
  recompile uses it. It can also play a game that `inkypaint.sh prepare` already made: choose that data folder
  (`local/data` in the checkout).

## Building

```sh
./inkypaint.sh launcher        # builds the runtime, then build/launcher/inkypaint.app
```

`scripts/package-launcher.sh` builds the self-contained app:

- the launcher;
- the runtime (`scarletnx`), which extracts and recompiles the game, and runs it from a copy placed next to the game;
- MoltenVK;
- KosmicKrisp, with its Vulkan loader: from `local/kosmickrisp`, else from the newest LunarG Vulkan SDK in
  `~/VulkanSDK` that has it, or from the SDK's `macOS` folder that `INKY_KOSMICKRISP` names (`INKY_KOSMICKRISP=none`
  leaves it out). The SDK is several GB, and the app takes a few files of it: copy them into `local/kosmickrisp`
  once, and the SDK can go:

  ```sh
  sdk=~/VulkanSDK/<version>/macOS
  mkdir -p local/kosmickrisp/lib local/kosmickrisp/share/vulkan/icd.d local/kosmickrisp/Licenses
  cp -L $sdk/lib/libvulkan_kosmickrisp.dylib $sdk/lib/libvulkan.1.dylib local/kosmickrisp/lib/
  cp $sdk/share/vulkan/icd.d/*[Kk]osmic[Kk]risp*.json local/kosmickrisp/share/vulkan/icd.d/
  cp -R $sdk/../Licenses/. local/kosmickrisp/Licenses/ 2>/dev/null; cp $sdk/../LICENSE* local/kosmickrisp/ 2>/dev/null
  ```
- Homebrew's LLVM, with its libraries relinked through `@rpath`.

It signs the app ad hoc, so it runs on the Mac that built it. You need Xcode 26.

To work on the UI, open this folder in Xcode 26 (File › Open… › `src/launcher`). Run it from the scheme with these
environment variables:

- `INKYPAINT_RUNTIME`: the path to `build/macos/scarletnx`.
- `INKYPAINT_MOLTENVK`: the path to `libMoltenVK.dylib` in `local/moltenvk`.

## Where things go

| What | Where |
| --- | --- |
| The extraction and the recompiled game | `~/Library/Application Support/inkypaint/data` (or the data folder you chose) |
| Game output (one log per launch) | `~/Library/Logs/inkypaint` |

**Game Files** shows where your data lives. when you update the app, it copies the newer runtime over the game's
copy next time you press **Play**. a runtime-only fix normally doesn't need a whole game recompile!

**Show Save Location** opens your saves in Finder. The runtime normally keeps shared saves in
`~/Library/Application Support/scarletnx/save`, separately from the launcher's `inkypaint/data` installation folder.
For a portable installation inside `.scarletnx`, it uses that folder's `save` directory instead. It also finds older
saves in `<data>/recompiled/<title ID>/<title ID>_data/save`. If both hold saves for the selected game, it opens both folders.
Before the first save, it shows the expected location if the folder does not exist yet.

Both games offer **Use an Existing Data Folder…**. You can choose the data root, its `recompiled` folder, or a
title folder inside it. Detection checks for the runtime, compiled module and main program. If a remembered
folder was deleted, startup checks Application Support and the usual checkout locations for a complete install,
then uses Application Support for new preparations. Keep installations there when replacing a source checkout.

On an 8 GB Mac, Raiders' Auto memory check can stop before graphics initialization. **Settings → Shaders → Low
memory start → Start anyway (8 GB Macs)** bypasses that check while preserving the guest memory pool the game's
allocator expects. It does not allocate that entire pool as resident RAM at startup, nor does it reduce the game's
working set. macOS may compress or swap memory as it is touched. **Shader compiler workers → 2** reduces concurrent
shader compilation. These settings need a restart. Gameplay memory and performance still depend on the scene.

The ink splats in `dist/launcher` are white masks, tinted where they are drawn. The app's icon is there too. The
repository keeps its binaries in `dist/`, so the script copies them into the app, and a run from Xcode reads them
from the checkout.

## Online play

The launcher talks to LinkSol with the Mac's own TLS (Network.framework). It trusts the server only when its
certificate chains to the SwitchNet Local CA and names the host it answers for. Your password stays in `~/Library/Application Support/inkypaint/Credentials/linksol.json`, with mode 0600
inside an owner-only directory. Rebuilds do not request login-Keychain authentication. An old Keychain entry is
migrated only if macOS permits reading it without a prompt; otherwise sign in to LinkSol once. When **Play online** is on, the launcher sets `network=1`, `linksol=1`, `linksol_server` and `linksol_user` in
the game's settings, and hands the game the password on its standard input when it starts. The game then signs in
itself (`src/nx/hle/services/network/linksol.c`). The game's own TLS finds the Mac's trusted roots and the SwitchNet CA
where a console has its firmware's, so no firmware is needed.

The patches come from the newest `patches-<serial>` release of LinkSol-Network/LinkSol-cfw. Each file is checked against
the release's manifest. They go in the game's data folder as mods, `mods/linksolplus-<category>/exefs/<build ID>.ips`,
and only count once the game is recompiled. The Online page offers that recompile, which keeps the extraction.

The Play page shows the game's logo when `local/branding/splatoon3-logo.png` exists at build time (a transparent PNG;
the script copies it into the app). It is the game's artwork, so it stays in the git-ignored `local/` folder. Without
it, the page shows the title in type. From Xcode, `INKYPAINT_LOGO` points at the file.
