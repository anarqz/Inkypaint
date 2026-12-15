# Inkypaint (`nxnative`) — Linux Handoff

This document captures the exact state of the `codex/nxnative-windows` branch as of the Windows → Linux transition so you (or the next agent on Linux) can pick up immediately without re-discovering history or architecture.

---

## 1. Branch & Repository Layout

- **Active branch:** `codex/nxnative-windows` (branched off upstream `main`; keep upstream `main` untouched).
- **Upstream reference:** `https://git.doughston.dev/LinkSol-Network/Inkypaint` (ScarletNX `v0.3.2` features were selectively ported from upstream; see Section 3).
- **Core subsystems in this tree:**
  - `dm/pc/vulkan/` — NVN → Vulkan renderer (`engine.cpp/.h`, `shader_lib.cpp/.h`, `sampler.cpp/.h`, `pipeline_state.cpp`, `aspect_viewport.h`).
  - `dm/pc/aot/runtime/` — AArch64-to-x86-64 AOT runtime, Horizon OS services (`romfs_service`, `ldn_service`, `grid0_net`, `grid0_tls`, `nvn_*`, `run_module.cpp`).
  - `dm/pc/aot/tools/` — NSO loader/patcher (`nso.py`), prelinker (`link_images.py`), lifter (`lift.py`), and title build orchestrator (`build_pc_title.py`).
  - `dm/third_party/ryujinx/` — `dmsh_xlate` SPIR-V shader translator (includes SPIR-V `AstOptimizer` fix).
  - `src/launcher-qt/` — Qt 6 / QML desktop launcher (Play, Online, Mods, Settings, Game Files).
  - `scripts/prepare_pc_title.py` — End-to-end title extractor/recompiler/shader-exporter driver invoked by the launcher.
  - `scripts/package_linux_appimage.py` — Self-contained Linux x86-64 portable AppImage builder (bundles Qt 6, portable Clang/CMake/Ninja/Python, static OpenSSL 3.4.1 / GLFW 3.4 / libjpeg-turbo / Vulkan loader, `nx_extract`, `dmsh_xlate`, and `nxnative` sources).
  - `scripts/package_windows_launcher.py` — Standalone `Inkypaint-win64` bundler.

---

## 2. Everything Already Completed & Verified

### A. Renderer & AMD/Polaris Optimizations
1. **Green-to-teal UI corruption fixed (all GPUs, SPIR-V pack v2):**
   - Root cause: `Ryujinx.Graphics.Shader`'s `AstOptimizer.cs` collapsed `(v != 0) ? x : y` inside UI shaders and emitted wrong SPIR-V control flow.
   - Fixed in `dm/third_party/ryujinx/src/Ryujinx.Graphics.Shader/StructuredIr/AstOptimizer.cs` + `StructuredProgram.cs` + `SpirvGenerator.cs`, verified with `dm/gfx/tests/ast_optimizer`, bumped `.spv-version` to `2` in `scripts/export_pc_shader_pack.py` and `scripts/prepare_pc_title.py` (auto-retranslates shaders on next Recompile).
2. **Ink tank icon & HUD missing on non-NVIDIA GPUs:**
   - Patched vertex-to-fragment varying defaults in `dm/pc/vulkan/shader_lib.cpp` so unused fragment inputs default to `(0, 0, 0, 1)` matching NVN/Maxwell hardware behavior.
3. **Font atlas missing glyphs (`T, h, c, v`) & `[LIN-SYNC]` CPU overhead:**
   - Added `linear_sync_checked_epoch` in `dm/pc/vulkan/engine.cpp` to avoid relocking `horizon_.mutex` on every text draw in the same submit.
   - Added Windows `GetWriteWatch` dirty-page tracking (`collect_dirty_pages`) + rotating 2-band safety sweep (Linux still uses the fast band hash / rotating sweep — good candidate for `mprotect`/`userfaultfd` or dirty-region tracking if needed).
   - Switched dirty-band font uploads to copy through `HOST_COHERENT` `allocate_staging()` instead of direct AMD `host_import`, fixing stale GPU L2 cache / concurrent write races that dropped individual glyphs.
