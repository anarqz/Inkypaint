# Inkypaint on nxnative

Private local experiment based on [seedds/nxnative](https://github.com/seedds/nxnative). The first target is Splatoon 3 11.3.0 on Apple silicon. It uses nxnative’s direct ARM64 execution and Metal renderer. Splatoon Raiders has an upstream profile of its own.

## Inkypaint launcher

The SwiftUI launcher in `src/launcher` uses nxnative for both Prepare and Play. **Game Files** accepts the Splatoon 3 base NSP, 11.3.0 update and keys, a decrypted dump, or an existing nxnative game app. The Raiders setup accepts its decrypted folder or NUP. Game apps, saves and delivery data live in the launcher's selected data folder.

Follow [nxnative’s Mac requirements](README.md#requirements) and install its Python dependencies. Grid0+ guest TLS uses the OpenSSL 3 static libraries from Homebrew’s `openssl@3` package or the build’s `OPENSSL_PREFIX`. Then package the launcher from this checkout with your Python executable.

```sh
scripts/package_inkypaint_launcher.sh "/absolute/path/to/venv/bin/python" "/absolute/path/to/Inkypaint.app"
```

An optional third argument is the absolute path to a prepared Splatoon 3 game app. It gives the launcher a game to open immediately. Preparing a game in the launcher builds its managed copy. The source checkout and Python location are recorded in the launcher and can be overridden with `INKYPAINT_NXNATIVE_ROOT` and `INKYPAINT_NXNATIVE_PYTHON`.

The **Online** page retains Grid0+ sign-in, friends, friend requests and patch downloads. **Refresh BCAT Delivery** fetches the manifest and verifies each file's SHA-256 before writing the local cache. The launcher refreshes BCAT before an online-enabled launch. nxnative exposes that cache through its `nn::bcat` hooks. Account tokens reach the game over a pipe. The launcher also supplies friend IDs, profiles and cached pictures, and posts a presence heartbeat while the game is running.

## Try the Mac build

Follow [nxnative’s Mac requirements](README.md#requirements). Use an NSP directory with your base game and 11.3.0 update, plus your own keys, or use an already decrypted dump with `exefs/` and `romfs/`. For a decrypted dump, omit the `-k` option. Use a separate work directory. The bundle ID below selects the experiment’s own save and log folders under `~/Library/Application Support/Inkypaint-nxnative` and `~/Library/Logs/Inkypaint-nxnative`.

```sh
python3 scripts/build_ipa_from_nsp.py "/path/to/Splatoon 3 dump" \
  --title-id 0100C2500FC20000 --platform mac-app \
  --app-name "Inkypaint nxnative" --bundle-id net.grid0.inkypaint.nxnative \
  --work-dir "/path/to/Splatoon 3 dump/inkypaint-nxnative-build" \
  -k "/path/to/prod.keys" --out "/path/to/Inkypaint nxnative.app"
```

For the Grid0+ build, add `--grid0-mods "/path/to/Inkypaint game data/mods"`. This takes the installed `grid0plus-*/exefs/*.ips` files for the 11.3.0 main NSO from your Inkypaint installation. nxnative applies them as part of its rewriter and reruns that stage when the set or content changes.

To check Grid0+ sign-in, run `python3 scripts/inkypaint_grid0.py YOUR_USERNAME` in a terminal. To pass the resulting ID token to the compatible game host, add `--app "/path/to/Inkypaint nxnative.app"`. The password prompt is hidden, and the token is passed through a pipe. The host keeps the token for local profile 1 until it expires. Launch again to obtain a fresh token.

## Bring-up status

- The local 11.3.0 dump uses SDK 20.5.22 and NVN. nxnative generates a provisional profile for Splatoon 3 on the first build. The startup preview reached the opening scene and character creation on an Apple M2. Its partial shader library can leave missing draws later in the game.
- The Grid0+ port covers executable patches, launcher sign-in and presence, friend data, BCAT delivery, guest IPv4 sockets, and DNS and verified TLS for the Grid0+ server. Guest networking turns on when the patched game receives a valid launcher token. The test mode `DM_GRID0_GUEST_NETWORK=1` allows local TCP and UDP tests without a token. Live news and matchmaking still need validation.
- For Windows and Linux on x86-64, the guest instruction path needs translation from AArch64, plus host replacements for the macOS loader, threading and windowing, and a graphics backend in place of Metal. [NX2Navi’s architecture notes](https://github.com/tangerineturtle1/NX2navi/blob/main/docs/architecture.md) describe its x86-64 recompiler and Vulkan backend. Its ongoing development moved to [Triforce](https://git.triforceproject.com/triforce/source).

Upstream source retains its MIT license. Grid0+ code brought over from Inkypaint is covered by [GPL-3.0-or-later](LICENSE-INKYPAINT).
