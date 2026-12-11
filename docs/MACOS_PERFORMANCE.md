# Raiders on Apple silicon

Keep `resolution=1` and the selected dock mode when comparing runtime changes. Lower render scales currently
have separate correctness problems. A benchmark that reduces the output dimensions does not establish a runtime
speedup at the original quality.

## Readback costs

The M2 has unified memory, but the current MoltenVK path copies guest buffers and has no guest ownership traps.
`vk_own_publish` therefore lands a published result immediately. Two paths made the recording thread wait for the
GPU unnecessarily in the opening 3D sequence:

- Every counter release published each dirty pitch-linear lighting target separately. Independent targets now use
  the existing graphics-image output queue. Their copies are recorded together and land before the release becomes
  visible to the CPU. Overlapping targets keep ordered publication. Physical aliases are checked by that queue.
- The tensor-upscaler stand-in published its whole output after each dispatch. On the M2 test, the input was
  2560×1440 and the output 3840×2160. A compatible output now has a render-target identity. Later texture binds,
  copies and presentation use the image directly. The existing bilinear operation and sRGB decode are unchanged.
  Unsupported layouts retain publication. This does not implement the game's tensor-core reconstruction.

The compatibility controls `SNX_SERIAL_LINEAR_READBACK=1` and `SNX_UPSCALE_READBACK=1` restore those respective old
paths for comparisons. They are developer diagnostics, not performance settings for players.

The GPU profiler uses 4096 timestamp queries per pool on MoltenVK. The M2 driver rejected the former 8192-query,
65536-byte counter sample buffer and emulated timestamps, producing zero duration for rendering passes. Reducing
the pool retains real pass timings. Runs without `vk_gpu_profile` pay no timestamp-query cost.

## Verification

Build with `BUILD_TESTING=ON` and `SNX_TEST_VULKAN=ON`. `vk_image_out` and `vulkan_release` check queue ordering,
deferred visibility, physical aliases and newer CPU writes. `vulkan_linear_readback` uses the real GPU to check
independent target pixels, storage-output promotion, direct sampling, full output dimensions and sRGB decoding.
The headless executable must have `libMoltenVK.dylib` beside it on macOS.

For game measurements, clone the extracted data with APFS clones, copy the save into an isolated `.scarletnx/save`,
and run the copied runtime from `.scarletnx/recompiled/<title>/`. Do not benchmark against the player's live save.
Use the same snapshot and input sequence for both paths, warm shader caches, and run sequentially. Inspect captures
as well as frame counts: a black or incomplete frame can be fast. CPU stack samples and GPU profiling runs locate
stalls; final FPS comparisons should disable profiling and avoid concurrent builds.

## Native Metal assessment

The supplied LinkSol-Citrosis checkout contains OpenGL, Vulkan and null renderers. Its macOS Vulkan surface uses
`VK_EXT_metal_surface`, with MoltenVK-specific device handling. Linking the Metal framework does not make it a
native Metal renderer. No native Metal renderer was found to transplant.

Inkypaint's `Renderer` table is the integration boundary for a future backend. Its current GPU architecture can
be reused in these areas:

| Area | Reusable work | Work a Metal backend still needs |
| --- | --- | --- |
| Switch 2 front end | NVN2 replay, Ampere decoding, draw state and resource descriptors | Audit assumptions about Vulkan barriers and pending results |
| Shaders | Ampere-to-SPIR-V translation and existing shader semantics | SPIR-V-to-MSL compilation, binding remapping, argument buffers and cache compatibility |
| Textures | Format and layout descriptions, GPU conversion algorithms | Metal textures, views, residency, format fallbacks and translated conversion kernels |
| Commands | Front-end jobs and draw/dispatch descriptions | Render, compute and blit encoders, pipelines, encoder transitions and ordering |
| Memory | Guest address space, CPU write tracking and ownership rules | Shared Metal buffers, lifetime management, alias hazards and CPU visibility |
| Display | Window sizing and pacing policy | CAMetalLayer drawables, completion events, presentation and captures |

An incremental approach is to validate Metal shared-buffer interop first, then a separate backend with clear,
triangle and compute pixel tests, followed by Raiders' actual shader and resource workloads. A renderer that only
clears a window must not be exposed as a playable backend. The readback fixes above are useful to either API.

Metal can wrap page-aligned host memory without allocating new backing through
[newBufferWithBytesNoCopy](https://developer.apple.com/documentation/metal/mtldevice/makebuffer(bytesnocopy:length:options:deallocator:)).
[VK_EXT_metal_objects](https://docs.vulkan.org/features/latest/features/proposals/VK_EXT_metal_objects.html) also
provides Metal buffer import/export for an intermediate interop experiment. Neither facility by itself implements
guest synchronization or removes the need to validate rendering correctness. A complete native Metal renderer is
not implemented by these changes.