4. **AMD/Polaris (RX 570) framerate & shader-compilation stutter:**
   - **Swapchain present mode:** In `dm/pc/vulkan/engine.cpp` (`recreate_swapchain`), when `vsync=1`, prefer `MAILBOX` → `FIFO_RELAXED` → `FIFO` so a ~17 ms frame on Polaris (which lacks `MAILBOX` on Windows) doesn't snap from 60 FPS down to 30 FPS.
   - **Async pipeline skip coverage:** Expanded `can_skip_async` in `dm/pc/vulkan/engine.cpp` to cover single-layer widescreen passes `>= 320x180` (including draws under `occ_needed_`) and single-layer depth-only shadow/prepass targets `>= 512x512`, eliminating 100–160 ms render-thread stalls during first-time shader compilation.
   - **Pipeline cache I/O lock fix:** Split `ShaderLibrary::save_pipeline_cache()` into `extract_pipeline_cache_data()` + `write_pipeline_cache_data()` (`dm/pc/vulkan/shader_lib.{h,cpp}`) so `pipeline_driver_mutex_` is never held during multi-MB disk writes.
   - **Linux Mesa RADV GPL:** Enabled `VK_EXT_graphics_pipeline_library` by default on `VK_DRIVER_ID_MESA_RADV` (alongside NVIDIA) in `dm/pc/vulkan/engine.cpp`.
5. **Low-graphics (`Performance` preset) broken dark rendering fixed:**
   - `dm/pc/vulkan/sampler.{h,cpp}`: Added `allow_3d_overrides` to `SamplerCache::get()` and clamped `max_lod_bias` to device limits. `texture_lod_bias` and `anisotropy_override` now apply **only** to trilinear non-compare 3D surface textures (`!used_as_rt && !is_linear && levels > 2 && width >= 128 && height >= 128 && view_type == 2D`), preventing `texture_lod_bias=1` from corrupting bloom/Hi-Z/SSR/SSAO/shadow/UI mipmaps.
   - `dm/pc/vulkan/engine.{h,cpp}` & `dm/pc/aot/runtime/run_module.cpp`: Added `EngineConfig::shadows` wired from `DM_PC_SHADOWS`. When disabled, depth-only shadow-map passes are skipped and cleared once per frame to `1.0f` (far = fully lit), while `hook_gfx_shadow_post` passes through so the screen-space shadow buffer writes `1.0` instead of staying zero-initialized (`0.0` = pitch black).

### B. Ported ScarletNX (`v0.3.2`) Features (KBM intentionally excluded)
1. **VPN / Restricted-Region Online Support (`grid0_tls.cpp`, `grid0_net.cpp`):**
   - NPLN SNI handling, TLS peer verification/diagnostics, and network routing fixes ported from `v0.3.2`.
2. **GRID0 LAN / ZeroTier + The Shoal (`ldn_service.{h,cpp}`, `gamesettings.{h,cpp}`, `appmodel.cpp`):**
   - Full `nn::ldn` local wireless stub/service for entering The Shoal and playing LAN / ZeroTier sessions.
   - Launcher adapter selector (`lan_adapter`, `DM_LAN_INTERFACE`, `DM_NETWORK`) in Settings.
3. **Graphics Quality Settings & Presets (`gamesettings.{h,cpp}`, `SettingsPage.qml`, `run_module.cpp`, `engine.cpp`):**
   - 14 graphics quality hooks/settings (`shadows`, `shadow_map_scale`, `shadow_cascades`, `bloom`, `anti_aliasing`, `depth_of_field`, `lens_flares`, `field_env_effects`, `vignette`, `fog`, `lod_scale`, `anisotropy`, `texture_lod_bias`, `tv_resolution`) + Performance / Balanced / Quality presets.
4. **14-Language Launcher i18n (`translator.{h,cpp}`, `dist/launcher/i18n/`, `tools/launcher_i18n.py`):**
   - Custom launcher language override or automatic sync with game language.
5. **Full Mod Support (RomFS + SDMC + ExeFS `.ips`/`.pchtxt`/NSO overrides + Mods Tab):**
   - **Runtime (`dm/pc/aot/runtime/romfs_service.{h,cpp}`, `run_module.cpp`):** `DM_MODS_DIR` & `DM_MODS_OFF` layer `<mod>/romfs` over `RomFS.img` and `<mod>/sdmc` over `MountSdCard`/`MountSdCardForDebug` in byte order (later mod wins), including merged directory enumeration.
   - **Recompiler (`dm/tools/grid0_ips.py`, `dm/pc/aot/tools/nso.py`, `build_pc_title.py`, `scripts/prepare_pc_title.py`):** `--mods-dir` / `--mods-off`, ExeFS module overrides (`rtld`, `main`, `subsdk*`, `sdk`), automatic `subsdk*` lifting, `.ips` + IPSwitch `.pchtxt` patching, and 16-hex FNV-1a `pc/linked/mods.stamp` matching `ModFiles::stamp()`.
   - **Launcher (`src/launcher-qt/modfiles.{h,cpp}`, `modsmodel.{h,cpp}`, `qml/ModsPage.qml`, `Main.qml`):** Full **Mods** tab with drag-and-drop, folder & archive (`.zip`/`.7z`/`.rar`) install, RomFS/SDMC/Code badges, per-mod toggle (`mods_off=` in `.ini`), remove dialog, and automatic Recompile prompt when ExeFS code mods change.
   - *Note:* Keyboard & Mouse (KBM) support was **intentionally NOT ported** because upstream is redoing it.

