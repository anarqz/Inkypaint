# Inkypaint PC bring-up

The Vulkan probe presents frames in a desktop window or renders to an offscreen
image for pixel tests. Both paths consume canonical nxnative NVN records and
use registered shader programs, Vulkan vertex buffers and direct draw calls.
Indexed replay supports 16-bit and 32-bit indices. The window path handles
resize and keeps one frame's work in flight. The offscreen tests compare
direct, indexed, indirect and indexed indirect output and can exercise a translated Splatoon 3 fragment
shader.

The replay entry point (in `vulkan/replay.h`) takes an in-process stream in
the format produced by `nvn_rec_linear`. The caller owns the render pass and
provides callbacks to resolve registered GPU buffers and bind the program's
pipeline and descriptors. The probe supplies its own records, shaders and
geometry. Live title submissions still need an NVN queue adapter, guest
memory-pool and render-target plumbing, broader shader resource binding, and
replay for the other opcodes.

## Vulkan build and test

Use a Clang C/C++ toolchain, CMake 3.24 or newer, Vulkan headers and loader,
`glslangValidator`, and a Vulkan 1.1 graphics driver. On Windows, the
recommended compiler configuration is ClangCL with the Windows SDK. On macOS,
the Vulkan path also works with MoltenVK. The window mode requires a GLFW
3.4 development package discoverable by CMake.

```sh
cmake -S dm/pc -B pc-build -DINKYPAINT_PC_WINDOW=ON
cmake --build pc-build --config Release --parallel 1
ctest --test-dir pc-build -C Release --output-on-failure
```

Run the built `inkypaint-vulkan-probe` with these arguments:

```sh
pc-build/inkypaint-vulkan-probe --window pc-build/probe.vert.spv pc-build/probe.frag.spv
```

Multi-config generators place the executable in `pc-build/Release`. Use
`-DINKYPAINT_PC_WINDOW_TEST=ON` to enable the automated presentation and resize
test on a machine with a desktop session. The default offscreen tests write
`frame.ppm` and `indexed.ppm` to the build directory.

### Windows x86-64 with MSYS2 CLANG64

For the full Windows build, including the game runner with debugger symbols
and the Qt launcher, see [build.md](../../build.md).

Open the **MSYS2 CLANG64** terminal and update it with `pacman -Syu`. If the
update closes the terminal, reopen it and repeat that command. Install the
toolchain and the Vulkan probe and AOT runtime dependencies:

```sh
pacman -S --needed mingw-w64-clang-x86_64-{clang,cmake,ninja,python,vulkan-headers,vulkan-loader,glslang,glfw}
```

From the checkout root, configure and test a native Release build:

```sh
export CC=clang CXX=clang++
cmake -S dm/pc -B ../pc-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DINKYPAINT_PC_AOT=ON -DINKYPAINT_AOT_FORCE_INLINE=ON \
  -DINKYPAINT_PC_WINDOW=ON -DINKYPAINT_PC_WINDOW_TEST=ON
cmake --build ../pc-build --parallel 6
ctest --test-dir ../pc-build --output-on-failure
```

Run these executables from CLANG64 so the toolchain DLLs are on `PATH`.
For a headless session, leave `INKYPAINT_PC_WINDOW_TEST` off. The test suite uses
synthetic inputs and exercises both the AOT runtime and Vulkan. To build
`inkypaint-aot-run.exe` for a title, use the decrypted ExeFS and the title build
command below with the same compiler environment. Game rendering also needs a
matching SPIR-V pack. Install `mingw-w64-clang-x86_64-python-lz4` for compressed
game data. The Windows shader translator and NSP extractor can be
built with the .NET 10 SDK using `dotnet publish -c Release -p:PublishAot=false`
on their respective projects, `dm/gfx/tools/dmsh_xlate` and `dm/tools/nx_extract`.
Pass the resulting `dmsh_xlate.exe` to the exporter's `--translator` option.

