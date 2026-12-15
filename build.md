# Building Inkypaint on Windows

Use **MSYS2 CLANG64** for the x86-64 build. All the commands below are for that terminal. If you're here to chase a game crash and already have a prepared game folder, you can go straight to the build with symbols after installing the tools.

## Install the tools

Install [MSYS2](https://www.msys2.org/), open **MSYS2 CLANG64**, and run `pacman -Syu`. If the update asks you to close the terminal, reopen CLANG64 and run it again.

```sh
pacman -S --needed git mingw-w64-clang-x86_64-{clang,lld,cmake,ninja,python,python-lz4,openssl,vulkan-headers,vulkan-loader,glslang,glfw,gdb}
command -v clang++ cmake ninja python gdb
```

Those tools should come from `/clang64/bin`. You'll also need your GPU's Windows driver. Keep the terminal open when building and running so the CLANG64 DLLs stay on `PATH`.

```sh
git clone --branch nxnative https://git.doughston.dev/LinkSol-Network/Inkypaint.git
cd Inkypaint
```

## Prepare Splatoon 3

If you've already done this in the Qt launcher, set `WORK` to the folder that contains `extract`, `pc` and `pc-spv-light`. The build with symbols reuses those files.

```sh
WORK=/d/Games/Splatoon3/0100C2500FC20000-work
```

For a fresh build, use your base dump, matching 11.3.0 update and keys. The tester ZIP has `nx_extract.exe` and `dmsh_xlate.exe` in its `tools` folder. You can also build that folder with the packaging command below. Leave it together so the tools can find their bundled runtime.

```sh
TOOLS=/d/Tools/Inkypaint-win64/tools
python scripts/prepare_pc_title.py --work-dir "$WORK" \
  --base /d/Games/Splatoon3/base.nsp --update /d/Games/Splatoon3/update-11.3.0.nsp \
  --keys /d/Games/Splatoon3/prod.keys \
  --nx-extract "$TOOLS/nx_extract.exe" --dmsh-xlate "$TOOLS/dmsh_xlate.exe" --jobs 6
```

This extracts the game, builds the Release runner, translates the shaders and warms the Vulkan pipeline cache. If the driver crashes during startup, add `--skip-prewarm` so you can finish preparing the game and do the first boot under the debugger. If your files are already decrypted, use `--decrypted /d/path/to/dump` in place of the base, update and keys options. That folder should have `ExeFS` and `RomFS.img`.

For a normal run, press **Play** in the launcher or run this from the checkout.

```sh
cmd.exe //c scripts\\play-splatoon3.cmd "$(cygpath -aw "$WORK")"
```

## Build the game runner with symbols

Keep this one in its own build folder so clicking **Recompile** in the launcher doesn't replace it. Use `RelWithDebInfo` for the first repro so the game still runs with optimizations. You'll need the generated C++ from the prepare step in `pc/generated`.

```sh
DEBUG_BUILD="$WORK/pc/build-symbols"
cmake -S dm/pc -B "$DEBUG_BUILD" -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DINKYPAINT_PC_AOT=ON -DINKYPAINT_PC_WINDOW=ON \
  -DINKYPAINT_AOT_FORCE_INLINE=ON \
  '-DINKYPAINT_AOT_RUN_MODULE=rtld;main;sdk' \
  "-DINKYPAINT_AOT_RUN_SOURCES=$(cygpath -am "$WORK/pc/generated")"
cmake --build "$DEBUG_BUILD" --target inkypaint-aot-run --parallel 6
```

The EXE is in `pc/build-symbols/aot/inkypaint-aot-run.exe`. The symbols are in the EXE, and GDB can read them directly. The first build compiles all the lifted game code again, so give it some time. After editing the runtime, run the last command again to rebuild.

## Reproduce the crash in GDB

For the startup crash, launch the runner in GDB so it can catch what happens from the start. These commands make a copy of your save and pipeline cache to keep the repro close to your launcher run. Use a new `REPRO` directory if you want another clean copy.

```sh
REPRO="$WORK/amd-repro"
if [ ! -d "$REPRO" ]; then
  mkdir -p "$REPRO/save"
  if [ -d "$WORK/pc-save" ]; then cp -a "$WORK/pc-save/." "$REPRO/save/"; fi
  if [ -f "$WORK/pc/vk-pipeline-win.cache" ]; then
    cp "$WORK/pc/vk-pipeline-win.cache" "$REPRO/vk-pipeline-win.cache"
  fi
fi

GAME_WIN=$(cygpath -am "$WORK")
REPRO_WIN=$(cygpath -am "$REPRO")
RUNNER="$DEBUG_BUILD/aot/inkypaint-aot-run.exe"
export DM_ROMFS="$GAME_WIN/extract/RomFS.img"
export DM_PC_SHADER_DIR="$GAME_WIN/pc-spv-light"
export DM_PC_PIPELINE_CACHE="$REPRO_WIN/vk-pipeline-win.cache"
export DM_SAVE="$REPRO_WIN/save"
export DM_PC_WINDOW=1 DM_PC_FPS=60 DM_PC_ASYNC_PIPELINES=1

cd "$WORK"
gdb --args "$RUNNER" "$GAME_WIN/pc/linked" --boot \
  "$GAME_WIN/profile/0100C2500FC20000/game.tsv"
```

At the GDB prompt, set a breakpoint where we report device loss.

```gdb
set pagination off
set logging file amd-gdb.txt
set logging enabled on
break nvk::VulkanNvnEngine::log_device_fault
run
```

If you need to attach after boot, launch the same symbol build by running the same EXE and arguments without `gdb --args`. Get the Windows PID for `inkypaint-aot-run.exe` from Task Manager's **Details** tab, then open another CLANG64 terminal and run `gdb "D:/path/to/inkypaint-aot-run.exe" -p 1234` with the actual path and PID. Use the same logging and breakpoint commands and enter `continue` after attaching.

When it stops, get the stacks before you continue. If the window hangs while the process is still alive, press Ctrl+C in GDB to stop it and grab the same output.

```gdb
bt full
thread apply all bt
info sharedlibrary
set logging enabled off
```

If Windows resets the driver before the breakpoint hits, send the runner's console output and any display driver event at that time. If you get a stack, send `amd-gdb.txt` too, along with the commit from `git rev-parse --short HEAD`, AMD driver version, and where it crashed. The last few `[PC Vulkan] memory` lines are worth keeping in the log.

The RX 5700 XT startup crash hit while the replay thread was recording a depth/stencil clear. The updated AMD Windows runner logs `depth_load_clear=1` at startup. Leave its defaults on for the first run. If you're testing host imports and mirrors with `DM_PC_AMD_FULL=1`, set `DM_PC_DEPTH_LOAD_CLEAR=1` too so both runs use the same clear path.

For a repeat device loss, use the submit number from the `DEVICE LOST` line. In CLANG64, run `export DM_PC_PASSDUMP_SUBMIT=231` before starting the runner to log that submit's render targets, draws and copies. Swap in the new number if the crash moves.

### Isolate the OBS Vulkan hook

If the AMD crash stack includes `graphics-hook64.dll`, close Inkypaint and open PowerShell in the folder with `inkypaint.exe`. Start the same build with OBS Vulkan capture disabled for this launch.

```powershell
$env:DISABLE_VULKAN_OBS_CAPTURE = '1'
$env:VK_LOADER_DEBUG = 'layer,warn'
.\inkypaint.exe
```

Hit **Play** and send the game log. The loader diagnostics show whether it loaded `VK_LAYER_OBS_HOOK`. Use the same save and settings so we can compare the two runs. [OBS Vulkan layer manifest](https://github.com/obsproject/obs-studio/blob/master/plugins/win-capture/graphics-hook/obs-vulkan64.json)

## Build the Qt launcher

You can skip this if you're debugging the game runner. If you need the launcher too, use the Qt packages from the same CLANG64 shell.

```sh
pacman -S --needed mingw-w64-clang-x86_64-{qt6-base,qt6-declarative,qt6-shadertools,qt6-translations,llvm-tools,sdl3,zstd}
cmake -S src/launcher-qt -B ../launcher-qt-build -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build ../launcher-qt-build --parallel 6
ctest --test-dir ../launcher-qt-build --output-on-failure
```

To make a standalone launcher folder, install the [.NET 10 SDK](https://dotnet.microsoft.com/download/dotnet/10.0) on the build machine. Publish the two managed helpers and package them with the Windows runtime, Qt plugins, and the compiler toolchain.

```sh
dotnet publish dm/tools/nx_extract/nx_extract.csproj -c Release --self-contained false \
  -p:PublishAot=false -p:UseAppHost=false -o ../nxnative-scratch/nx-extract
dotnet publish dm/gfx/tools/dmsh_xlate/dmsh_xlate.csproj -c Release --self-contained false \
  -p:PublishAot=false -p:UseAppHost=false -o ../nxnative-scratch/dmsh-xlate
python scripts/package_windows_launcher.py \
  --launcher-exe ../launcher-qt-build/inkypaint.exe \
  --out-dir release/Inkypaint-win64 --clang64 "$(cygpath -am /clang64)" \
  --dotnet "C:/Program Files/dotnet/dotnet.exe"
```

Use a fresh output folder for each release. Pass `--paintball-zip` with the Project Paintball archive to include the display font in the app bundle. On Linux, `--wine` runs the Windows deployment tools from a prepared CLANG64 prefix. Pass `--dotnet` the extracted win-x64 .NET runtime and set `WINEPREFIX` to an isolated prefix.

Zip the entire output folder. Players can extract it and run `inkypaint.exe` with their current Vulkan-capable graphics driver. The archive includes the compiler, Python, and .NET runtime.
