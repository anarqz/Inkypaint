<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the ScarletNX contributors -->
# Settings

## Index

* [Game](#game)
* [Display](#display)
* [Graphics](#graphics)
  * [Vulkan Extensions](#vulkan-extensions)
* [Performance](#performance)
* [On-screen controls](#on-screen-controls)
* [Controllers](#controllers)
* [Shortcuts](#shortcuts)
* [Network](#network)
* [User](#user)
* [Debug](#debug)
* [Timed runs](#timed-runs)
* [3DS driver](#3ds-driver)
* [Vita driver](#vita-driver)
* [Launch](#launch)
  * [LLVM Internals](#llvm-internals)

A game keeps its settings in its `.ini` (`recompiled/<id>/<id>.ini`), a section each as below, and the launcher's
Settings show a group for each section ([GUI launcher](gui.md)).

`Game.ini`: help rewritten at startup, most settings hot-reload. `--key=value` overrides one run.
Restart for `docked` (`Auto` follows the host's power while the game runs, and `hotkey_tv_mode` and the game's menu's
**TV mode** change the mode for the run), `fullscreen`, `language`, `resolution`, `lod_scale`, `anti_aliasing`,
`lens_flares`, `shadow_map_scale`, `shadow_cascades`, `field_env_effects`, `tv_resolution`,
`emulated_tv_resolution`, `vulkan_video`,
`anisotropy`, `memory_gb`, `memory_fit_mode`, `heap_max_mb`, `thread_stack_mb`, `map_limit_mb`, `map_limit_files`,
`airplane_mode`, `ldn`, `room`, `pipeline_threads`, `pipeline_libraries`, `pipeline_optimize`, `pipeline_warm`,
`prepare_shaders`, `compress_shader_cache`,
`compress_prepared_shaders`, `jit_threads`, `vertex_input_dynamic_state`, `astc_mode`, every `vk_ext_*`, and
the `[Debug]` settings other than `log`, `auto_stub_ipc` and `diag`.
`scarletnx --settings` prints each setting the launcher's Settings offer, one a line: its section, key, default,
type, range and help, tab-separated. Every setting, the recompiler's too, is described once in
`src/nx/runtime/settings.txt`, which the build generates the tables and `g_settings` from.

## Game

| Key | Default | Effect |
| --- | --- | --- |
| `source` | none | The dump the game was made from, which the recompile writes. Without `--extract-container` the game reads its ExeFS and RomFS from it. Left out, the `<id>.source` link older versions made is read instead |
| `state_slots` | `10` | The save state slots the menu's Save states page lists and F9 steps through, 1 to 32 |
| `state_auto_backup` | `1` | `1` saves the game to the auto slot before a save state is loaded over it, so the load can be undone |
| `save_layout` | `global` | Where the saves are: `global` is one folder of every game's, `save/` of the data folder, as the console keeps them (an Account save in `user.<uid>/<title ID>/`); `game` is each game's own, `save/` in its `<id>_data/`. A save the other one holds is played where it is, said once a run, until Settings > App > Move Old Files moves it ([Filesystem](../platforms/nx/filesystem.md#paths)) |
| `addons` | empty | The game's updates and DLCs played with it, made beside it in its folder: their title IDs, a comma between two. The launcher's list of them writes it ([Updates and DLC](usage.md#updates-and-dlc)). An update runs from its own program, which plays with this list's DLCs |
| `mods_off` | empty | The game's mods left out of play, folders of `mods/` in its data folder: their names, a `/` between two. Every other mod there is played ([Mods](usage.md#mods)) |
| `cheats_off` | empty | The game's cheats left out, of the Atmosphere-format `cheats/<build id>.txt` in its data folder: their names as their `[name]` lines give them, a `\|` between two. Every other cheat there runs, once per frame shown |
| `gpu_driver` | empty | The Vulkan driver the game runs with: empty is the system's, else a driver package the launcher's GPU Drivers added, by its folder's name in `gpu_drivers/` of the user's data folder ([Android](../hosts/android-app.md)). Left out, the launcher passes the one its GPU Drivers picked for every game |
| `freedreno_env` | empty | Mesa's Freedreno and Turnip variables, set as the game starts: `NAME=value`, a `;` between two (`TU_DEBUG=sysmem`), names starting `TU_`, `FD_` or `IR3_`. The launcher's Freedreno Settings write it; left out, the launcher passes its own for every game |

## Display

| Key | Default | Effect |
| --- | --- | --- |
| `docked` | `1` | `1` is TV mode, `0` handheld mode (1280x720), `2` Auto: TV mode while the host is on its charger, handheld mode on its battery. Auto switches while the game runs |
| `tv_resolution` | `1` | The picture the game is told the TV shows in TV mode: `0` is 1920x1080; `1` is 3840x2160 where the window's display's mode is that large, else 1920x1080; `2` is 3840x2160 on any display. One game renders the parts it made for a 4K TV only when this answer is 3840x2160. A Switch game is told 1920x1080 |
| `fullscreen` | `0` | `1` starts fullscreen, except in timed test runs (`--seconds`, `--frames`). `-f` or `--fullscreen=0` sets it for one run. F11 or Alt+Enter switches without changing it |
| `window_width` | `1280` | Initial window width in desktop coordinates; the window can be resized while playing |
| `window_height` | `720` | Initial window height in desktop coordinates; fullscreen uses the display's size |
| `language` | `1` | The game's language, English (US). The `.ini` lists the others, `0` to `17`. One the runtime doesn't know is English (US) |
| `showcase` | `0` | `1` draws player 1's buttons and sticks, as the game gets them, and the frames a second in a corner of the window, for a video. F6 turns it on and off |
| `showcase_corner` | `br` | The corner `showcase` draws in: `tl` top left, `tr` top right, `bl` bottom left, `br` bottom right |
| `stats` | `0` | `1` draws the frames a second, the last frame's time, the processor and memory the game takes, the share of the time the GPU's graphics queue was busy and its busy time a frame over the last second, from Vulkan timestamps, the video memory the game uses of the driver's budget for it, from `VK_EXT_memory_budget` (`?` where the system or the device does not tell), and a graph of its last 120 frames' times (guides at 60 and 30 FPS, a frame slower than 30 FPS in red) in a corner over the game. Under the graph, while they apply: that the capture key (`hotkey_capture`) takes a RenderDoc capture (`renderdoc`), the captures written and the last one's file, and the debugger tracing the game (its name on Linux, Android and FreeBSD, `?` on Windows and macOS). F12 or the game's menu turns it on and off |
| `stats_corner` | `tl` | The corner `stats` draws in, as `showcase_corner`'s; in showcase's own corner it goes beside showcase's box, toward the middle |
| `emulated_tv_resolution` | `1` | Raiders only: the picture its engine renders its window and its UI at, in place of the 4K one it builds for a TV. `0` is 3840x2160, `1` is 1920x1080, `2` is 1280x720, `3` is 854x480. The runtime patches the engine's resolution table when the game starts |
| `adapt_aspect` | `1` | Expand the world to the window's aspect ratio, with the UI centered in a 16:9 area |
| `aspect_ratio` | `0` | 0 = follow the window; a positive width/height ratio overrides it (2.333333 for 21:9) |
| `hdr_upload_sanitize` | `1` | Clear NaN and infinity components from guest float texture uploads before HDR processing |
| `vk_batch_image_readbacks` | `1` | Queue pending storage-image downloads together before waiting, instead of draining the queue per image |

## Graphics

| Key | Default | Effect |
| --- | --- | --- |
| `renderer` | `0` | `0` Vulkan/MoltenVK; `1` experimental native Metal on Apple silicon. Restart required |
| `metal_cache_mb` | `512` | Maximum MiB cached in native Metal surfaces, from 64 to 1024. The opening landscape needs 512 to avoid repeated evictions. Uploads, geometry and compiler allocations have separate limits. Restart required |
| `resolution` | `1` | Internal 3D scale, `0.25` to `16`: `1` native, `2` double, `0.75` and `0.5` faster. The launcher's Settings takes only the digits, three in all with two decimals at most, and refuses a value past the range, its dialog saying so. It warns below `0.5` and above `4`, where a game may use too much GPU memory or fall apart |
| `dynamic_resolution` | `0` | Adjust the engine's scene resolution using completed GPU work, keeping the UI at its normal resolution |
| `dynamic_resolution_min` | `0.5` | The lowest scene scale dynamic resolution may choose, capped by Resolution scale |
| `dynamic_resolution_fps` | `60` | The GPU frame budget for dynamic resolution. Does not change the simulation or frame-rate limit |
| `bloom` | `1` | Keep the game's bloom, or disable it in the engine's environment settings |
| `depth_of_field` | `1` | Keep the game's focus blur, or disable it in the engine's environment settings |
| `vignette` | `1` | Keep the engine's vignette, or disable its vignette pass |
| `fog` | `1` | Keep the engine's depth and height fog, or disable both |
| `lod_scale` | `1` | `1` keeps the game's model detail distances. A lower value makes each model take its far detail earlier, which lowers the vertex cost of a frame |
| `anti_aliasing` | `1` | Keep the game's shader anti-aliasing, or make its pass take the plain variant |
| `lens_flares` | `1` | Keep the game's lens flares, or turn both of their passes off in the engine's environment settings |
| `shadow_map_scale` | `1` | `1` keeps the engine's shadow map size. A lower value scales it down, which lowers the cost of the shadow passes |
| `shadow_cascades` | `0` | The most shadow cascades the engine draws. `0` keeps what the game asks. Fewer lower the cost of shadows |
| `field_env_effects` | `1` | Keep the field's environment effects, or turn their passes off in the engine's environment settings |
| `shadows` | `1` | `0` skips shadow maps |
| `vsync` | `1` | Images are shown only on the display's refresh, so nothing tears. `0` doesn't wait for it: the newest image is shown on the next refresh where the display can do that, else at once (which may tear). A display that can do neither waits for the refresh as `1` does. A 3DS game takes it too (`--vsync=0`), its window saying at start which it got |
| `frame_pacing` | `1` | With VSync and `fps_limit=game`: `0` paces the game's frames by a timer; `1` also has the next frame wait until the one before is on the display (`VK_KHR_present_wait` or `VK_GOOGLE_display_timing`), so frames don't queue for it; `2` also holds each frame of a game that asks for two refreshes or more a frame until its refresh, where the display can say when (`VK_EXT_present_timing` or `VK_GOOGLE_display_timing`). Where the display can't do one, the one before it |
| `anisotropy` | `0` | Texture filtering as the game asks. `2` to `16` sharpens surfaces seen at an angle. A 3DS game takes it too (`--anisotropy=N`), for its mipmapped textures filtered linearly, and says at start the value in effect |
| `texture_lod_bias` | `0` | Extra mip bias for filtered 3D surfaces: 0 keeps the game, 1 to 3 samples coarser textures. Does not reduce texture allocations |
| `presentation_filter` | `1` | How the final image is resized to the window. The engine handles upscaling its lower-resolution scene separately |
| `vulkan_video` | `0` | `1` decodes H.264 movies on the GPU with Vulkan Video (FFmpeg's Vulkan decoder), where the GPU and its driver have an H.264 decode queue. Experimental and untested. `0` decodes them on the CPU, as VP9 movies always are |
| `vulkan_driver` | `auto` | The Vulkan driver on macOS. `auto` is KosmicKrisp where the Mac has it (the app's, else Homebrew's `mesa` or a LunarG Vulkan SDK's) and can run it (Apple silicon, macOS 26 or later), else the MoltenVK the app carries, else the system's Vulkan loader; a driver that `VK_DRIVER_FILES` names comes before them. `moltenvk` is a MoltenVK library, carried or installed on the Mac (Homebrew, `/usr/local`, the Vulkan SDK). `kosmickrisp` is Mesa's KosmicKrisp through the Vulkan loader. KosmicKrisp is experimental, and not the faster driver in every scene: one game's station scene runs at about twice the frame rate on `moltenvk` ([macOS and iOS](../hosts/apple.md#kosmickrisp-experimental)). The log says which driver runs and why. A value that is not one of the three stops the game with a line saying so, and a named driver that is not there is said in the log, with the driver that plays in its place. On every other system the game runs on the system's driver whatever the value (on Android, `gpu_driver`'s), and the log says so for `moltenvk` and `kosmickrisp` |
| `mesh_draws` | `0` | `1` draws an Ounce game's mesh draws (`DrawMeshTasks`, and `DrawMeshTasksIndirect`'s single record) with `VK_EXT_mesh_shader`, where the GPU has it. Experimental: on one NVIDIA GPU most runs with them ended in a GPU fault, on a Radeon none did ([docs/platforms/nx/ounce.md](../platforms/nx/ounce.md#draws)). `0` skips them |
| `vertex_input_dynamic_state` | `auto` | How a draw gives the GPU its vertex layout. `auto` sets it as dynamic state (`VK_EXT_vertex_input_dynamic_state`) where the GPU's driver has the extension and its `vertexInputDynamicState` feature, but not on the drivers the extension bans (`src/nx/gpu/vk/extension_bans.txt`) name for it: NVIDIA's before 580.119.02, Intel's Windows driver before 27.20.100.0 (of whose four numbers the driver gives the last two: below 100.0), Arm's Mali before r48 and Qualcomm's on Android, whose 512.800.48 draws it wrong; and not on Android, whatever the driver, as Eden. `on` sets it as dynamic state wherever the driver has it, those too. `off` puts it in the pipeline: each layout a program is drawn with takes a pipeline of its own, where dynamic state has one serve them all. The log says which, with the device, its driver and version. `on` on a device without the extension says so and puts the layout in the pipeline; any value but `auto`, `on` and `off` stops the game, saying so. Pipelines kept for the next run (`.vkshaders`) are made again when the choice changes |
| `vulkan_ban_ignore` | empty | Keys of the [extension bans](../dev/development.md#driver-bans) (`src/nx/gpu/vk/extension_bans.txt`), separated by commas, whose bans the run goes over, to test again whether the driver still breaks them: `VK_KHR_present_id2`, or `VK_KHR_present_id2,shaderFloat16`. The log says each, as a warning with the ban it goes over where one holds for the device. Empty: every ban holds. A key the table has not stops the game, naming the key and the three nearest it has |
| `astc_mode` | `0` | How a GPU that samples BCn but not ASTC (most desktop ones) holds ASTC textures. `0` (Auto) is BC7 at load for an Ounce game, as feat/ounce holds them; for any other, Exact where the GPU's memory budget is 8 GB or more as the game starts, else BC7; the log says the budget and the choice. `1` (Exact) decodes them to RGBA8, exactly as the game's blocks decode, in four times the memory. `2` (BC7) shows them at once decoded to RGBA8, then encodes them again as BC7 between frames, a few at a time, into a quarter of RGBA8's memory, close to what the blocks decode to but not always the same ([ASTC](../layers/gpu/astc.md#auto-exact-and-bc7)). A later run loads them from the BC7 cache. `3` (BC7 at load, temporary, to compare) encodes them as BC7 as each texture loads, with no RGBA8 image before it, as feat/ounce does. Where the GPU samples ASTC it does nothing. It takes the place of `astc_bc`, whose `1` is Auto ([Deprecations](deprecations.md)) |
| `bc7_queue` | `0` | The thousands of blocks the BC7 encoder may have queued on the GPU before an upload waits for it to do them. `0` (Auto) gives 256 for every 2 GB of the GPU's own memory, from 256 to 4096, and 256 on a GPU that shares the computer's memory (a GT 1030, 2 GB, lost the device with more queued). `1` to `16384` is that many thousand |
| `astc_quick_mtexels` | `8` | With ASTC textures encoded as BC7 as they load (`astc_mode` `0` for an Ounce game, or `3`), a texture level of this many megatexels (2^20 texels) or more, all its layers or slices counted (`8`: a 4096x2048 level, or two layers of 2048x2048), is encoded quickly in the frame that first needs it, in the BC7 encoder's quick build (mode 6 from one line: softer edges), and its better version (the fast build) is made in the background by what `astc_background` picks. The better blocks replace the quick ones in the texture as they come, and go into the BC7 cache in pieces, which the next run copies with no encode (from a disk too slow for that frame, it encodes quickly again and loads the pieces over the next frames). `0` never encodes quickly: every level takes the fast build at once, which stopped one game's first 3D scene for 10 seconds on a Radeon 890M ([ASTC](../layers/gpu/astc.md#very-large-levels)) |
| `astc_background` | `2` | Who makes the better version of the levels `astc_quick_mtexels` encodes quickly. `2`, the GPU: a piece of 256 KiB of blocks after each present, in a submission of its own, the next once it is done. `1`, worker threads at the system's idle priority (`astc_background_threads`), which run the same decoder and encoder on the CPU and store the same bytes: for a game the GPU holds back, on a computer with cores to spare, as they take far longer (one game's arrays took them 10 minutes of CPU time where the GPU took 13 seconds). `0`, nobody: those levels keep the quick encode, and the next run encodes them quickly again |
| `astc_background_threads` | `0` | The worker threads `astc_background=1` runs: `0` is a quarter of the computer's threads, one to eight, and `1` to `32` that many |

### Vulkan Extensions

Each Vulkan extension the Switch's renderer can use has a setting of its own in `[Graphics]`, its name in lowercase:
`vk_ext_transform_feedback` for `VK_EXT_transform_feedback`, `vk_khr_maintenance5` for `VK_KHR_maintenance5`. The
launcher's Graphics group shows them on its Vulkan Extensions page. Each is `auto` by default:

| Value | Effect |
| --- | --- |
| `auto` | ScarletNX decides: the extension is used where the driver has it and no [driver ban](../dev/development.md#driver-bans) holds |
| `on` | Used wherever the driver has it, over a ban: the log warns with the ban it goes over |
| `off` | Never used: the extension leaves the device's list before the renderer reads it, so it does without |

The driver says whether an extension is there: `on` can't add one it lacks. Turning off one ScarletNX can't run
without on the device (`VK_KHR_swapchain` with a window, `VK_KHR_portability_subset` where the driver lists it, and on
a Vulkan 1.2 device the extensions Vulkan 1.3 took in) stops the game, saying which and why; so does a value other
than these three. An extension that is core in the Vulkan version the renderer runs the device at (its help says
which it was promoted to) leaves only its name out when off. The settings are read when the game starts, and the
log has a line for each, with its value in effect and why:

```
vulkan: VK_EXT_transform_feedback: off (vk_ext_transform_feedback=off)
vulkan: VK_EXT_custom_border_color: on (auto: the driver has it, and no ban holds)
vulkan: VK_KHR_cooperative_matrix: off (the driver has it not)
```

The settings, each with its extension and, where one took it in, the Vulkan version it was promoted to:

| Key | Default | Extension |
| --- | --- | --- |
| `vk_android_external_memory_android_hardware_buffer` | `auto` | `VK_ANDROID_external_memory_android_hardware_buffer` |
| `vk_ext_attachment_feedback_loop_dynamic_state` | `auto` | `VK_EXT_attachment_feedback_loop_dynamic_state` |
| `vk_ext_attachment_feedback_loop_layout` | `auto` | `VK_EXT_attachment_feedback_loop_layout` |
| `vk_ext_blend_operation_advanced` | `auto` | `VK_EXT_blend_operation_advanced` |
| `vk_ext_calibrated_timestamps` | `auto` | `VK_EXT_calibrated_timestamps` |
| `vk_ext_conditional_rendering` | `auto` | `VK_EXT_conditional_rendering` |
| `vk_ext_conservative_rasterization` | `auto` | `VK_EXT_conservative_rasterization` |
| `vk_ext_custom_border_color` | `auto` | `VK_EXT_custom_border_color` |
| `vk_ext_depth_clip_control` | `auto` | `VK_EXT_depth_clip_control` |
| `vk_ext_depth_range_unrestricted` | `auto` | `VK_EXT_depth_range_unrestricted` |
| `vk_ext_descriptor_buffer` | `auto` | `VK_EXT_descriptor_buffer` |
| `vk_ext_descriptor_heap` | `auto` | `VK_EXT_descriptor_heap` |
| `vk_ext_device_fault` | `auto` | `VK_EXT_device_fault` |
| `vk_ext_extended_dynamic_state` | `auto` | `VK_EXT_extended_dynamic_state`, promoted to Vulkan 1.3 |
| `vk_ext_extended_dynamic_state2` | `auto` | `VK_EXT_extended_dynamic_state2`, promoted to Vulkan 1.3 |
| `vk_ext_extended_dynamic_state3` | `auto` | `VK_EXT_extended_dynamic_state3` |
| `vk_ext_external_memory_dma_buf` | `auto` | `VK_EXT_external_memory_dma_buf` |
| `vk_ext_external_memory_host` | `auto` | `VK_EXT_external_memory_host` |
| `vk_ext_fragment_shader_interlock` | `auto` | `VK_EXT_fragment_shader_interlock` |
| `vk_ext_graphics_pipeline_library` | `auto` | `VK_EXT_graphics_pipeline_library` |
| `vk_ext_index_type_uint8` | `auto` | `VK_EXT_index_type_uint8` |
| `vk_ext_load_store_op_none` | `auto` | `VK_EXT_load_store_op_none` |
| `vk_ext_map_memory_placed` | `auto` | `VK_EXT_map_memory_placed` |
| `vk_ext_memory_budget` | `auto` | `VK_EXT_memory_budget` |
| `vk_ext_mesh_shader` | `auto` | `VK_EXT_mesh_shader` |
| `vk_ext_pipeline_creation_feedback` | `auto` | `VK_EXT_pipeline_creation_feedback`, promoted to Vulkan 1.3 |
| `vk_ext_pipeline_robustness` | `auto` | `VK_EXT_pipeline_robustness`, promoted to Vulkan 1.4 |
| `vk_ext_post_depth_coverage` | `auto` | `VK_EXT_post_depth_coverage` |
| `vk_ext_present_timing` | `auto` | `VK_EXT_present_timing` |
| `vk_ext_primitive_topology_list_restart` | `auto` | `VK_EXT_primitive_topology_list_restart` |
| `vk_ext_provoking_vertex` | `auto` | `VK_EXT_provoking_vertex` |
| `vk_ext_robustness2` | `auto` | `VK_EXT_robustness2` |
| `vk_ext_sample_locations` | `auto` | `VK_EXT_sample_locations` |
| `vk_ext_shader_atomic_float` | `auto` | `VK_EXT_shader_atomic_float` |
| `vk_ext_shader_demote_to_helper_invocation` | `auto` | `VK_EXT_shader_demote_to_helper_invocation`, promoted to Vulkan 1.3 |
| `vk_ext_transform_feedback` | `auto` | `VK_EXT_transform_feedback` |
| `vk_ext_vertex_attribute_divisor` | `auto` | `VK_EXT_vertex_attribute_divisor` |
| `vk_ext_vertex_input_dynamic_state` | `auto` | `VK_EXT_vertex_input_dynamic_state` |
| `vk_google_display_timing` | `auto` | `VK_GOOGLE_display_timing` |
| `vk_khr_calibrated_timestamps` | `auto` | `VK_KHR_calibrated_timestamps` |
| `vk_khr_cooperative_matrix` | `auto` | `VK_KHR_cooperative_matrix` |
| `vk_khr_dynamic_rendering` | `auto` | `VK_KHR_dynamic_rendering`, promoted to Vulkan 1.3 |
| `vk_khr_dynamic_rendering_local_read` | `auto` | `VK_KHR_dynamic_rendering_local_read`, promoted to Vulkan 1.4 |
| `vk_khr_extended_flags` | `auto` | `VK_KHR_extended_flags` |
| `vk_khr_external_memory_fd` | `auto` | `VK_KHR_external_memory_fd` |
| `vk_khr_format_feature_flags2` | `auto` | `VK_KHR_format_feature_flags2`, promoted to Vulkan 1.3 |
| `vk_khr_index_type_uint8` | `auto` | `VK_KHR_index_type_uint8`, promoted to Vulkan 1.4 |
| `vk_khr_load_store_op_none` | `auto` | `VK_KHR_load_store_op_none`, promoted to Vulkan 1.4 |
| `vk_khr_maintenance4` | `auto` | `VK_KHR_maintenance4`, promoted to Vulkan 1.3 |
| `vk_khr_maintenance5` | `auto` | `VK_KHR_maintenance5`, promoted to Vulkan 1.4 |
| `vk_khr_maintenance8` | `auto` | `VK_KHR_maintenance8` |
| `vk_khr_map_memory2` | `auto` | `VK_KHR_map_memory2`, promoted to Vulkan 1.4 |
| `vk_khr_pipeline_library` | `auto` | `VK_KHR_pipeline_library` |
| `vk_khr_portability_subset` | `auto` | `VK_KHR_portability_subset` |
| `vk_khr_present_id` | `auto` | `VK_KHR_present_id` |
| `vk_khr_present_id2` | `auto` | `VK_KHR_present_id2` |
| `vk_khr_present_wait` | `auto` | `VK_KHR_present_wait` |
| `vk_khr_present_wait2` | `auto` | `VK_KHR_present_wait2` |
| `vk_khr_shader_clock` | `auto` | `VK_KHR_shader_clock` |
| `vk_khr_shader_maximal_reconvergence` | `auto` | `VK_KHR_shader_maximal_reconvergence` |
| `vk_khr_swapchain` | `auto` | `VK_KHR_swapchain` |
| `vk_khr_synchronization2` | `auto` | `VK_KHR_synchronization2`, promoted to Vulkan 1.3 |
| `vk_khr_video_decode_h264` | `auto` | `VK_KHR_video_decode_h264` |
| `vk_khr_video_decode_queue` | `auto` | `VK_KHR_video_decode_queue` |
| `vk_khr_video_queue` | `auto` | `VK_KHR_video_queue` |
| `vk_nv_device_diagnostic_checkpoints` | `auto` | `VK_NV_device_diagnostic_checkpoints` |
| `vk_nv_fragment_coverage_to_color` | `auto` | `VK_NV_fragment_coverage_to_color` |
| `vk_nv_framebuffer_mixed_samples` | `auto` | `VK_NV_framebuffer_mixed_samples` |
| `vk_valve_shader_mixed_float_dot_product` | `auto` | `VK_VALVE_shader_mixed_float_dot_product` |

## Performance

| Key | Default | Effect |
| --- | --- | --- |
| `fps_limit` | `game` | The pace the game asks for, as on the console: 60 FPS, or 30 for a game made for 30. `0` is unlimited, and `10` to `1000` is that many FPS |
| `smooth_motion` | `0` | Experimental (inkypaint, Splatoon 3 12.0.1): the game's logic stays at 60 steps a second while frames are drawn at the numeric FPS limit above 60 (otherwise up to 120), interpolated between steps. The delta time that the game's effects and animations receive is the real time each frame shows, and a particle sprite sequence advances one frame for each simulation step. A ui2d layout animation, such as the loading screen's icon, also shows the pose of one step for each step. Effects and animations then keep the game's pace at any frame rate. Requires GPU headroom |
| `memory_gb` | `0` | Memory the game sees. Below `6` it is the console's 3.2 GB, `6` gives 4.8 GB and `8` gives 6.8 GB. Games that run out of memory on 3.2 GB need `6` |
| `memory_fit_mode` | `0` | `0` (Auto) tells the game no more of `memory_gb`'s memory than the device can still give it, measured as the game starts, less what the rest of ScarletNX takes, so a device with less than the console has is not run out of memory, and one that can give it all tells it all of it. The log says what it measured. `1` (Off) tells it all of it. It takes the place of `memory_fit`, whose `0` was Off ([DEPRECATIONS](DEPRECATIONS.md)) |
| `heap_max_mb` | `0` | The most heap the game can allocate, in MB. `0` is as much as the memory allows |
| `map_limit_mb` | `0` (iOS `256`) | The most of the game's RomFS and ExeFS files mapped into memory, in MB: the ExeFS and a `romfs.bin` at start, a `romfs` folder's files as the game first reads them. `0` is no limit. A file past it is read from disk when the game asks, which is slower and leaves address space for threads and graphics where a device has little |
| `map_limit_files` | `0` (iOS `2048`) | The most of those files mapped. `0` is no limit. Each mapped file holds a descriptor, of which a device may give the whole app a few thousand |
| `thread_stack_mb` | `32` (iOS `8`) | The host stack of each of the game's threads, in MB, which a game's deep calls take. Less leaves address space for more threads where a device has little, and a game that calls very deep may then stop |
| `pipeline_threads` | `0` | Threads that make the GPU's new pipelines while the game goes on, and those of earlier runs before it starts with `prepare_shaders=2`. `0` uses all the computer's threads but two, two to twelve. `1` to `32` is that many. Past the first two they run at the system's low priority (nice +10 on Linux and Android, the utility QoS class on macOS and iOS, below normal on Windows, the idle class where FreeBSD allows it), so more make a first run's new pipelines sooner and the game's own threads still go first |
| `async_pipelines` | `1` | `1` skips what a new shader draws while its pipeline is made, where the game would otherwise pause until it is ready. The game no longer stops where a new shader first appears, and the things that shader draws show up a few frames later. It is on by default because Metal took up to 0.6 s to compile one of a game's larger programs. `0` waits for every pipeline |
| `pipeline_libraries` | `1` | `1` makes a new pipeline from parts of its shaders that compile once, where the GPU has graphics pipeline libraries, and makes an optimized one in the background. A new state of a known shader then costs a link of a few milliseconds, not a compile. `0` compiles each pipeline whole |
| `pipeline_optimize` | `1` | `1` optimizes a pipeline that was linked from libraries in the background. `0` keeps the fast link and skips the second compile, at some drawing speed |
| `pipeline_warm` | `1` | `1` compiles the large shipped shaders into the driver's cache before a draw asks for them. `2` compiles every shipped program's parts, a long first compile that later runs take from the cache. `0` compiles only what draws and an earlier session's cache need |
| `prepare_shaders` | `2` | Prepares the shaders the game ships in its files and executables ahead of time, so the game's draws needn't make them and it stutters less. They are prepared again after ScarletNX, the GPU or its driver is updated. `0` (Off) makes each shader only when the game first draws with it. `1` (While playing) prepares them in the background, and the game uses them once all are ready. `2` (Before starting) prepares them behind a loading screen in the launcher theme's look, which also waits for the shader cache of earlier sessions, so an opening movie doesn't stutter. A key that types, an arrow or the keypad, a gamepad button other than Home, or a tap starts the game at once, and the rest is prepared while it runs. Esc twice quits (on Android, back opens the menu, whose Exit quits). F2 or a gamepad's Home opens the menu, and F11 or Alt+Enter switches fullscreen, without starting the game. The screen shows only when the wait passes a quarter second, its words are in English, and a timed run (`--seconds`) starts its clock after it |
| `compress_shader_cache` | `1` | `1` packs the shaders and pipelines saved from earlier sessions (`shader_cache/<id>.<driver>.vkshaders`) with zstd, about 70 shaders at a time: about a quarter of the space, a few milliseconds more to read when the game starts, and up to 7 ms on the thread that made the last of each 70 new shaders. `0` saves them as they are made. What is packed already is read either way |
| `compress_prepared_shaders` | `1` | `1` packs each shader `prepare_shaders` makes (`shader_cache/<id>.<driver>.vkshipped`) with zstd on its own: about a quarter of the space, about 50 microseconds more for each as it is prepared, and 15 the first time a draw uses it. `0` saves them as they are made. What is packed already is read either way |
| `startup_pipeline_seed` | `1` | With `prepare_shaders=2`, uses a compatible `GAME_data/pipeline-warmup/<id>.<driver>.vkshaders` seed when the local shader cache is absent |
| `quick_pipelines` | `0` | With `pipeline_libraries=0` and threaded Vulkan recording, `1` compiles temporary unoptimized draw pipelines and replaces them in the background. Draws wait for a usable pipeline |
| `nce` | `1` | On an AArch64 Linux host or Android 10 and later on arm64, `1` runs the game's 64-bit code natively on the host's CPU (native code execution), with the words that cannot run as they are patched: SVCs, the TLS registers, the counter registers, and the exclusives made ordered, as Eden patches them. The recompile then makes no code ahead of time. `0` recompiles the code. Other hosts, 32-bit games and, on Android, games of the 36-bit address space always recompile. The next recompile takes it ([NCE](../platforms/nx/nce.md)) |
| `jit_threads` | `0` | Threads compiling the game code the recompiler missed, which a thread waits for when it reaches it. `0` uses every CPU the game may run on but two, at most 4. They run below the game's threads; one more thread, at the game's priority, compiles only what a game thread is waiting for |
| `gpu_timestamp_source` | `2` | The time the game's GPU timestamps carry. 0 = when the GPU thread reaches them, so a frame's GPU time is how long this computer took to decode its commands. 1 = when the game submitted their commands, as a GPU that kept up would stamp them. A game that scales its resolution by its GPU time (one does, every frame) keeps its full resolution with 1 instead of shrinking it for time the renderer spends on the CPU. 2 = when this computer's GPU ran them (NVN games), as the console's GPU stamps them: such a game scales its resolution by the real load (Splatoon Raiders on an M2: 21 fps at its full size with 1, 35 at the size it chose with 2). It replaces gpu_timestamps, whose 1 every .ini had written (docs/DEPRECATIONS.md) |
| `precise_float` | `2` | Whether the GPU keeps each float add and multiply of the game's shaders rounded on its own, as the Switch does. On is exact. Off lets the driver fuse them into multiply-adds, which on macOS lets Metal's compiler optimize the shaders at all (MoltenVK makes each kept-apart operation a call it can't optimize across). Auto: off on MoltenVK and native Metal, on elsewhere. Changing it translates the shaders again |
| `shader_loop_limit` | `262144` | The iterations each pixel or vertex of the game's shaders may run in each loop before it is dropped. The game's own loops end long before; a loop that wouldn't (a bad translation, or the wrong inputs) otherwise holds the GPU until the driver resets it and the game stops with "the GPU device was lost". 0 = no limit. Changing it translates the shaders again |
| `amd_workarounds` | `1` | 1 = on an AMD GPU, each of the game's shader loops ends after 8192 iterations (Eden's count; a lower shader_loop_limit kept), compute programs' included, and a draw or dispatch of more than 67 million vertices or invocations is skipped: AMD's drivers lost the device in the loading screen and the plaza without them. 0 = shader_loop_limit applies as set and nothing is skipped. Changing it translates the shaders again |
| `pass_hoist` | `1` | Copies and layout changes that touch nothing an open rendering pass draws to or has read go in front of the pass instead of ending it. On a tiling GPU (Apple's) every pass end stores all its targets to memory and the next begin loads them again. 0 ends the pass for each, as before |
| `jit_region_instructions` | `0` | The most instructions one branch graph of missed code may hold when the JIT compiles it, so a huge function cannot stall the game for seconds; branches out of it resume through the dispatch table. `0` is up to 4096, a larger graph cut into regions of 64 |
| `jit_live_budget` | `0` | The instructions beyond the missed code itself (its callees) that a miss the game waits on discovers. The background queue keeps its larger budget. `0` is 64 |
| `jit_opt` | `2` | LLVM's optimization of the code the JIT compiles: `0` none, `3` the most, `s` or `z` the smallest, as `opt` takes them; another value, or none, is said in the log and compiles at `2`. An [AOT pack](aot-packs.md) built from the JIT cache needs it to match the recompile's. The next run compiles its JIT code again with it |

## On-screen controls

| Key | Default | Effect |
| --- | --- | --- |
| `touch` | `2` | The game's touch screen: `2` fingers and the mouse's left button, `1` fingers, `0` off. A 3DS game takes it too, for its bottom screen (`--touch=N`): one finger or the mouse at a time, the first pressed holding it until it lets go |
| `controls_<ID>` (ID one of `l`, `r`, `zl`, `zr`, `minus`, `plus`, `capture`, `home`, `l3`, `r3`, `dpad`, `stick_l`, `stick_r`, `a`, `b`, `x`, `y`) | empty | A control's place, written once it is moved or reset: `x y size`, its middle across the screen from 0 to 1 and its size in percent (50 to 200), as `controls_a=0.930 0.470 100` |
| `controls_<ID>_shown` | `1` | `1` draws the control, `0` hides it; written once it is shown or hidden |
| `keyboard_mouse_enabled` | `1` | Keyboard play, mouse aim and menu clicks. Physical controller activity takes priority while enabled. |
| `device_motion` | `0` (iOS `1`) | Use the phone's accelerometer and gyroscope for player 1 when no physical controller is connected. The game's own motion controls must also be enabled. |
| `mouse_aim` | `1` | 1 = the mouse aims as the controller's motion sensor does (the game's motion controls on) once a click in the window takes it; Free the mouse's key, the menu or another window lets it go |
| `native_mouse_camera` | `0` | 1 = the mouse turns the player's camera directly, like a PC game, instead of acting as the controller's motion sensor. Chosen before launch. 0 = the game's own camera code runs unchanged |
| `mouselook_sensitivity` | `100` | How far the native mouse camera turns horizontally, in percent: 100 = 0.06 degrees a count |
| `mouselook_vertical_sensitivity` | `100` | The native mouse camera's vertical turn, in percent of the horizontal one |
| `mouselook_screen_space` | `0` | 1 = the native mouse camera moves the same distance on screen on both axes at any tilt: the horizontal turn is divided by the cosine of the pitch, up to 3 times at the steep ends. 0 = equal degrees on both axes |
| `input_rate` | `100` | The rate the mouse and keyboard are collected at, in samples a second, between the display's passes. A higher rate lowers the mouse's latency, at a small CPU cost |
| `mouse_sensitivity` | `100` | How far the mouse turns the aim, in percent: 100 = 0.06 degrees of the controller's turn per count |
| `mouse_sensitivity_y` | `100` | The vertical aim's sensitivity, in percent of the horizontal one |
| `mouse_invert_y` | `0` | 1 = moving the mouse up aims down |
| `mouse_in_menus` | `1` | 1 = in the game's menus the mouse is let go and points: the menu's cursor follows it onto a button, a left click picks the button, the other mouse buttons press what they are bound to |
| `key_<ID>` | empty | The keys and mouse buttons that press a control, as SDL names them, a comma between two: W, Left Shift, Space, Mouse Left, Mouse Right, Mouse Middle, Mouse X1, Mouse X2, Wheel Up, Wheel Down. Empty = the default, None = no key |
| `menu_key_<ID>` | empty | The keys and mouse buttons that press a control while one of the game's menus is up (the left mouse button clicks there), named as for key_<ID>. Empty = the default, None = no key |
| `gamepad_menu_layout` | `0` | In detected game menus, swap A/B and X/Y. A visible A-button interaction guide swaps only A/B. Bottom confirms or interacts; outside these contexts gameplay keeps its map. |
| `controls` | `0` (Android `1`, iOS `1`) | The [on-screen controls](usage.md#on-screen-controls) shown |
| `controls_snap`, `controls_scale`, `controls_alpha`, `controls_rel_center`, `controls_dpad_slide`, `controls_haptics` | `0`, `50`, `50`, `1`, `1`, `1` | As [On-screen controls](usage.md#on-screen-controls) describes them. `controls_scale` runs from `0` to `100` for 50% to 150% |
| `controls_skin` | `line` | Their look: `line` or `yorha`, ScarletNX's own (white lines after libretro's flat retropad; the launcher's yorha theme on the controls); empty for the built-in one; or the path of a RetroArch overlay's `.cfg` ([skins](../../dist/controls/skins/README.md)) |

## Controllers

| Key | Default | Effect |
| --- | --- | --- |
| `gamepad_swap_ab` | `0` | `1` swaps a gamepad's A and B. `0` sends A, B, X and Y where the console's are. A 3DS game takes it too (the launcher passes it to `scarletnx-3ds` as `--gamepad_swap_ab=1`) |
| `gamepad_map` | none | The player's map over that, below. A 3DS game takes it too (`--gamepad_map=MAP`), Plus as Start and Minus as Select; a control sent to L3 or R3, which the 3DS has none of, sends nothing, and the log says so |
| `gamepad_deadzone` | `20` | The sticks' dead zone, in percent of their travel (`0` to `90`). A 3DS game takes it too, for its circle pad (`--gamepad_deadzone=N`) |
| `gamepad_rumble` | `100` | How strongly gamepads vibrate when the game asks, in percent. `0` is never |
| `gamepad_background` | `0` | `1` keeps gamepads playing while the window is not focused |
| `gamepad_joycon_pair` | `1` | `1` plays a left and right Joy-Con together, `0` separately. Restart the game after changing it |
| `gamepad_assign` | `0` | How controllers take players. `0`, manual: as each player's `gamepad_p<N>_device` names it, the next to connect where it names none. `1`, as a console's (Eden's Modern Console): each controller that connects takes the lowest free player, one that leaves keeps its player 45 seconds and takes it back when it returns, the game pauses once a player's controller has been gone 3 seconds (until it returns, or + is let go on another controller to go on without it), and a notice says each controller that joins or leaves, with its player ([Playing](usage.md#playing)) |
| `gamepad_p<N>_device` (N from 1 to 8) | empty | Player N's controller: empty takes the next to connect, else its SDL GUID as the log names it, `/2` after it for the second of two alike |
| `gamepad_p<N>_connected` | `1` | `0`: the game never sees player N. It always sees player 1, which the keyboard drives |
| `gamepad_p<N>_type` | `0` | The controller the game sees for player N: `0` as it is, `1` Pro Controller, `2` two Joy-Cons, `3` a left Joy-Con, `4` a right one |
| `gamepad_p<N>_swap_ab`, `gamepad_p<N>_rumble`, `gamepad_p<N>_map` | `-1`, `-10`, empty | Player N's own `gamepad_swap_ab`, `gamepad_rumble` and `gamepad_map`; at these values, every player's |

Steam Input: a game that Steam starts sees Steam's virtual gamepad in place of the controllers that Steam reads, and
that pad has no gyro. The runtime clears Steam's list (`SDL_GAMECONTROLLER_IGNORE_DEVICES`) before SDL starts. Each
player still plays on Steam's pad, so Steam's remaps apply, and the motion comes from the controller behind it. The log
says `input: motion from ... the controller behind Steam Input's virtual gamepad`. Steam sends a controller's gyro as
zeros while the game's Steam layout binds nothing to the gyro. In the layout, set Gyro Behavior to "As Mouse", with its
activation on a button that the game does not use.

## Shortcuts

The runtime's keys while a game plays. Each is a key as SDL names it (`F1`, `Pause`, `Return`, `Escape`, `A`), after
`Ctrl+`, `Alt+`, `Shift+` or `GUI+` for the modifiers held with it (`Ctrl+Shift+F12`); empty is no key. A key held with
Shift also does what the key alone is set to, unless a setting names it with Shift. A key two settings share does the
first's in this table, and the log says so. A name SDL doesn't know is refused, and the log says the key in effect.
F1's page in the game's menu lists them as they are set, and its **Shortcuts** page sets them: Enter on a row, then
the key (with its modifiers held); Esc cancels, Backspace puts the default back, and a key another row has is refused.

| Key | Default | Effect |
| --- | --- | --- |
| `hotkey_help` | `F1` | Shows the keys' help |
| `hotkey_menu` | `F2` | Opens and closes the game's menu; Back and a controller's Home open it too |
| `hotkey_screenshot` | `F3` | Takes a screenshot |
| `hotkey_fps_limit` | `F4` | Turns the FPS limit off and back on |
| `hotkey_thread_dump` | `F5` | Writes every thread's state to the log |
| `hotkey_showcase` | `F6` | Turns `showcase` on and off |
| `hotkey_save_state` | `F7` | Saves the game's state to the selected slot |
| `hotkey_load_state` | `F8` | Loads the selected slot's state |
| `hotkey_next_slot` | `F9` | Selects the next save state slot |
| `hotkey_tracy` | `F10` | Records a 60-second Tracy capture, in a build with `SNX_TRACY` |
| `hotkey_pause` | `Pause` | Pauses the whole game and resumes it |
| `hotkey_fullscreen` | `F11` | Switches fullscreen |
| `hotkey_fullscreen_2` | `Alt+Return` | A second key that switches fullscreen |
| `hotkey_stats` | `F12` | Turns `stats` on and off |
| `hotkey_capture` | `Ctrl+Shift+F12` | Captures the next frame with RenderDoc while RenderDoc is in the game (`renderdoc`) |
| `hotkey_mouse` | `Ctrl+G` | Lets the mouse go from a game that holds it (an Ounce game's Joy-Con mouse mode), and holds it again |
| `hotkey_quit` | `Escape` | Quits the game: a first press warns, and a second within 3 seconds quits |
| `hotkey_tv_mode` | `Ctrl+D` | Steps the TV mode round On, Off and Auto for the run, as the game's menu's **TV mode** row does; `docked` keeps the `.ini`'s choice |

## Network

| Key | Default | Effect |
| --- | --- | --- |
| `network` | `0` | `0` reports offline and lets the game reach only loopback, which is not a network sandbox. `1` uses the computer's connection, and the resolver blocks known console service domains. Local wireless works either way (`ldn`) |
| `lan_adapter` | empty | The network adapter the game's LAN play and local wireless use, with network on: empty or auto = the one the internet goes through; virtual = a ZeroTier, Hamachi or Radmin VPN adapter when one is up (else auto); an adapter's name (en0, feth1234, "ZeroTier One", a part of it) or its IPv4 address; all = auto's address, with the game's broadcasts sent on every adapter (experimental). The game's broadcasts go out on the adapter it uses, which the computer's own routing wouldn't do for one it doesn't route the internet through |
| `airplane_mode` | `0` | `1` is the console in airplane mode: offline whatever `network` says, no local wireless, as the game hears it, and in no Eden room |
| `ldn` | `lan` | Local wireless. `lan` is over the LAN with ldn_mitm's protocol, with another ScarletNX, a Ryujinx or a console running ldn_mitm: with `network=1` the console is the computer's address, with `0` it is `127.0.0.N`, one per ScarletNX on the machine, so two of them play together through loopback. `room` is through the Eden room `room` names, with the Edens and ScarletNXs in it. `off` is local wireless disabled, as the game hears it. Another word stops the game |
| `room` | empty | The Eden room `ldn=room` joins at start: `host` or `host:port` (`24872` without one); empty with `ldn=room`, or with a space in it, stops the game. The console is there as the user playing, by its nickname ([Users](USAGE.md#users)), at the address the room gives it (`192.168.x.y`), which nifm gives the game too, and the game's datagrams go through the room. A room with a password takes it from `users/online.ini` ([Folders](USAGE.md#folders)), a file only you may read (`chmod 600`, not checked on Windows) that holds `room_password=...` alone: another key or a section stops the game. A room that refuses stops the game and says why |
| `linksol` | `0` | 1 = online play on LinkSol (inkypaint): the console's server names resolve to linksol_server, the game's TLS trusts its CA, and the account and friend services sign in as linksol_user. Needs network=1, and the password: the launcher's, or linksol_password in users/online.ini |
| `linksol_server` | `"89.168.58.206"` | The LinkSol server: host or host:port (443 without one) |
| `linksol_nat` | empty | The second address Pia's NAT check reaches (nncs2). Empty: LinkSol's second address (145.241.167.178) with the default server, the server's own with another |
| `linksol_user` | empty | The LinkSol account's user name, the one the LinkSol Discord bot's /register gave |
| `linksol_dev` | `0` | 1 = LinkSol is a dev server (switchnet's scripts/dev-server.sh), not LinkSol itself: the game signs in with an account of this machine's own, which the dev server makes the first time (users/linksol-dev.ini holds it), and trusts linksol_ca_file instead of the SwitchNet Local CA. linksol_server is 127.0.0.1 unless set |
| `linksol_ca_file` | empty | With linksol_dev=1: the dev server's CA certificate, a PEM file (scripts/dev-server.sh env names it) |

## User

| Key | Default | Effect |
| --- | --- | --- |
| `user_uid` | empty | The console's user the game plays as, by its uid: 32 hex digits, as [Users](usage.md#users) lists them; empty is its `[user1]` (`Player` without one). A uid no user has stops the game. `user`, the user's number before it, is read while `user_uid` names none ([Deprecations](deprecations.md)) |

## Debug

| Key | Default | Effect |
| --- | --- | --- |
| `log` | `1` | Log detail. `2` logs everything, which adds runtime overhead |
| `log_max` | `16` | The game log's size in MiB, `1` to `1024`. Past it the log keeps the run's start and its last lines, saying so in the log and once over the game. The 5 last runs' logs are kept, the ones before this run's in `logs/` beside it |
| `emulated_cores` | `1` | `1` runs a guest thread only while it holds one of the console's cores, one thread per core at a time, in priority order. `0` runs every guest thread as soon as the host schedules it (`svcGetCurrentProcessorNumber` still answers the thread's core) |
| `auto_stub_ipc` | `1` | A service command the runtime doesn't know answers success, logged as `[undeclared]`, and a service it doesn't have answers every command that way. `0` answers them with the console's UnknownCommandId instead, which shows the gap where the game makes the call |
| `native_kbm` | `0` | 1 = an experiment: the console's own mouse and keyboard devices report the PC's (where the pointer is over the game's picture, its buttons, wheel and movement; the keys held), for a game that reads them itself |
| `discord_presence_status` | `1` | 1 = once a second, writes what the game shows (its scene, battle rule and stage) to `<game>.presence.json` beside the log, which the launcher reads for Discord's rich presence |
| `ui_census` | `0` | 1 = F9 writes every menu the game draws in that frame (its panes' names, places and text) to uicensus.txt in the game's folder, for mapping the game's menus |
| `hid_trace` | `0` | 1 = logs the game's calls to the controllers' service as they change (the motion sensors' settings, at rest or not), and player 1's motion samples around each change of its buttons or sticks |
| `kbm_trace` | `0` | 1 = logs each change of the buttons that the keyboard and mouse press, and whether a menu of the game is up |
| `mouselook_trace` | `0` | 1 = logs the camera's pitch and the game's camera fields every 20 updates while native_mouse_camera turns the camera |
| `mouselook_up` | `0` | The highest pitch native_mouse_camera turns the camera to, in degrees, from 1. 0 = the hook's own limit |
| `mouselook_down` | `0` | The lowest pitch native_mouse_camera turns the camera to, in degrees, to -1. 0 = the hook's own limit |
| `frame_trace` | `0` | 1 = installs the frame graph's hooks (inkypaint, Splatoon 3 12.0.1) and logs each frame's jobs and steps, with Smooth motion on or off |
| `render_hz` | `0` | Smooth motion's frames a second, from 60 to 240, in place of the one the FPS limit gives. 0 = the FPS limit's. A rate of 60 to 240 turns Smooth motion on |
| `camera_interpolation` | `1` | 0 = Smooth motion draws the camera of the last step, to compare with the interpolated camera |
| `frame_keep_alternation` | `0` | For a bisection: 1 = Smooth motion keeps the framework's half-rate render alternation and its vblank wait |
| `frame_no_gate` | `0` | For a bisection: 1 = the simulation runs on each frame Smooth motion draws, so the game runs fast. For looking only |
| `frame_plaza60` | `1` | 0 = Smooth motion leaves the plaza's own frame rate |
| `frame_no_gfx_hold` | `0` | For a bisection: 1 = GameGfx's visual-time counter advances on each frame Smooth motion draws |
| `frame_gate_allow` | empty | For a bisection: the gated jobs, a comma between two, that run on each frame Smooth motion draws. Empty: none |
| `frame_gate_extra` | empty | For a bisection: more jobs, a comma between two, that Smooth motion gates to the game's steps. Empty: none |
| `frame_max_steps` | `0` | For a bisection: the most simulation steps Smooth motion runs in a frame. 0 = no limit |
| `frame_logic_hz` | `0` | For a test: the game's clock runs at this many steps a second under Smooth motion (slow motion), from 1 to 59. 0 = 60 |
| `frame_actor_render` | `1` | 1 = Smooth motion runs the actors' frame setup on each frame it draws, with the actors' stateful callbacks at 60 Hz |
| `frame_model_interp` | `0` | 1 = Smooth motion interpolates the models' world transforms between steps, so characters move smoothly. Off by default: the player's hair then trailed the head while it moved, as the hair is simulated from the step's pose |
| `frame_anim_advance` | `1` | 1 = under Smooth motion, animations advance by the game time each frame shows |
| `call_trace` | empty | The seconds after which the call trace (inkypaint, Splatoon 3 12.0.1) starts to count the game's calls between functions. Empty: no trace |
| `call_trace_direct` | empty | With the call trace: the code ranges (hex lo-hi, a comma between two) that are compiled again so that their direct calls are counted too. Empty: none |
| `call_trace_range` | empty | With the call trace: the code ranges (hex lo-hi, a comma between two) whose functions it counts. Empty: all |
| `call_trace_objects` | `0` | With the call trace: 1 = counts the calls for each object they are made on |
| `rt_dump` | empty | A folder that receives the passes of one frame as pictures, with an index.txt (vk/rtdump.c). Empty: none |
| `rt_dump_at` | empty | The frame whose passes Pass dump writes. Empty: frame 1500. With a trigger, the frames to wait after it |
| `rt_dump_target` | empty | A trigger for Pass dump: the frame that first draws to this render target, as WxH[:format], or its GPU address in hex. Empty: none |
| `rt_dump_shader` | empty | A trigger for Pass dump: the frame that first draws with this shader's hash, in hex. Empty: none |
| `rt_dump_split` | `0` | 1 = Pass dump writes a picture after each draw of a pass, not only at the pass's end |
| `rt_dump_fill` | `0` | 1 = Pass dump fills each target with one color before the frame, so what a pass leaves unwritten shows |
| `rt_dump_tex` | empty | The textures Pass dump writes too, a comma between two: cube for the cube maps, then f and a VkFormat for the first 8 of that format at least 256 wide, then up to 8 texture addresses in hex. Empty: none |
| `structured_reconvergence` | `1` | 1 = on MoltenVK, programs whose lanes must reconverge are written structured, as MoltenVK reconverges at merges. 0 keeps their loops, to compare |
| `nx2_tensor` | empty | How the Ampere shader bridge takes a program's tensor core matrix multiplies (HMMA): empty refuses the program, which can take minutes to compile emulated. emulate emulates them, stub keeps the rest of the program and makes each D = C |
| `diag` | `0` | `1` saves the data of each new compute shader to `captures/compute`, and each new shader's snx-shaderc corpus entry to `captures/shaders`, for debugging |
| `vk_validation` | `0` | `1` turns on the Vulkan validation layer (`VK_LAYER_KHRONOS_validation`, from the Vulkan SDK or the distribution's validation layers package), which logs each misuse of Vulkan it finds. It slows the game down a lot. Without the layer installed the run only warns. `2` also turns on GPU-assisted validation, which finds out-of-bounds and unwritten descriptor accesses in shaders, and is slower again |
| `vk_pipeline_cache` | `1` | `1` keeps the GPU driver's compiled pipelines between runs, in `vk_pipelines.bin` of the game's shader cache. `0` neither reads nor writes that file, so every pipeline compiles again as in a first run, to measure one |
| `vk_mirror_past_limit` | `1` | `1` makes the GPU mirror of guest memory, where an Ounce game's programs read and write their storage, even where it is bigger than the device's maxBufferSize, as feat/ounce makes it: RADV (4 GiB) makes and runs it, though the validation layer calls it invalid. `0` makes it only where it fits; elsewhere the storage results land through the CPU, several times slower in one game. With `vk_validation` on it is made only where it fits, as the layer would report it. Temporary, to compare |
| `vk_api` | `auto` | The Vulkan version the renderer runs at. `auto` takes the device's, up to 1.3: a device that has only 1.2 runs the 1.2 way where it has the extensions 1.3 took in (`VK_KHR_synchronization2`, `VK_KHR_dynamic_rendering`, the extended dynamic state 1 and 2, `VK_KHR_maintenance4`, `VK_KHR_format_feature_flags2`, demotion, pipeline creation feedback and store op NONE), and is refused, naming what it lacks, where it has not. `1.2` runs the 1.2 way on a 1.3 device too, to test it there: those extensions in place of the 1.3 core, shaders in SPIR-V 1.5, no Vulkan Video decode (FFmpeg's decoder needs 1.3). The log says the way and why (`vk_api=1.2 runs the Vulkan 1.2 way on this 1.3 device`); any value but `auto` and `1.2` stops the game, naming it and those two |
| `native_astc` | `1` | `1` samples ASTC textures as the game's blocks where the GPU samples ASTC (most phone and tablet GPUs), in a quarter to a 36th of the memory. `0` decodes them to RGBA8 on the GPU, as on GPUs without ASTC (most desktop ones), to compare the two. On such a GPU `1` is a warning at start ([ASTC](../layers/gpu/astc.md)) |
| `native_bc` | `1` | `1` samples BC1 to BC7 textures as the game's blocks where the GPU samples BCn (desktop GPUs and some phone ones). `0` decodes them on the GPU, as on GPUs without BCn (most phone ones), to compare the two on a desktop GPU |
| `native_etc2` | `1` | `1` samples ETC2 and EAC textures as the game's blocks where the GPU samples ETC2 (most phone and tablet GPUs), in a quarter to an eighth of the memory. `0` decodes them on the GPU, as on GPUs without ETC2 (most desktop ones), to compare the two. On such a GPU `1` is a warning at start |
| `cpu_extensions` | `0` | `1` decodes LSE atomics, RCpc loads, and PAuth branches and signing with authentication off, as an Ounce game needs. It gives no pointer authentication protection. Recompile the game with the same value as each run |
| `slp_vectorizer` | `0` | `1` runs LLVM's SLP vectorizer, which packs scalar instructions into SIMD ones, in the recompile and the JIT; the next recompile and the JIT's next run take it. Off while LLVM 23 can break a module with it and stop the recompile (llvm-project issue 231525). LLVM Internals' `llvm_slp_vectorization` leaves it running |
| `fpsr_flags` | `1` | `1` keeps FPSR's cumulative flags (IOC, DZC, OFC, UFC, IXC and QC) as the console raises them, which costs every floating-point or saturating operation a test of its result. `0` keeps only the results exact; a game that never reads FPSR (few do) runs floating-point and saturating code faster. The next recompile and the JIT's next run take it |
| `abi_contract` | `0` | `1` reads the game's calls as following the AArch64 procedure call standard: the recompiler keeps the callee-saved registers in their host locations across a call and does not store the caller-saved ones that are dead after it. A checking mode in tests reports a function that does not preserve them. The next recompile and the JIT's next run take it |
| `volatile_memory` | `0` | `1` makes every load and store of the game's code happen exactly where the game has it. `0` lets LLVM merge two loads of one address, or a store and a load, between the game's barriers, as the console's memory model allows, which is faster. `1` finds whether a bug is one of those. The next recompile and the JIT's next run take it |
| `ir_stats` | `0` | `1` has a recompile's log (one not run with `-q`) count each code unit's IR as the recompiler emits it: functions and those whose registers were promoted, calls by kind, register stores and reloads around calls, lookups, polls and code checks, before LLVM's passes |
| `ir_dump_pc` | empty | The address in hex (`100000`) of a function the recompiler found: the recompile prints its leaders, where its flags come from, the registers it promoted and its IR before and after the promotion |
| `ir_branch_profile` | empty | Automatically uses a compatible profile installed under the game's data folder by `tools/merge_branch_profiles.py`. Set it to a file to override automatic selection or to `off` to disable weights. The next recompile and the JIT's next run take it |
| `aot_profile_tiers` | `0` | With `-O2` and an ELF `--layout` profile, `1` compiles ranked functions at `-O2` and other functions at `-O1` |
| `ir_branch_counts` | `0` | `1` instruments conditional branches in the hot functions listed by `-r --layout`. Collect a native ELF module with `tools/profile_game.py --branch-counts`, then recompile with counters off and the resulting `ir_branch_profile`. Counters change timings. Linux collection only |
| `gdb_jit` | `0` | `1`, with the GDB stub (`-S` or `-s`), hands the code the JIT compiles to GDB ([GDB](usage.md#gdb-linux)). GDB stops the game for each compile while it is attached, and each compile's object stays in memory for the run |
| `alias_pool` | `1` | `1` has a view of guest memory (MapMemory, MapProcessMemory, code memory's owner and slave) share its source's host pages, as the console's do, where the host's pages are 4 KiB (Linux and Android). `0` makes every view a copy, which reaches the source at its unmap or at a flushed line after the write, as hosts without a pool run (Windows among them): for tests of that path, and a diagnosis |
| `write_tracking` | `0` | How the runtime finds the guest pages written since the caches last looked ([Renderer coherence](../dev/architecture.md#renderer-coherence--lifetime)). `0` is the host's own: userfaultfd's write protection on Linux 6.7 and later, the reservation's write watch on Windows, page protection on the other hosts. `1` is page protection and the fault handler, as macOS, FreeBSD, Android and older Linux track (not on Windows, which says so at start). `2` is none: the caches compare guest memory's contents, to measure and test that path |
| `write_tracking_hot` | `0` | `1`, with page protection (`write_tracking=1`, or the host's own on macOS, iOS, FreeBSD, Android and Linux before 6.7), leaves a page the scans find written twice in a row writable, without its fault, and reports it written at each scan, for 32 scans; then it is protected again. A render target protects its pages again before each baseline, so its write-back keeps the GPU's pixels ([Renderer coherence](../dev/architecture.md#renderer-coherence--lifetime)). `0` protects every written page again at each scan. Nothing where userfaultfd or Windows' write watch tracks the writes, which say so at start |
| `memory_traps` | `0` | How the runtime traps guest memory the GPU owns until the CPU touches it ([GPU ownership](../layers/gpu/ownership.md#the-trap-model)). `0` is userfaultfd's minor faults where Linux has them, else page protection, which Windows uses with an exception handler; none yet on macOS and FreeBSD. `1` is page protection and the fault handler, as Android, Linux before 5.13 and Windows trap (Linux, Android and Windows only: elsewhere it says so at start). `2` is none: a GPU result lands in guest memory at its fence, to measure and test that path |
| `host_page` | `0` | The page size the runtime works in, in bytes: a power of two larger than the host's own, up to 1 MiB. `16384` or `65536` runs as a host with 16 or 64 KiB pages does, where views copy and a host page holds several guest pages ([PowerPC64](../hosts/ppc64.md#host-pages-larger-than-4-kib)). `0` is the host's own; any other value runs with the host's own too, said at start |
| `nce_foreign_scan` | `0` | Under NCE, the seconds between two looks at what of the host's process lies in the game's addresses and is not the game's (another owner's mapping over its memory, a run nothing maps), `1` to `3600`; each new finding is logged once. `0` is off: it looks only as the game's code starts and in a crash report ([NCE](../platforms/nx/nce.md#the-guests-addresses-moved-above-64-gib)). Each look reads `/proc/self/maps`, a few milliseconds |
| `gpu_page_check` | `0` | `1` counts the GPU's written pages (`gpu/maxwell/maxwell3d.c` and `write_pages.c`) and the renderer's pending results (`gpu/vk/pending_pages.c`), which the runtime counts by GPU page, by guest address too, and each lookup translates its range through the GMMU as well: the log warns of each write or result only that finds. Slow: for checking those tables |
| `draw_state_check` | `0` | `1` has a draw that keeps the last draw's shaders and pipeline make them again to compare, and the log names each difference (a register missing from a group, an input that is not compared). Slow: for checking what a draw keeps |
| `profile` | `0` | `1` writes `profile.txt` every 10 seconds. The CPU profiler is Windows only |
| `hooks` | `1` | `1` runs the native handler of each of the game's exported functions the runtime has one for (`hle/hook/hooks.hook`: the C library's `memcpy`, `memmove` and `memset`) instead of its own code. `0` runs every function's own code, to tell whether a problem comes from a hook ([Hooks](../platforms/nx/hooks.md)) |
| `hooks_off` | empty | The families of hooks (`hooks.hook`'s family lines, such as `libc`) whose functions run their own code, separated by commas or spaces, to tell which family a problem comes from. Empty, every family is on |
| `hooks_verify` | empty | The families of hooks whose pure hooks are checked on every call: the function's own code runs on copies of the memory it writes, then the handler on the game's, and the log names each call whose result, registers or bytes differ ([Hooks](../platforms/nx/hooks.md#verify-mode)). Slow: for checking a hook, never for playing |
| `shader_corpus` | empty | A folder that keeps each translated shader for `snx-shaderc`. With it every shader is translated, and none is kept for the next run |
| `sm86_dump` | empty | A folder that keeps the bytes of each Ounce program (SM86) the translator refuses, and of each block of shader memory with no whole program in it, for `tools/snx_sm86.c` (the game's own code: keep it local) |
| `gpu_trace_target` | empty | `address[:bytes]`: logs the clears and draws that write a render target starting in that GPU address range |
| `vk_gpu_profile` | `0` | `1` logs the GPU's time per rendering pass every 10 seconds |
| `vk_checkpoints` | `0` | `1` logs the work each queue reached when the device is lost (`VK_NV_device_diagnostic_checkpoints`). `0` makes the device without that extension, so a RenderDoc capture also replays on a driver that lacks it |
| `vk_memory` | `0` | How the GPU reads and writes guest buffers (vertices, indices, storage, the engines' results; [GPU ownership](../layers/gpu/ownership.md)). `1` copies them into the renderer's buffers when they change, and back. `2` reads and writes them where they are in guest memory (`VK_EXT_external_memory_host`; on Android without it, guest memory moves into AHardwareBuffers), as the console's GPU does: for a GPU that shares system memory; on a discrete GPU it goes across the bus, slowly, which still shows that the path is correct. `0` is `2` on a GPU that shares system memory, but never the moves into AHardwareBuffers, else `1`. A 3DS game takes it too (the launcher passes it to `scarletnx-3ds` as `--vk_memory=N`), for the board's RAM: `1` has the GPU work on a copy of it in its own memory, kept in step by page, `2` on the RAM in place, `0` the same choice by the device ([3DS](../platforms/3ds/README.md)) |
| `vk_buffer_stats` | `0` | `1` logs what the renderer copies between guest memory and its buffers |
| `nvn_storage_order` | `2` | How NVN draws that write storage buffers are ordered. `2` lets draws whose writable views cover the same buffer overlap, as NVN does until the game's own barrier, and puts the Vulkan barrier that barrier asks for at the next buffer use that depends on it. `1` puts it where the game's barrier is. `0` orders each such draw after the ones before it, as Maxwell draws are, to compare ([NVN storage ordering](../history/gpu-hotpath-bench.md#measure-nvn-storage-ordering)) |
| `vk_descriptors_mode` | `3` | `3`, Automatic, is `2` on a GPU that shares the system's memory (an integrated one, a phone's) and `0` on one with memory of its own, where heaps would write each draw's descriptors on the GPU thread and sets let the recording thread write them. `2`: graphics descriptors in heaps where the device has them, else buffers, else sets, and a heap draw whose resource cannot be encoded uses buffers or sets. `1` uses descriptor buffers where supported, else sets. Heap encodings, index tables and buffer descriptors stay unchanged until their frame retires. Compute keeps its own pools. With buffers or heaps in use, the guest fragment barriers that target/buffer tracking orders are skipped. `0` uses descriptor sets and every fragment barrier. See [descriptor measurements](../history/gpu-descriptor-bench.md) |
| `vk_record` | `1` | `0` records Vulkan commands on the GPU thread instead of a thread of their own |
| `compute` | `1` | `0` skips every compute shader dispatch |
| `vk_max_allocation_mb`, `vk_budget_mb` | `0`, `0` | A smaller cap on each Vulkan allocation and on the GPU memory the caches keep, in MiB, for testing. `0` is the device's |
| `renderdoc`, `renderdoc_frames` | empty | RenderDoc captures to that path's stem of the presents listed (`500,800`, or `45s` for the first after 45 seconds), and the capture key (`hotkey_capture`) or the game's menu's Capture frame captures the frame after the next present. RenderDoc writes a capture inside the present that ends it, and the game stops meanwhile (a minute for a frame of 1.4 GB): a notice over the game says so as the capture is asked or RenderDoc's program starts its own, the log says how long it has been writing every 5 s, and the log and a notice say how long it took, the file and its size once written, or that it failed. A game RenderDoc's own program started takes them and the presents listed too, its captures where that program keeps them when `renderdoc` is empty; F12 stays the stats' key |
| `tracy_profiler` | `0` | `1` starts the run with the Tracy client up, in a build with `SNX_TRACY` ([Profiling](../dev/development.md#profiling)): connect the GUI to `127.0.0.1:8086`. A capture and the GUI cannot both have the run |
| `tracy_sampling` | `0` | `1` starts the sampler at the first connection, for the trace's flame graphs |
| `tracy_port` | empty | The port the client listens on and the capture connects to, `1` to `65535`. Empty is one of the run's own, so an earlier capture or GUI on 8086 is not in the way |
| `tracy_capture_tool` | empty | The `tracy-capture` to start: a path, or a name on PATH. Empty looks beside the runtime, then on PATH |
| `tracy_open_trace` | `1` | `1` opens the trace in `tracy-profiler` when the run ends |

## Timed runs

The unattended runs' settings ([Run / diagnose](../dev/development.md#run--diagnose)): read from the command line as the
`.ini`'s are, `--key=value`, but in no section, so never written back.

| Key | Default | Effect |
| --- | --- | --- |
| `seconds` | `0` | The run ends after this many seconds; `0`, it doesn't |
| `frames` | `-1` | The run ends after this many presents; `-1`, it doesn't |
| `shot` | empty | Where the run's screenshots go: the path's stem |
| `shot_every` | `0` | A screenshot every this many presents; `0`, at the end only |
| `press_len` | `300` | How long a scripted press is held, in ms |
| `script` | empty | The scripted input: `when:buttons`, a comma between two, when in ms or a present's number and `f` (`300f`) |
| `input_record` | `0` | The game's slot player 1's input is recorded to as it runs, `1` to `9` (`0`, none): `tas/<id>.<slot>.snxtas` in the game's folder, replaced, a line `frame:buttons:lx,ly,rx,ry` each present the input changed (frame the presents since the game's start, buttons in hex as the script's) |
| `input_replay` | `0` | The game's slot whose recording is played as player 1's input present by present, `1` to `9` (`0`, none): neutral before its first line, the controls again at the present after its last line's |
| `swkbd_text` | empty | The text the software keyboard answers instead of asking (shorter than the game's minimum: cancelled) |
| `pause` | empty | Pauses of the whole game, a comma between two: `at:length` pauses it at that many ms of the scripted input's clock for `length` ms, and logs whether guest memory changed while it was paused |
| `state_save` | empty | Save states the run writes, a comma between two: `at:slot` saves to that slot at that many ms of the scripted input's clock |
| `state_load` | empty | Save states the run loads, a comma between two: `at:slot` loads that slot at that many ms of the scripted input's clock |
| `state_check` | empty | Save state round trips, a comma between two: `at` saves the game into the check slot at that many ms of the scripted input's clock, loads it back at once, and logs whether guest memory and guest time came back the same |

## 3DS driver

`scarletnx-3ds --key=value` ([3DS](../platforms/3ds/README.md)), in no section of the game's `.ini`.

| Key | Default | Effect |
| --- | --- | --- |
| `ctr_ipc_trace` | `0` | `1` logs each service request the 3DS game sends, its service and header, in the order sent |
| `ctr_svc_trace` | `0` | `1` logs each SVC the game makes that answers a failure (`r0` with its top bit set), `2` every SVC, with the thread, its pc and `r0` to `r3` before and after |
| `ctr_gpu_trace` | `0` | `1` logs each GX command the game queues, and each framebuffer swap the display takes or drops, and why |
| `ctr_uds_trace` | `0` | `1` logs each local wireless packet of the game that goes through an Eden room ([local wireless](../platforms/3ds/README.md#experimental-local-wireless-over-rooms)): its direction (sent, received, delivered), the time, its size and its first 96 bytes in hex |
| `ctr_jit_trace` | `0` | `1` logs each block the runtime compiles while the game runs (the static module lacked it), Thumb ones with the pc's low bit set as the hints file writes them |
| `ctr_auto_stub_ipc` | `1` | `1` answers success to a command of a 3DS service the runtime doesn't know, and has a stand-in answer each command of a service it doesn't have, each logged the first time, as `auto_stub_ipc` does for a Switch game. `0` stops the run at the first, saying which, but for the services `--ipc-stubs` names |
| `ctr_script` | empty | The game's scripted input (`--script=` too): `when:buttons`, a comma between two, when in ms from the start and buttons in hex as `hid:USER`'s pad has them (1 A, 2 B, 4 Select, 8 Start, 10 Right, 20 Left, 40 Up, 80 Down, 100 R, 200 L, 400 X, 800 Y), each held for `press_len` ms |
| `ctr_separate_windows` | `0` | `1` gives the top and bottom screens a window each, each screen filling its own, instead of the top screen above the bottom one in one window |
| `ctr_top_resolution` | `1` | The scale of the top screen's 3D rendering, 1 to 16: `1` is the console's 400x240, `2` 800x480; the screen is scaled to its window |
| `ctr_bottom_resolution` | `1` | The same for the bottom screen: `1` is the console's 320x240, `2` 640x480 |

## Vita driver

`scarletnx-vita --key=value` ([PS Vita](../platforms/vita/README.md)), in no section of the game's `.ini`.

| Key | Default | Effect |
| --- | --- | --- |
| `vita_hle_trace` | `0` | `1` logs each call of an imported function the runtime doesn't implement, `2` every call, with its thread, `r0` to `r3` and its result |
| `vita_jit_trace` | `0` | `1` logs each block the runtime compiles while the game runs (the game's module lacked it), Thumb ones with the pc's low bit set as the hints file writes them |
| `vita_gxm_trace` | `0` | `1` logs each scene, draw and display queue entry the game makes through sceGxm |
| `vita_shader_corpus` | empty | A folder the runtime writes each GXP program it translates to, with what it was translated for, as `<hash>.gxp`, which `tools/snx_vita_usse.c` translates again (the game's own code: keep it local) |
| `vita_script` | empty | The game's scripted input (`--script=` too): `when:buttons`, a comma between two, when in ms from the start and buttons in hex as SceCtrl has them (1 Select, 8 Start, 10 Up, 20 Right, 40 Down, 80 Left, 100 L, 200 R, 1000 Triangle, 2000 Circle, 4000 Cross, 8000 Square, and the left stick pushed all the way: 1000000 right, 2000000 left, 4000000 up, 8000000 down), each held for `vita_press_len` ms |
| `vita_press_len` | `300` | How long each press of the script is held, in ms (`--press_len=` too) |
| `vita_shot_every` | `0` | With `--shot=PATH`, also a screenshot every this many vblanks (60 a second), `PATH_0000.ppm` on; `0`, only the last frame's |
| `vita_lockstep` | `-1` | From this import call on (`0` is the first), every instruction group of the game also runs in Unicorn, and the first difference in registers, flags or written memory stops the run with both states ([Checking the CPU backend](../platforms/vita/README.md#checking-the-cpu-backend)). Only in a build configured with `-DSNX_VITA_LOCKSTEP=ON`: another build says so at start. `-1` is off |
| `vita_lockstep_steps` | `0` | With `vita_lockstep`, how many instruction groups are compared before the game runs on without Unicorn. `0` has no limit |

## Launch

The launcher's own settings, and the recompiler's, which the launcher and the driver pass on as `--key=value`
([Usage](usage.md)): the launcher's Settings > Launch.

| Key | Default | Effect |
| --- | --- | --- |
| `gdbstub` | `off` | `on` starts the game with the GDB stub on port 1234 ([GDB](usage.md#gdb-linux)) |
| `tmpfs` | `off` | `on` extracts to tmpfs, in memory (the temporary folder's `scarletnx/work/<title ID>`), which the game reads its RomFS from (`--tmpfs`) |
| `extract` | `off` | `on` extracts a dump's ExeFS and RomFS into its game's folder (`--extract-container`). Off, the game reads them from the dump |
| `java_home` | empty | The JDK, 21 or later, that Android apps run on: the folder that holds its `lib/server` (`bin/server` on Windows). Empty is the one the build found; set, the launcher gives it to `scarletnx-android` as `--java-home` |
| `tracy_capture` | `off` | `on` records Switch runs to `captures/` beside the game and opens the trace in the profiler when the run ends, in a build with `SNX_TRACY`; `tracy-capture` must be on PATH. Off, the client does not start, and F10 starts a 60-second capture |
| `opt` | `2` | LLVM's optimization of the game's code when it is recompiled (`-O`): `0` none, `3` the most, `s` or `z` the smallest. A game made already keeps its code until it is recompiled |
| `llvm_batch` | `full` | What LLVM runs over each code unit once its functions are cleaned, when the game is recompiled: `full`, the passes of the optimization level; `ipo`, only inlining and a cleanup after it, which recompiles in about two thirds of the time for slightly bigger code, up to a third faster or slower than `full`'s. Not at `-O0` |
| `aot_threads` | `0` | The threads compiling the game's code when it is recompiled (`--jobs`): `0` is one for each of the computer's processors that the memory has room for |
| `unit_instructions` | `90000` (Android `20000`, iOS `20000`) | The instructions a code unit takes, whole functions at a time, when the game is recompiled (`--chunk`). Each is compiled on its own, and a smaller one takes less memory at once, which a phone needs |
| `fast_pipeline` | `1` | At -O2, the recompiler's own short list of LLVM passes in place of LLVM's -O2 pipeline: half the compile time, and code that ran as fast or faster in its tests. Off, LLVM's -O2 as it is. A game made already keeps its code until it is recompiled |
| `big_function` | `4000` | Functions of more instructions than this are optimized at O1 when the rest is optimized more, each in a unit of its own: LLVM's O2 passes (value numbering, the SLP vectorizer) take time that grows faster than a function's size, and a handful of giant functions took a quarter of one game's compile. With `fast_pipeline` on or `llvm_batch` at `ipo`, which run none of those passes, such a function keeps the level and is only compiled on its own, among the first. 0 = every function at the optimization level, in the units of the others |
| `unit_cache_gb` | `0` | The most the cache of compiled code units may hold, in GB (`units/` of the cache folder): past it the units reused longest ago are removed. `0` is no limit. The cache always leaves a tenth of its disk free, at most 10 GB |

### LLVM Internals

Every pass of LLVM's pipelines can be turned off for the game's code, `llvm_pass_<pass>=0`, and each option LLVM's C
API sets on the pass builder and the target machine set, `llvm_<option>=N`. `scarletnx --settings=recompile` lists
them all, as the launcher's LLVM Internals page shows them: the passes are those the build's LLVM prints for each
level. These have names of their own in the launcher:

| Key | Default | Effect |
| --- | --- | --- |
| `llvm_pass_instcombine` | `1` | Instruction combining: combines instructions into fewer, simpler ones |
| `llvm_pass_inline` | `1` | Inlining: inlines calls into their callers |
| `llvm_pass_sroa` | `1` | Scalar replacement of aggregates: splits stack objects into values kept in registers |
| `llvm_pass_gvn` | `1` | Global value numbering: removes redundant computations and loads |
| `llvm_pass_simplifycfg` | `1` | Control flow simplification: merges, removes and simplifies basic blocks |
| `llvm_pass_loop_unroll` | `1` | Loop unrolling pass: unrolls loops with known trip counts |
| `llvm_pass_loop_vectorize` | `1` | Loop vectorization pass: vectorizes loops with SIMD instructions |
| `llvm_pass_slp_vectorizer` | `1` | SLP vectorization pass: packs independent scalar instructions into SIMD ones |
| `llvm_pass_licm` | `1` | Loop invariant code motion: hoists computations that do not change across a loop out of it |
| `llvm_loop_vectorization` | LLVM's own | Whether the pipeline vectorizes loops (`LLVMPassBuilderOptionsSetLoopVectorization`) |
| `llvm_slp_vectorization` | LLVM's own | Whether the pipeline packs scalar instructions into SIMD ones (`LLVMPassBuilderOptionsSetSLPVectorization`) |
| `llvm_loop_unrolling` | LLVM's own | Whether the pipeline unrolls loops (`LLVMPassBuilderOptionsSetLoopUnrolling`) |
| `llvm_fast_isel` | LLVM's own | Whether code generation selects instructions with FastISel, quicker and worse (`LLVMSetTargetMachineFastISel`) |
| `llvm_global_isel` | LLVM's own | Whether code generation selects instructions with GlobalISel (`LLVMSetTargetMachineGlobalISel`) |
| `llvm_inliner_threshold` | LLVM's own | How large a function the inliner inlines; LLVM picks one for the level until it is set (`LLVMPassBuilderOptionsSetInlinerThreshold`) |