### Test with a Splatoon shader

Use the `shader/pkg/ps_lib.bin` from your prepared 11.3.0 build directory.
The exporter calls the existing `dmsh_xlate` tool for one shader. The bundled
translator is a macOS executable. The optional `--translator` argument
accepts a locally built equivalent.

```sh
python3 scripts/export_pc_probe_shader.py /path/to/shader/pkg/ps_lib.bin /path/to/splatoon-probe.spv
cmake -S dm/pc -B pc-build -DINKYPAINT_PROBE_FRAGMENT=/path/to/splatoon-probe.spv
cmake --build pc-build --config Release --parallel 1
ctest --test-dir pc-build -C Release --output-on-failure
```

The optional tests compare `splatoon.ppm` byte for byte with `frame.ppm`.
Keep the extracted inputs and translated shader in local build directories.

## AArch64 to x86-64

The ahead-of-time recompiler reads AArch64 module images, discovers functions
and generates C++ and an address-to-function table. The runtime can install
prelinked module images in a sparse guest address space and dispatch guest
calls and SVCs. Repeated indirect calls use a per-thread target cache. The
fixture covers guest memory and SVC dispatch, and the prelinker test covers
cross-module imports, weak symbols, and relative relocations. Use a C++20 x86-64 toolchain and
Python 3:

```sh
cmake -S dm/pc/aot -B pc-aot-build
cmake --build pc-aot-build --config Release --parallel 1
ctest --test-dir pc-aot-build -C Release --output-on-failure
```

On an Apple silicon Mac with Rosetta, configure the standalone fixture with
`-DCMAKE_OSX_ARCHITECTURES=x86_64`. An x86-64 PC build can enable the same
test alongside Vulkan with `-DINKYPAINT_PC_AOT=ON`.

To prepare a local title, use original unpacked ExeFS modules. Run the
following from the repository root, using scratch directories outside the
checkout:

```sh
python3 dm/pc/aot/tools/nso.py /path/to/ExeFS /path/to/module-images --no-elf
python3 dm/pc/aot/tools/link_images.py /path/to/module-images /path/to/linked-images
python3 dm/pc/aot/tools/funcs.py /path/to/module-images rtld
python3 dm/pc/aot/tools/lift.py /path/to/module-images rtld /path/to/generated
```

Preparation resolves static imports and applies supported ELF relocations once
before runtime. The optional `scan.py` command adds a Capstone instruction
census. Function discovery itself reads the image directly and does not
require Capstone.

Build the runner with `-DINKYPAINT_AOT_RUN_MODULE=rtld` and
`-DINKYPAINT_AOT_RUN_SOURCES=/path/to/generated`. Then use
`inkypaint-aot-run /path/to/linked-images MODULE+OFFSET` with up to eight
hexadecimal guest register arguments. The runner checks that the linked
image's build ID matches the translated module. For Splatoon 3 11.3.0's
`rtld` build tested here, the command below verifies the guest's actual
QueryMemory wrapper against the mapping for `main`:

```sh
pc-aot-build/inkypaint-aot-run /path/to/linked-images rtld+1fc8 --query-memory 8200000
```

List several compiled modules with, for example,
`"-DINKYPAINT_AOT_RUN_MODULE=rtld;main;sdk"`. Place their generated sources
in the same directory. The runner dispatches between the compiled modules
and maps any other dependencies as data. Generate diagnostic subsets into a fresh output directory with
`lift.py --only` or pass a larger list through `--only-file`. Add `--include-leaf-returns`
to include discovered single-instruction `RET x30` functions through one
shared host return function. Other indirect calls require translated targets.

The prelinker writes `startup.tsv` for titles with the SDK startup exports.
Use `--boot` to run the sequence from nxnative's macOS host. The runner
sets up the main guest stack and TLS, runs the SDK setup and arguments,
then calls each loaded module's `DT_INIT` before entering `nnMain`. It
installs the same startup overrides for the SDK service initializers,
time initialization, CPU boost mode, and the applet notification switches.
Pass the game's existing
nxnative `game.tsv` for its memory and program settings.