### C. Linux Portability & AppImage Fixes
1. **Isolated Portable Linux Toolchain (`scripts/package_linux_appimage.py`, `dm/pc/aot/tools/build_pc_title.py`):**
   - Forces `CMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF` and `CMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON` so Fedora/Arch/Ubuntu users never fail due to missing host `-devel` packages (like `openssl-devel`).
   - **Fixed `librt.a` cross-distro error:** `TOOLCHAIN_STAMP_VERSION` bumped to `v2-...`. Added `sanitize_toolchain_cmake_files(tc_root)` rewriting hardcoded host multiarch paths (`/usr/lib/x86_64-linux-gnu/librt.a`, `/usr/lib64/libdl.so`, etc.) inside `lib/cmake/**/*.cmake` to bare linker names (`rt`, `m`, `dl`, `pthread`).
   - Added a strict verification gate in `verify_staged_appdir()` scanning both `lib/cmake/**/*.cmake` and the generated `build.ninja` so any host `/usr/lib/x86_64-linux-gnu` or `/usr/lib64` path fails the AppImage build immediately.
   - Bundles updated `dmsh_xlate` DLLs (including the fixed `Ryujinx.Graphics.Shader.dll`) into `usr/bin/tools/dmsh_xlate/`.
2. **Linux Launcher UX Fixes (`src/launcher-qt/game.cpp`, `scripts/package_linux_appimage.py`):**
   - Fixed `revealInFileManager()` / `openExternalUrl()` (the folder/log/link buttons) to strip AppImage `LD_LIBRARY_PATH` / `QT_PLUGIN_PATH` before spawning `xdg-open` / `dbus-send`, so host desktop apps launch cleanly from inside the AppImage.
   - Bundles `platformthemes/libqxdgdesktopportal.so` when present on the build host so `FileDialog` / `FolderDialog` use the native KDE/GNOME/wlroots portal file picker instead of Qt's fallback widget dialog.
3. **Linux C++20 Compatibility (`dm/pc/vulkan/engine.{h,cpp}`):**
   - Replaced `std::jthread` / `std::stop_token` with `std::thread` + `std::atomic<bool>` so older libstdc++ / bundled Clang builds compile cleanly.

---

## 3. Linux Build, Test & Packaging Quickstart

### Prerequisites on Linux
- **Dev builds / tests:** `clang`, `clang++`, `lld`, `cmake`, `ninja`, `python3`, `qt6-base`, `qt6-declarative` (Quick/Qml/QuickControls2), `libvulkan-dev` / `vulkan-headers`, `libglfw3-dev`, `libssl-dev`, `libjpeg-dev`, `pkg-config`.
- **Fresh AppImage builds:** Qt 6.5 or newer with its QML modules and `qmake`, the .NET 10 SDK and NativeAOT build dependencies (Clang and zlib development headers), and desktop-file-utils. The packager downloads linuxdeploy and its Qt plugin. Set `CMAKE_PREFIX_PATH` and `QMAKE` when using a Qt SDK outside the system directories. Build on a distro with a glibc version at or below the oldest distro you want to support.
- **For native portal file picker inside AppImage:** install the distro package providing Qt 6's `libqxdgdesktopportal.so` (e.g., `qt6-xdgdesktopportal-platformtheme` on Debian/Ubuntu, `qt6-qtbase-gui` on Fedora, `qt6-base` on Arch) BEFORE running `scripts/package_linux_appimage.py`. Watch for `[warn] libqxdgdesktopportal.so not found` in the script output — once installed on the build host, it is bundled automatically!
- **For rebuilding `dmsh_xlate` (if touching `dm/third_party/ryujinx/`):** .NET 8 SDK (`dotnet build dm/gfx/tools/dmsh_xlate`).

