# Native plugins (PC)

A mod can bring code of its own: a shared library that replaces or wraps functions of the game and of the runtime, or
provides online play. The API is two C headers in [`aot/plugin/nx`](aot/plugin/nx): `nx_plugin.h`, the same file that other
ports of Switch games use, and `nx_online.h`. A plugin links against nothing of the runtime and can be written in any
language that makes a C library. The game is not recompiled for it.

Windows and Linux only.

## Installing one

```text
<folder>/mods/<mod>/plugin/<any name>.dll     (.so on Linux)
<folder>/mods/<mod>/romfs/...                 (optional: the mod's files, as before)
<folder>/plugins.txt                          the mods that may run code, one name per line
<folder>/mod-settings/<mod>.ini               the mod's own settings, key=value
```

`<folder>/mods` is `DM_MODS_DIR`. A plugin is a program with the same rights as the player, so it never runs just because
it was unpacked into `mods/`. Its mod has to be on (not in `DM_MODS_OFF`) and named in `plugins.txt`, or in
`DM_PLUGINS=a,b` for one start of the game. `DM_NO_PLUGINS=1` starts without any. The log has a `[PC Plugins]` line for
each plugin, with the reason when it does not run.

A front end that manages mods should ask the player before it writes a name into `plugins.txt`, and take the name out when
the mod is removed.

Mods load in name order, and the libraries of one mod too. When two plugins override the same symbol, the later one has it.

## Writing one

The library exports `nx_plugin_init`, gets a table of functions and registers what it wants. Returning anything but 0
declines: nothing it registered is kept, and `*message` is shown to the player. The header describes every entry, and
[`aot/tests/plugin_probe.c`](aot/tests/plugin_probe.c) uses all of them.

What holds for this runtime:

- **`override_symbol`, `call_original` and `guest_symbol` know the SDK functions in `pc/linked/startup-overrides.tsv` and
  `startup-imports.tsv`** (about 700), and no other name: the linked game keeps no symbol table. The log says which name
  was not found. Fiber dispatch cannot be overridden.
- **`override_address`** works in `on_game_loaded` only. Later the game's threads read the table of overrides without a
  lock. It reaches calls through a pointer; the recompiler turns a direct call into a direct C++ call, so nothing can come
  between.
- **`on_module_loaded`** never runs: the game loads no dynamic modules.
- **`guest_base`** is not 0. Reach guest memory through `nx_guest_ptr`, and the stack pointer through `sp_get` and
  `sp_set`.
- **Unwinding.** The runtime ends a guest thread with a C++ exception. It never passes through a plugin: `call` and
  `call_original` hold it, `unwinding` is then not 0, and it goes on when the override returns.
- **At most 256 overrides** and 64 MiB of `guest_alloc`, for all plugins together.

## Online play from a plugin

`api->extension(api, "online", 1)` takes a provider that stands in for the console's account and network: the player and
their token, where each of the console's host names leads, the certificate authority behind them, and the friend list.
`extension(api, "delivery", 1)` takes the folder that the game's downloaded news come from. `nx_online.h` has the rules.

With a provider, the account on standard input and `DM_GRID0_SERVER`, `DM_GRID0_CA_FILE` and `DM_GRID0_FRIENDS` are not
used, and the start-up network check does not run. Without one, nothing changes: the default network stays what it is.

## Tests

`aot-plugin` runs the real loader on a made-up game with the probe plugin. It needs no game files:

```sh
cmake --build <build> --target inkypaint-aot-plugin-test
ctest --test-dir <build> -R aot-plugin --output-on-failure
```

## License

`nx_plugin.h` and `nx_online.h` are under the MIT license ([`aot/plugin/nx/LICENSE`](aot/plugin/nx/LICENSE)), so a plugin
can include them under any license. The loader is part of Inkypaint and under its license.