```sh
DM_ROMFS=/path/to/prepared/RomFS.img \
  pc-aot-build/inkypaint-aot-run /path/to/linked-images --boot /path/to/game.tsv
```

The x86-64 diagnostic build of Splatoon 3 11.3.0 completes the SDK
and application startup calls, runs both modules' `DT_INIT` routines,
and starts executing `nnMain`. It mounts Inkypaint's existing `DMROMFS1`
image and reads the title's heap configuration, language mask, address table
and ROM configuration from it. The PC RomFS
service supports read-only mounts, file lookup and aligned guest file
handles. `DM_FS=1` logs opens and reads during bring-up.

The PC runtime handles the service manager's TIPC and CMIF requests and
serves the master vibration setting through `set:sys`. Set
`DM_PC_IPC_TRACE=1` to log service names and command IDs. The graphics
handoff follows nxnative on macOS: the host records the graphics pool,
provides display and layer objects, and supplies the SDK with a readable
vsync event. The diagnostic event uses a 60 Hz monotonic timer, serviced on
demand without a worker thread. The prelinker writes
`startup-imports.tsv` for the SDK helper that attaches the event.

Splatoon 3 11.3.0 on x86-64 under Rosetta initializes the NVN device,
backing memory, descriptor pools, samplers, textures and queue. It acquires
its first window texture and initializes command and buffer objects. The PC
runtime compiles nxnative's NVN texture layout code directly and uses its
command record definitions. It also maps guest worker stacks, runs the
game's worker threads with separate TLS, and supplies the default local
account and idle HID state during SDK setup.

The game continues into engine initialization, starts its resource workers,
and reads the resource size table, boot pack and graphics libraries from
RomFS. Splatoon creates virtual NVN memory pools during effect setup. The
PC runtime maps their GPU address ranges onto the game's physical backing
at 4 KiB granularity. It registers texture and sampler descriptors by pool
and uses nxnative's block-linear routines for CPU texel transfers. Vertex
attributes, streams and raster state use the shared NVN command layouts.
Vulkan replay retains those records for pipeline selection. The vertex input
builder maps NVN formats, stream strides and instance divisors to Vulkan.
The x86-64 run gets past effect initialization into the game’s logic and
physics configuration files.

## Vulkan NVN execution engine and 60 fps pipeline

`dm/pc/vulkan/engine.cpp` implements `pc_aot::NvnGpuBackend` to connect the
AOT NVN guest runtime directly to Vulkan 1.1+ on Windows, Linux, and macOS
(MoltenVK):

- **Full NVN guest surface**: `nvnProgram*` (exact nxnative SHA-256 shader keys
  and Maxwell/NVN2 stage detection), `nvnEvent*`, full `nvnCommandBuffer*`
  recording (render targets, clears, viewports/scissors, dynamic state,
  UBO/SSBO/texture/sampler/image bindings, instanced/indirect/multi-draws,
  compute dispatch, buffer/texture copies, barriers, counters), and
  `nvnQueueSubmitCommands` / `FenceSync` / `SyncWait` / `PresentTexture`.
- **3-frames-in-flight ring**: Per-frame command pools, fences, resettable
  descriptor pools, and 16 MiB staging upload rings allow AOT CPU execution to
  overlap with GPU rendering without per-frame `vkQueueWaitIdle` stalls.
- **Persistent caching**: Cached `VkImage`/`VkImageView`, cross-submission
  `VkSampler` cache, hashed `VkRenderPass`/`VkFramebuffer`/`VkPipeline` caches,
  per-frame hashed descriptor-set reuse, and on-disk `VkPipelineCache`
  persistence (guarded against device-lost writes).