### Building & Running Tests on Linux
```bash
# 1. PC Vulkan + AOT Runtime unit tests (15/15)
cmake -S dm/pc -B ../nxnative-scratch/pc-linux-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DINKYPAINT_PC_AOT=ON -DINKYPAINT_PC_WINDOW=ON \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build ../nxnative-scratch/pc-linux-build -j $(nproc)
ctest --test-dir ../nxnative-scratch/pc-linux-build --output-on-failure

# 2. Qt 6 Launcher + unit tests
cmake -S src/launcher-qt -B ../nxnative-scratch/launcher-qt-linux -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
cmake --build ../nxnative-scratch/launcher-qt-linux -j $(nproc)
ctest --test-dir ../nxnative-scratch/launcher-qt-linux --output-on-failure

# 3. Portable Linux AppImage (deploys Qt, builds Linux helpers, and verifies isolated recompilation)
python3 scripts/package_linux_appimage.py -j $(nproc)
```
Output AppImage is written to `../nxnative-scratch/Inkypaint-x86_64-portable.AppImage`.
Use `--base-appimage <path>` to reuse Qt and helper tools from an existing bundle, or `--scratch-dir .linux-build --cache-dir .linux-build/cache` to keep the generated launcher, build cache, and AppImage together in this checkout.
The packager refreshes the cached toolchain under `~/.cache/inkypaint-linux-portable/toolchain` when its stamp changes. See [the bundled Python compression dependencies](docs/reference/packing.md#appimage-shader-extraction-cannot-import-lz4).

---

## 4. Recommended Next Steps on Linux

1. **Rebuild & verify the v2 Linux AppImage on your Linux machine:**
   - Confirm `libqxdgdesktopportal.so` is found and bundled (no `[warn]` line), then test the native file picker, Show Game Folder / Log buttons, and an end-to-end Recompile on both your Linux machine and a clean distro (Fedora / Arch) to verify `librt.a` is gone for good.
2. **Test AMD / RADV on Linux (Polaris RX 570 & RDNA):**
   - Verify Mesa RADV's native `VK_EXT_graphics_pipeline_library` (`gpl=on` in game log) + `DYN_VIN=1` eliminates shader compile stutters dramatically compared to Windows AMDVLK.
   - Verify the tutorial prompt (`Tilt the controller to move your reticle`) has **no missing glyphs** and the **Performance** preset renders with correct brightness/lighting (no black ground/characters).
3. **Deeper GPU/CPU Performance Profiling Targets (Next Optimization Wave):**
   From the Polaris RX 570 log (`game-0100C2500FC20000-20261202-233846-068.log`), the remaining heavy hotspots are:
   - **Descriptor set allocation churn:** `desc=19,440`–`35,856` per frame (`REC 7.0ms` CPU recording time). Moving hot uniform/texture bindings to `VK_KHR_push_descriptor` (or persistent/cached descriptor sets keyed by `(layout, ubo/tex hashes)` instead of allocating fresh descriptor sets every draw) should cut `REC` time by 2–3× and reduce GPU/driver overhead on Polaris.
   - **7 full-screen `feedback_copies` per frame (`GPU 13.7ms` on RX 570):** The engine currently performs full-resolution texture barrier/feedback copies whenever an attachment is also bound as a sampled texture. Narrowing `feedback_copies` to only the actual sub-regions/levels that are genuinely read-after-write (or avoiding redundant copies when the render target wasn't dirtied) will recover several milliseconds of GPU time on bandwidth-limited cards like RX 570.
   - **Linux font atlas dirty tracking:** Windows now uses `GetWriteWatch` (~0.002 ms idle). On Linux, `engine.cpp` still falls back to CPU band hashing; if `[LIN-SYNC]` shows up in Linux profiles, consider `soft-dirty` page bits (`/proc/self/pagemap` or `UFFD_FEATURE_WP_ASYNC` / `mprotect` write-barrier) or tighter dirty-range tracking.
4. **End-to-End Mod Testing on Linux:**
   - Test installing a RomFS texture/audio mod (verify immediate override without recompile), an SDMC mod (e.g., Flexlion companion folder), and an ExeFS `.ips`/`.pchtxt` mod (verify `ModsPage` shows the Recompile banner, `Recompile Now` updates `pc/linked/mods.stamp`, and the banner clears afterwards).
5. **KBM Support (Later):**
   - Wait for upstream ScarletNX's KBM rework to land before porting.

---

## 5. Important Notes & Gotchas

- **Do NOT delete user saves or pipeline caches:** Saves live in `<workDir>/pc-save` and Vulkan pipeline cache in `<workDir>/pc/vk-pipeline-win.cache`.
- **Recompile required after pulling runtime/shader changes:** Clicking **Recompile** in the launcher does an incremental rebuild (lifted AOT chunks are reused automatically unless `mods.stamp` or lifter inputs changed; shaders auto-retranslate only if `.spv-version != 2`).
- **Windows bundle (`Inkypaint-win64`):** Already refreshed on Windows at `../nxnative-scratch/Inkypaint-win64` and verified standalone (exit `0`, `--check-toolchain` exit `0`, 0 QML warnings).
