# inkypaint!

> **This is a fork** of [LinkSol Network's Inkypaint](https://git.doughston.dev/LinkSol-Network/Inkypaint), for mods that bring
> code of their own, such as [InkypaintMP](https://github.com/anarqz/InkypaintMP), its online mod. It adds:
>
> - [native plugins](dm/pc/PLUGINS.md), on the branch `plugin-abi`, which we offer to the original project;
> - a Windows package (`scripts/package_windows_cli.py`) which the [Infinity Launcher](https://infinitymp.dev) and others can
>   set up and start (`recomplauncher.json`). Inkypaint's launcher is in it, and
>   [works on the library's folder and settings](src/launcher-qt/README.md#started-by-a-game-library).
>
> The game itself is their work, and so is the launcher app. There is no file of the game here or in a release.
> Problems with this fork belong [here](https://github.com/anarqz/Inkypaint/issues).

This is inkypaint, the Splatoon 3 pc port using static recompilation!

Featuring a modified NXNative as its runtime, the game is completely recompiled to run on your own machine!

Play on Windows,Linux,and macOS!(soon)

inkypaint requires a vulkan 1.1 compatible gpu. Though currently ull want a pretty recent one due to certain things in the latest build (will be fixed soon)

Grab a [release!](https://git.doughston.dev/LinkSol-Network/Inkypaint/releases)

(build instructions soon..)