- **Automatic SPIR-V + `.res.json` reflection & batch export**: `shader_lib.cpp`
  reflects descriptor bindings directly from SPIR-V bytecode and annotates them
  with `dmsh_xlate`'s `<key>.res.json` + `<key>.c1` metadata to bind `c[0]`
  (SSBO tables), `c[1]` (shader constants), `c[2]` (handle tables), game UBOs,
  and bindless UBO handles/SSBOs. Batch-export a title's `shader/pkg/*_lib.bin`
  into a PC SPIR-V directory with:

```sh
python3 scripts/export_pc_shader_pack.py /path/to/shader/pkg /path/to/pc-spv
```

- **ASTC hardware & desktop software decode**: `astc.cpp` uses native hardware
  ASTC on GPUs with `textureCompressionASTC_LDR` (Apple Silicon, Intel, ARM)
  and transparently decodes 2D LDR ASTC textures to RGBA8 once on upload for
  desktop GPUs without hardware ASTC (NVIDIA GTX 1080/RTX, AMD RDNA).
- **Audio & x86-64 AOT performance**: `audio_service.cpp` + `audio_sink.cpp`
  implement `nn::audio` (`AudioOut`, 48 kHz PCM16 stereo + 5.1 downmix ring
  buffer, real-time buffer pacing, and native low-latency speaker output via
  CoreAudio `AudioToolbox` on macOS and event-driven WASAPI on Windows, with
  WinMM as a fallback. Set `DM_PC_AUDIO_TRACE=1` to log Windows queue and underrun
  counts or `DM_PC_NO_AUDIO=1` for silent/headless runs). `neon.h` accelerates hot NEON
  operations (`vdup`, `vuzp1/2`, `vzip1/2`, `vtbl`, `clz`) with x86-64
  SSE2/SSSE3/SSE4.1 intrinsics, paired with an 8192-entry indirect call cache
  and `-DINKYPAINT_AOT_FORCE_INLINE=ON`. Automate a full PC build with:

```sh
python3 dm/pc/aot/tools/build_pc_title.py /path/to/ExeFS /path/to/pc-work \
  --modules rtld,main,sdk --window
```

Configure `inkypaint-aot-run` at runtime with `DM_PC_SHADER_DIR` (exported
`.spv`/`.res.json`/`.c1` directory), `DM_PC_PIPELINE_CACHE` (persistent cache
file), `DM_PC_WINDOW=1` (GLFW window + keyboard/gamepad Pro Controller HID
input), `DM_PC_FPS=60` (lock-step frame pacer), and `DM_PC_NO_AUDIO=1` (mute).
Re-export existing shader packs with `--force` after updating the translator
to pick up the Maxwell indirect branch, unformatted storage image, and NVN
point-size fixes.

### Prepare and play Splatoon 3 on Windows

With the prepared Splatoon 3 11.3.0 work directory and Windows shader translator,
run these from the checkout root in Command Prompt:

```bat
call scripts\prepare-splatoon3.cmd "D:\Games\Splatoon 3\0100C2500FC20000-work" "D:\Tools\dmsh_xlate.exe"
call scripts\play-splatoon3.cmd "D:\Games\Splatoon 3\0100C2500FC20000-work"
```

The scripts use the default MSYS2 CLANG64 install when present. Add your
toolchain's bin directory to `PATH` first for a custom install. Preparation
rebuilds the configured `pc\build` runner, exports `pc-spv-light`, and prewarms
`pc\vk-pipeline-win.cache`. Play uses the same pack and cache and keeps its save
under `pc-save` by default.

The [play script](../../scripts/play-splatoon3.cmd) adds the installed 64-bit
RTSS Vulkan manifest to `VK_ADD_IMPLICIT_LAYER_PATH` for the game process.
For a custom RTSS install, add the full path to `RTSSVkLayer64.json` to that
variable. Point RTSS application profiles at `inkypaint-aot-run.exe`.
Set `DM_PC_RTSS=0` to skip the launcher's manifest lookup.

### Mods with code of their own

