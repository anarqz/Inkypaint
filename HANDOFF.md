# Inkypaint nxnative Windows handoff

Updated November 27, 2026.

The Windows x86-64 AOT runner has booted Splatoon 3 11.3.0 (title ID
`0100C2500FC20000`) and reaches character creation and tutorial gameplay. It runs the
game through the nxnative Horizon and NVN runtime with a Vulkan renderer. The goal
is to replace ScarletNX in Inkypaint once rendering, frame pacing, and audio hold
up in gameplay. The current test GPU is an Intel Arc A750.

## Qt launcher and GRID0 boot

The Qt launcher now starts the Windows runner with GRID0+ account and network
configuration. The November 27 launcher logs show account setup, a successful
Vulkan pipeline-cache load, and at least ten presents before the process exits.
Windows recorded both recent crashes at RVA `0x2248d2bb`, which resolves to
`sdk+0x143a50` (`SwitchToFiber`). See [AOT fiber switches preserve the native
continuation](docs/reference/threads.md#aot-fiber-switches-preserve-the-native-continuation).
The follow-up launch at 21:30 reached the fiber override and stopped when a
worker resumed another worker's suspended fiber. The runtime now shares those
continuations across workers, and the next launcher run reached gameplay.

That run confirms GRID0+ account setup in the log,
and the prepared work folder contains BCAT deliveries for all four regions.
The launcher now records the refresh result, and the runner logs guest network
availability, BCAT region completion, and game requests for cached files. The
in-game news remains unverified. Windows now reads the immutable RomFS image
without holding the filesystem lock across each asset read.

## Workspace

| Item | Location |
| --- | --- |
| Source worktree | `nxnative` |
| Windows work | `codex/nxnative-windows` based on `c794aee35` for `origin/nxnative` |
| Local tools and diagnostic logs | `nxnative-scratch` beside the worktree |
| Prepared game files | `0100C2500FC20000-work` beside the local game dump |

Use separate saves and caches for diagnostic runs. The player's save is under
`pc-save` in the prepared game directory.

## Build and run

Use MSYS2 CLANG64. For a fresh environment, the
[Windows build notes](dm/pc/README.md#windows-x86-64-with-msys2-clang64) list the
Clang, CMake, Ninja, Python, Vulkan, glslang, GLFW, and Python LZ4 packages. They
also cover the .NET 10 tools used for extraction and shader translation.

From Command Prompt at the checkout root, prepare and launch the existing build:

```bat
set "GAME_WORK=D:\Games\Splatoon 3\0100C2500FC20000-work"
call scripts\prepare-splatoon3.cmd "%GAME_WORK%" "D:\Tools\dmsh_xlate.exe"
call scripts\play-splatoon3.cmd "%GAME_WORK%"
```

The launcher uses `pc\linked`, `extract\RomFS.img`, and
`profile\0100C2500FC20000\game.tsv` from the game directory. It loads the
`pc-spv-light` shader pack and opens a window with a 60 fps target. For a fresh
ExeFS build, use [build_pc_title.py](dm/pc/aot/tools/build_pc_title.py) with
`--modules rtld,main,sdk --window`.

The prepare script rebuilds the runner, exports the SPIR-V pack, and prewarms
Vulkan with a 2,300-frame headless boot on the local GPU. Use
[export_pc_shader_pack.py](scripts/export_pc_shader_pack.py) directly when shader
translation changes require `--force` or when adjusting `--prewarm-frames`. The
scripts share `pc\vk-pipeline-win.cache`. Gameplay adds new pipeline states.

## Current changes

| Area | Implementation and evidence |
| --- | --- |
| UI and lighting | Font text and the controller graphic render in the later tutorial screenshots. ASTC decoding handles the compressed UI textures on this GPU. The ambient lighting fix supplies NVN point size and writes the pitch-linear irradiance target back to guest memory before fence completion. Recheck the character shadows on the current runner against the original style-selection reference if they look wrong. |
| Shader hitches and frame pacing | Async compilation is enabled by default. Replay tries the driver cache before queuing work. The current implementation can skip draws on a cache miss in large scene passes while the pipeline compiles. It waits for startup, small, and pitch-linear passes. Graphics pipeline libraries, vertex input key pruning, Windows frame pacing, and per-swapchain-image present semaphores are in place. Large shaders and new states can still hitch on first use. |
| Audio | Event-driven WASAPI paces shared-mode playback from endpoint padding. WinMM is the fallback. The diagnostic run drained 48 kHz PCM with roughly 10–15 ms in the software queue and zero underruns. Audible crackle and sync still need a gameplay check with the current build. |
| Wall and floor rendering | Draws that sample and write the same 2D color or depth attachment now sample a snapshot. Vulkan replay reuses it until an NVN barrier or submission. Texture bindings without translator metadata also use the original guest slot after Vulkan binding remapping. The GPU regression test checks that a barrier refreshes the sampled pixels. The player confirmed that decals now render. The tutorial trace also showed particle vertex shaders sampling active depth while the pass could still write it back. The current runner uses read-only depth without an attachment store where the driver supports that operation, with snapshots on the fallback path. Black particles and object flicker still need a gameplay check. |
| RivaTuner | The launcher adds the installed `RTSSVkLayer64.json` directly to `VK_ADD_IMPLICIT_LAYER_PATH`. Pointing the loader at the whole RTSS Vulkan directory selected the 32-bit manifest. A windowed Vulkan test loaded the 64-bit layer at instance and device creation. Actual overlay visibility in Splatoon 3 remains unverified. If an RTSS profile is needed, use `inkypaint-aot-run.exe`. Set `DM_PC_RTSS=0` to skip the launcher's manifest lookup. |

## Verification and next gameplay pass

- The current Release runner built successfully. All 15 Windows PC CTests and
  all six documentation checks passed. Re-run CTest from the scratch directory
  with `ctest --test-dir pc-build --output-on-failure`.
- An isolated warm-cache boot completed 2,300 presents with 517 of 517
  pipeline cache hits. The scratch evidence is in `decal-final-prewarm.log`.
  `rtss-window-probe.log` records the 64-bit layer load, and
  `splatoon-audio-wasapi-rate.log` records the audio counters.
- The player is handling hands-on gameplay checks. The most useful reproduction
  is the tutorial prompt “Looks like your buddy found something. Jump down and
  check it out!” Look toward the corrugated walls and the floor by the walkway
  to confirm the decals stay visible. Check the later swim-form prompt for black particles and objects that flash black.
- Compare first and second visits to the same scene. The frame log reports
  `frame_ms`, `gpu_ms`, `rec_ms`, `async_jobs`, `async_wait_ms`, and
  `feedback_copies`. Enable `DM_PC_AUDIO_TRACE=1` when checking crackle or
  desync. Keep the warm cache for the everyday playback check.

Start graphics follow-up in [engine.cpp](dm/pc/vulkan/engine.cpp) and
[replay.c](dm/pc/vulkan/replay.c). The
[rendering reference](docs/reference/rendering.md) covers the feedback,
irradiance, and pipeline fixes. The [audio reference](docs/reference/audio.md)
records the Windows playback diagnosis.

## Earlier bring-up notes

<details>
<summary>Original architecture, macOS build commands, and baseline test results</summary>

This section records the earlier PC bring-up. The Windows worktree, build, and gameplay status are above.

# Inkypaint (`nxnative` branch) — PC x86-64 & Vulkan Bring-Up Handoff

## 1. Mission & Performance Target

- **Project**: Inkypaint — native Splatoon 3 (base + 11.3.0 update, Title ID `0100C2500FC20000`, SDK 20.5.22, NVN) port to PC (Windows, Linux, macOS), forked from [seedds/nxnative](https://github.com/seedds/nxnative).
- **Target**: **60 fps locked** native gameplay on x86-64 + Vulkan, benchmarked against [kart-recomp](https://github.com/MIXIDtheSilly/kart-recomp) (60 fps locked on a GTX 1080) and informed by [NX2navi](https://github.com/tangerineturtle1/NX2navi) (static AArch64→x86-64 AOT recompilation + custom Vulkan renderer).
- **Licensing**: Upstream `nxnative` code is MIT; Grid0+ / launcher / `kart-recomp`-adapted PC recompiler & Vulkan code is `GPL-3.0-or-later` (`LICENSE-INKYPAINT`).

---

## 2. Git & Workspace State

- **Current branch**: `nxnative`
- **Remotes**:
  - `origin`: `https://git.doughston.dev/GRID0-net/Inkypaint.git` (fetch + push)
  - `upstream`: `https://github.com/seedds/nxnative.git` (fetch only; push `DISABLED`)
- **Pushed baseline commit**: `6403a817` (`HEAD -> nxnative, origin/nxnative`) — branched off `upstream/main` (`130ef293`), containing the Mac Splatoon 3 / Grid0+ bring-up, SwiftUI launcher (`src/launcher`), and initial PC Vulkan probe + AOT bootstrap.
  - Note: pushing the full `nxnative` history over HTTPS hit HTTP 413 (337 MiB pack); SSH (`git@git.doughston.dev:GRID0-net/Inkypaint.git`) or chunked pushes work cleanly. Subsequent commits are tiny (KB–MB).
- **Uncommitted changes on top of `6403a817`**: All work documented in Sections 3–5 below is currently uncommitted in the working tree on `nxnative`, ready to be reviewed, committed, and pushed.
- **Ignored local artifacts**: `/Inkypaint-nxnative-launcher.app/` (4.1 MB built bundle with local `/Users/...` paths in `Info.plist`), `/.venv/`, and `/src/launcher/.build/` are in `.gitignore`. Keep extracted game dumps, linked images, generated AOT C++, and exported `.spv` packs outside this checkout.

---

## 3. Architecture & File Map

### A. Mac / Grid0+ / Launcher Baseline (already in `6403a817`)
- [INKYPAINT.md](INKYPAINT.md): Mac build, Grid0+ IPS patching (`dm/tools/grid0_ips.py`), Grid0+ TLS pinned to SwitchNet CA (`dm/host/hle_grid0_tls.c`, `dm/host/grid0_ca.h`), `nn::bcat` (`dm/host/hle_bcat.c`), SwiftUI launcher (`src/launcher/`, art in `dist/launcher/`, packaged via `scripts/package_inkypaint_launcher.sh`).

### B. PC AArch64 → x86-64 AOT Recompiler & Runtime (`dm/pc/aot/`)

| Area | Files | What's Implemented |
|---|---|---|
| **Offline AOT Tooling** | `tools/nso.py`, `tools/link_images.py`, `tools/funcs.py`, `tools/lift.py`, `tools/a64.py`, `tools/neon.py`, `tools/bootstrap_overrides.py`, `tools/build_pc_title.py` | Unpacks ExeFS NSOs, resolves static cross-module imports/relocations, discovers functions, lifts AArch64+NEON to C++20, writes `startup.tsv` / `startup-overrides.tsv` / `startup-imports.tsv`. `build_pc_title.py` automates extract → link → lift → Release CMake build with `RT_FORCE_INLINE`. |
| **CPU & Fastmem Runtime** | `runtime/cpu.h`, `runtime/neon.h`, `runtime/guest_arena.cpp`, `runtime/guest_runtime.cpp` | 512 GiB sparse guest arena (`g_membase`), 8192-entry thread-local indirect-call cache with `[[likely]]` hints, LSE atomics, IEEE CRC32, and x86-64 SSE2/SSSE3/SSE4.1 NEON fast paths (`vdup`, `vuzp1/2`, `vzip1/2`, `vtbl`, `clz_l`; `-mcx16 -mssse3 -msse4.1 -mpopcnt`). |
| **Horizon OS Services** | `runtime/horizon_boot.*`, `runtime/horizon_ipc.*`, `runtime/horizon_threads.*`, `runtime/romfs_service.*`, `runtime/account_local.cpp`, `runtime/hid_boot.cpp`, `runtime/startup.*` | SVCs (`SetHeapSize`, `SetMemoryPermission/Attribute`, `Map/UnmapMemory`, `QueryMemory`, `TransferMemory`, `WaitSynchronization`, `SendSyncRequest*`, `GetInfo`, thread SVCs), TIPC/CMIF IPC (`sm:`, `set:sys`), worker threads with per-thread TLS, `DMROMFS1` RomFS mounts/reads, local account, VI display/layer/window/60 Hz vsync event, and live HID polling via `NvnGpuBackend::poll_input`. |
| **Audio Service & Sink** | `runtime/audio_service.{h,cpp}`, `runtime/audio_sink.{h,cpp}` | `nn::audio` HLE (`AudioOut`, `AudioDevice`, `AudioIn` stubs), 48 kHz stereo PCM16 + 5.1→2.0 Q15 downmix ring buffer, exact 48 kHz buffer-release pacing, and native 3×512-frame (~10.7 ms) speaker output via CoreAudio `AudioToolbox` (macOS) and WinMM `waveOut` (Windows); mute via `DM_PC_NO_AUDIO=1`. |
| **Complete NVN Guest Layer** | `runtime/nvn_backend.h`, `runtime/nvn_boot.cpp`, `runtime/nvn_buffer.cpp`, `runtime/nvn_command.cpp`, `runtime/nvn_event.cpp`, `runtime/nvn_pipeline.cpp`, `runtime/nvn_program.{h,cpp}`, `runtime/nvn_queue.cpp`, `runtime/nvn_sampler.*`, `runtime/nvn_texels.cpp`, `runtime/nvn_texture.*`, `runtime/nvn_vertex.cpp`, `runtime/nvn_virtual_memory.*`, `runtime/nvn_window.cpp` | Device, physical + 4 KiB virtual pools (with flush/invalidate notifications), buffers, textures (shared `nvn_tex.c` + `nvn_deswizzle.c`), samplers, descriptor pools, events, programs (portable SHA-256 shader keys matching `hle_nvn.c`/`shader_split.py` 1:1 + Maxwell/NVN2 stage detection), 100+ command buffer recording ops + `nvn_linearize_command_handles`, `nvnQueueSubmitCommands`/`Flush`/`Finish`/`FenceSync`/`WaitSync`/`PresentTexture`, `nvnSyncWait`, and `NVNwindow` acquire/present. |
| **Runner Entrypoint** | `runtime/run_module.cpp` | Boots multi-module lifted titles (`--boot game.tsv`), wires `VulkanNvnEngine` (when compiled with `INKYPAINT_AOT_VULKAN`) and `AudioSink`. |

### C. PC Vulkan 1.1+ NVN Execution Engine (`dm/pc/vulkan/`)

| File | Responsibility |
|---|---|
| `vulkan/replay.{h,c}` | Canonical `nvn_obj.h` command-stream dispatcher (C11, zero per-record allocation) supporting render targets, clears, viewports, scissors, depth range/clamp, stencil, polygon offset, blend color, alpha ref, line width, prim restart, UBO/SSBO/texture/sampler/image binds, `UpdateUniformBuffer`, B2B/B2T/T2B/T2T/Downsample copies, `ClearBuffer`/`ClearTexture`, direct/indexed/instanced/indirect/multi-draws, `DispatchCompute`, barriers, events, counters, syncs. |
| `vulkan/format.{h,cpp}`, `vulkan/topology.{h,cpp}`, `vulkan/vertex_input.{h,cpp}` | NVN → Vulkan texture formats, primitive topologies, and vertex input / instance divisor builders (adapted from `kart-recomp`). |
| `vulkan/pipeline_state.{h,cpp}` | Full NVN fixed-function state (`blend_st`, `color_st`, `chmask_st`, `ms_st`, `poly_st`, `ds_st`) → `VkGraphicsPipelineCreateInfo` + `PipelineKey` hashing. Viewport, scissor, blend constants, depth bias, stencil masks/ref, and line width are dynamic to minimize pipeline permutations. |
| `vulkan/sampler.{h,cpp}` | Persistent cross-submission `VkSampler` cache keyed by `pc_aot::SamplerState`. |
| `vulkan/shader_lib.{h,cpp}` | Zero-dependency SPIR-V bytecode descriptor reflection + `dmsh_xlate` `<key>.res.json` / `<key>.c1` loader (`c[0]`, `c[1]`, `c[2]`, game UBOs, SSBOs, combined/separate/bindless textures & images) + cached `VkDescriptorSetLayout`/`VkPipelineLayout` + persistent on-disk `VkPipelineCache` (skipped on `VK_ERROR_DEVICE_LOST`, matching `kart-recomp`). |
| `vulkan/astc.{h,cpp}` | Maps all 28 NVN ASTC formats (`0x79..0x94`) to native `VK_FORMAT_ASTC_*` when `textureCompressionASTC_LDR` is supported (Apple Silicon, Intel, ARM), and transparently decodes 2D LDR ASTC blocks to RGBA8 once on upload for desktop GPUs without hardware ASTC (NVIDIA GTX 1080/RTX, AMD RDNA). |
| `vulkan/engine.{h,cpp}` | `VulkanNvnEngine : public pc_aot::NvnGpuBackend`. 3-frames-in-flight ring (command pool, command buffer, fence, resettable descriptor pool, 16 MiB staging upload ring — no per-frame `vkQueueWaitIdle`), persistent-mapped `VkBuffer` pool backing with $O(\log N)$ lookup, cached `VkImage`/`VkImageView`/`VkRenderPass`/`VkFramebuffer`/`VkPipeline`, lazy render-pass management, per-frame hashed descriptor-set reuse, GLFW `MAILBOX`/`FIFO` swapchain + keyboard/gamepad Pro Controller polling, offscreen readback, and 60 Hz lock-step frame pacer. |
| `scripts/export_pc_shader_pack.py` | Multi-process batch exporter converting nxnative `shader/pkg/*_lib.bin` into `<key>.spv` + `<key>.res.json` + `<key>.c1` for `DM_PC_SHADER_DIR`. |

---

## 4. Build, Test & Run Commands

### Build & test on macOS (arm64 + MoltenVK)
```sh
export PATH="/opt/homebrew/bin:$PATH"
cmake -S dm/pc -B /tmp/inkypaint-pc \
  -DINKYPAINT_PC_AOT=ON -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="/opt/homebrew/opt/vulkan-headers;/opt/homebrew/opt/vulkan-loader;/opt/homebrew/opt/glslang"
cmake --build /tmp/inkypaint-pc --parallel 4
VK_ICD_FILENAMES=/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json \
  ctest --test-dir /tmp/inkypaint-pc --output-on-failure
```
*(Add `-DINKYPAINT_PC_WINDOW=ON` when `glfw3 >= 3.4` is installed.)*

### Build & test x86-64 AOT under Rosetta (macOS)
```sh
export PATH="/opt/homebrew/bin:$PATH"
cmake -S dm/pc/aot -B /tmp/inkypaint-aot-x64 \
  -DCMAKE_OSX_ARCHITECTURES=x86_64 -DCMAKE_BUILD_TYPE=Release \
  -DINKYPAINT_AOT_FORCE_INLINE=ON
cmake --build /tmp/inkypaint-aot-x64 --parallel 4
ctest --test-dir /tmp/inkypaint-aot-x64 --output-on-failure
```

### Build & test on Windows (ClangCL) / Linux (Clang)
```sh
cmake -S dm/pc -B pc-build -DCMAKE_BUILD_TYPE=Release \
  -DINKYPAINT_PC_AOT=ON -DINKYPAINT_AOT_FORCE_INLINE=ON -DINKYPAINT_PC_WINDOW=ON
cmake --build pc-build --config Release --parallel
ctest --test-dir pc-build -C Release --output-on-failure
```

### End-to-end Splatoon 3 PC lift & launch
```sh
# 1. Batch-export SPIR-V + .res.json + .c1 from an nxnative shader/pkg directory
python3 scripts/export_pc_shader_pack.py /path/to/shader/pkg /path/to/pc-spv

# 2. Extract NSOs, prelink, lift modules, and compile inkypaint-aot-run with Vulkan + RT_FORCE_INLINE
python3 dm/pc/aot/tools/build_pc_title.py /path/to/ExeFS /path/to/pc-work \
  --modules rtld,main,sdk --window

# 3. Launch
DM_ROMFS=/path/to/RomFS.img \
DM_PC_SHADER_DIR=/path/to/pc-spv \
DM_PC_PIPELINE_CACHE=/path/to/pc-work/vk-pipeline.cache \
DM_PC_WINDOW=1 DM_PC_FPS=60 \
  /path/to/pc-work/build/aot/inkypaint-aot-run /path/to/pc-work/linked --boot /path/to/game.tsv
```

### Runtime Environment Variables (`inkypaint-aot-run`)
| Variable | Purpose |
|---|---|
| `DM_ROMFS` | Path to prepared `DMROMFS1` RomFS image |
| `DM_PC_SHADER_DIR` | Directory containing `<key>.spv`, `<key>.res.json`, `<key>.c1` |
| `DM_PC_PIPELINE_CACHE` | Persistent on-disk `VkPipelineCache` file path |
| `DM_PC_WINDOW=1` | Enable GLFW desktop window, swapchain presentation & live keyboard/gamepad HID |
| `DM_PC_FPS=60` | Lock-step target FPS (`0` = unthrottled benchmark mode) |
| `DM_PC_NO_VULKAN=1` | Run headless without initializing Vulkan |
| `DM_PC_NO_AUDIO=1` | Disable speaker audio sink |
| `DM_FS=1` / `DM_PC_IPC_TRACE=1` | Trace RomFS opens/reads and Horizon IPC service/command IDs |

---

## 5. Last Verified Test Status

All automated tests passed cleanly before handoff:
- **Full Vulkan + AOT suite on MoltenVK (`14/14` passed, 0.99s)**:
  - `vulkan-nvn-engine` (`dm/pc/tests/vulkan_engine_test.cpp`): verifies all 28 ASTC format mappings, ASTC 2D software decode, `.res.json` `c[0]`/`c[1]`/`c[2]`/bindless reflection, full guest NVN → Maxwell SHA-256 → `VulkanNvnEngine` triple-buffered 6-frame draw + pixel readback, single-pipeline cache reuse, and persistent `VkPipelineCache` save/reload across sessions.
  - `vulkan-frame`, `vulkan-indexed`, `compare-indexed`, `vulkan-indirect`, `compare-indirect`, `vulkan-indexed-indirect`, `compare-indexed-indirect` (all probe draw modes byte-identical).
  - `aot-guest`, `aot-startup`, `aot-prelink`, `aot-romfs`, `aot-ipc`, `aot-nvn-frame`.
- **x86-64 Rosetta Release + `RT_FORCE_INLINE` (`6/6` passed)**:
  - Includes `aot-nvn-frame` (`dm/pc/aot/tests/nvn_frame.cpp`), verifying full NVN program/event/command/queue/sync/window lifecycle, live HID flow, `nn::audio` PCM16 mixing & release, and SSE2/SSSE3 NEON permute equivalence (`vuzp1/2`, `vzip1/2`, `vtbl`, `clz_l`).

---

## 6. Next Priorities to Reach 60 fps Locked Gameplay

Ordered by direct impact on booting Splatoon 3 11.3.0 into live 60 fps gameplay on Windows/Linux x86-64:

1. **Full Splatoon 3 Lift & Boot Beyond Logic/Physics Configs**:
   - Run `build_pc_title.py` on the complete Splatoon 3 11.3.0 ExeFS (`rtld`, `main`, `subsdk*`, `sdk`) rather than an `--only` subset.
   - Check `lift.py`'s `<module>_stats.json` for any remaining unsupported AArch64/NEON encodings in `main`/`sdk` and implement them in `a64.py`/`neon.py`.
   - Answer any newly reached Horizon IPC services (`audren:u` if Splatoon 3 uses `AudioRenderer` directly instead of `AudioOut` — port `dm/host/hle_audren.c`'s CPU renderer mode, save-data `nn::fs::MountSaveData`, `nifm`/`bsd`/`ssl` for Grid0+ online on PC).
2. **Shader & Rendering Fidelity for Real Splatoon 3 Frames**:
   - Validate exported Splatoon 3 shaders from `export_pc_shader_pack.py` against `VulkanNvnEngine` (`DM_PC_SHADER_DIR`).
   - Add **per-texture-view `VkImageView` caching** (currently `CachedTexture` creates one base view; Splatoon 3 binds mip/layer/format/swizzle `NVNtextureView`s for shadow cascades, mip chains, and depth-vs-stencil reads).
   - Add **multisample / depth-bias / `c[0]` base-instance + dispatch-dims + `c[2]` deferred handle refresh** (`p_bind_handles::defer` reading fresh handles from `p_bind_handles::src` at draw time) and **separate sampler / texel buffer / storage image** descriptor writes (currently combined & basic image/sampler descriptors are wired; verify array textures & `VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER` if Splatoon 3 shaders declare them).
   - Add **quads / quad-strips / line-loop index-buffer expansion** if Splatoon 3 draws `NVN_DRAW_PRIMITIVE_QUADS` (currently `topology.cpp` flags `quads`/`quad_strip`/`line_loop`).
   - Add **shader-miss fallback & logging**: currently `cb_prepare_draw` returns an error on missing SPIR-V; for live bring-up with partial shader packs, add a `DM_PC_SKIP_MISSING_SHADERS=1` mode that logs `[RED]` once per missing key and skips the draw cleanly (matching nxnative on macOS).
3. **60 fps Locked Performance Tuning (GTX 1080 Benchmark)**:
   - **Avoid full-pool memcpy on `resolve_guest_buffer`**: right now `resolve_guest_buffer` copies the whole CPU-visible pool from `GuestArena` on resolve; replace with dirty-range tracking (dirty bitset per 4 KiB page or `on_memory_pool_flush` + explicit dirty sync only for modified ranges, or direct `VK_EXT_external_memory_host` / unified pool backing where guest memory *is* the `VkBuffer` memory!). Eliminating per-draw pool copies will be the single biggest CPU win on real game pools.
   - **ASTC → BC3 or parallel decode + disk cache**: on GPUs without native ASTC (GTX 1080), decoding large ASTC textures to RGBA8 uses 4–16× VRAM; consider optional BC3 recompression or background worker decode (matching `kart-recomp`) if VRAM pressure appears.
   - **Lifted C++ hot-chunk compilation**: compile hot lifted chunks with `-O3 -DRT_FORCE_INLINE` (and PGO / LTO if needed), keep cold chunks without `RT_FORCE_INLINE` for fast iteration, and verify `host_cntvct()` overhead on Windows (`QueryPerformanceCounter` / `steady_clock`).
   - **Dedicated Vulkan submission thread** (like `kart-recomp`) if main-thread AOT CPU time + command-buffer recording exceeds 16.6 ms.
4. **Platform Polish**:
   - Linux native audio output in `audio_sink.cpp` (PipeWire / PulseAudio / `dlopen("libasound.so.2")`).
   - Cross-platform `dmsh_xlate` build instructions/CI for Windows & Linux (`dm/tools/native_tools.sh` / .NET AOT publish of `dm/gfx/tools/dmsh_xlate`).
   - Port Grid0+ online networking (`dm/host/hle_net.c`, `hle_grid0_tls.c`, `hle_bcat.c`) into `dm/pc/aot/runtime/` once offline 60 fps gameplay is solid.

---

## 7. Quick Commit Reminder (Uncommitted Work)

When ready to commit and push the new PC Vulkan engine + ASTC + `.res.json` + audio + NEON work on `nxnative`:
```sh
git status
git add -A
git commit -m "pc/vulkan: wire full NVN engine, .res.json bindless reflection, ASTC decode, audio, and SSE NEON"
git push origin nxnative
```

</details>