A mod can bring a native plugin that replaces functions of the game and of the runtime, or provides online play.
[PLUGINS.md](PLUGINS.md) has the API, how a player allows one, and how to write one.

### OpenSSL development files on Linux

The PC build uses the system OpenSSL headers and libraries. If a Fedora
x86-64 build reports a missing `openssl/configuration-x86_64.h`, install
`openssl-devel.x86_64` with `sudo dnf install openssl-devel.x86_64`. If that
package is installed and its header is missing, repair it with
`sudo dnf reinstall openssl-devel.x86_64`. CMake checks the selected headers
and libraries before compiling the runtime.

### Rebuilding the runtime from an updated package

The title build fingerprints the bundled host sources and includes the digest
in the CMake compile commands for the PC runtime, renderer, and runner. Ninja
rebuilds those objects together when the package contents change, even if a ZIP
extraction preserved timestamps older than the previous build. The lifted
game objects retain their own incremental build rules.

### Prepare the Vulkan pipeline cache during a PC build

When the x86-64 runner, linked directory, and RomFS are ready, pass them to the shader exporter to also prewarm Vulkan pipelines on the build machine's GPU.

```sh
python3 scripts/export_pc_shader_pack.py /path/to/shader/pkg /path/to/pc-spv \
  --prewarm-runner /path/to/inkypaint-aot-run --prewarm-linked /path/to/linked \
  --prewarm-romfs /path/to/RomFS.img --prewarm-profile /path/to/game.tsv
```

The preparation boot runs headless with a temporary save and stops after 2,300 presents by default. Use `--prewarm-frames` to cover more of a title's opening. The cache is reused when the build inputs and Vulkan device cache ID still match. `--pipeline-cache` and `DM_PC_PIPELINE_CACHE` can point preparation and play at the same custom file. Both default to `vk-pipeline.cache` inside the SPIR-V directory. New pipeline states seen in play are added periodically and on exit. Frame logs include driver cache hits and time spent creating pipelines.

Async pipeline compilation defaults to enabled. On a driver with pipeline
creation cache control, the renderer tries the driver cache before starting
a worker. After the first two presents, a draw to a target at least 480×270
with no pitch-linear color attachments can skip while a cache miss compiles.
Startup, smaller targets, and pitch-linear passes wait for the pipeline.
Set `DM_PC_ASYNC_SKIP=0` to wait for every draw while keeping worker
compilation, or `DM_PC_ASYNC_PIPELINES=0` for synchronous compilation.
Frame logs report driver cache hits, worker jobs, and time spent waiting.

On a GPU with fast graphics pipeline linking, NVN pipelines can share
compiled shader stages and other library parts. Unused vertex inputs and
streams are left out of the key. Set `DM_PC_NO_PIPELINE_LIBRARIES=1` to
compare against full-pipeline compilation.

Linux PipeWire/PulseAudio speaker output and live Windows/Linux 60 fps gameplay
benchmarks against a full Splatoon 3 lift remain to be verified.

The runner translates a subset of the title for bring-up. It reports the
target and caller when it encounters an untranslated indirect call.
`QueryMemory` reports initial module mappings at module granularity.

## Attribution

The Vulkan texture and vertex formats and primitive mapping, the AArch64 lifter,
NSO tooling, and CPU and NEON helpers are adapted from kart-recomp v0.2.1
commit `4cb02196f4f40463699911f2bc2d095b7974fbd6`. They retain the upstream
GPL-3.0-or-later license. Linked targets containing that code are distributed
under its terms. [Vulkan sources](https://github.com/MIXIDtheSilly/kart-recomp/tree/4cb02196f4f40463699911f2bc2d095b7974fbd6/host/nvn/vk) ·
[Recompiler sources](https://github.com/MIXIDtheSilly/kart-recomp/tree/4cb02196f4f40463699911f2bc2d095b7974fbd6/tools) ·
[GPL license](../../LICENSE-INKYPAINT).
