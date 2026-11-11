# Native Metal renderer

The native backend is experimental and currently opt-in on Apple silicon macOS. Select **Metal (experimental)**
in the launcher's Graphics settings, or run the game with `--renderer=1`. `--renderer=0` selects Vulkan/MoltenVK.
Backend changes require restarting the game. Unsupported operations stop the run with a diagnostic.

Build with the `macos` preset. `SNX_METAL=ON` enables Objective-C and the pinned SPIRV-Cross static libraries;
`SNX_METAL=OFF` keeps the Vulkan-only build. Utility MSL is embedded in the executable. No external `.metal` file
or MoltenVK library is required by the native path. Maxwell programs pass through the shared SPIR-V translator,
SPIRV-Cross emits MSL, and Metal owns the device, resources, pipelines, encoders and presentation.

`metal_cache_mb` caps cached surface allocations (512 MiB by default). Upload command buffers have a 32 MiB batch
budget, at most six submissions are in flight, and large texture uploads/readbacks use bands. Small mip uploads
share a batch instead of submitting a command buffer per mip. The surface table holds 4,096 entries within the
same byte budget, preventing small mip and face targets from exhausting the old 1,024-entry table. Shader, pipeline,
sampler and texture-view caches have fixed entry limits. Pending storage results retain at most 64 MiB of upload
pages before a readback drains them. Immutable vertex and index snapshots have a separate 96 MiB cache.
Framebuffer feedback snapshots have a 64 MiB cache and a 32 MiB submission limit; larger individual copies wait.
Readbacks reuse three private intermediate buffers, each capped at 32 MiB, separate from live upload pages.
These limits cover renderer resources; guest memory, game code, file mappings,
the Metal compiler and driver allocations are separate. Use process memory measurements as well as the renderer's
allocation log when investigating swap.

The opening landscape's active surfaces do not fit the former 256 MiB budget. That budget repeatedly evicts and
reloads them; a measured 120-frame interval uploaded about 9 GiB. Use **Metal surface cache → 512 MiB** in the
launcher, or `--metal_cache_mb=512`, including in existing configurations that explicitly saved `256`. A larger
cache remains bounded; it does not remove limits on submissions, uploads, shader/pipeline entries or geometry.
Automatic shader math permits fused arithmetic on Metal. Exact math remains available through `precise_float=1`.
Asynchronous pipelines (`async_pipelines=1`) permit at most two outstanding render-pipeline compilations; new
pipeline draws wait to appear until their compilation finishes. First-run compilation and scene loading can
still cause stutter.

Completed command-buffer GPU execution times are accumulated per presented frame and feed the engine's existing
dynamic-resolution controller. Enable `dynamic_resolution=1` to use it; the minimum scale and target FPS retain
their existing settings. Timing collection does not wait for the GPU or include CPU frame pacing. This is frame
duration feedback, not the guest's individual GPU timestamp reports.

GPU/CPU mapping changes drain overlapping results and invalidate cached images before their old backing is
replaced. Submission completion publishes results and releases only through the contiguous completed prefix.
Sampling BGRA and sRGB targets reuses the rendered allocation with a view instead of uploading stale guest bytes.
Depth comparisons of ordinary color textures are lowered through the shared shader comparison path, and sampler
function changes select a new shader variant. A shadow instruction with sampler comparison disabled uses LEQUAL,
matching the existing Vulkan path, rather than Metal's Never comparison.
Framebuffer sampling uses immutable pre-draw snapshots, including depth attachments; Apple documents current
depth-attachment sampling as undefined in [Bring your Metal app to Apple silicon Macs](https://developer.apple.com/videos/play/wwdc2020/10631/).

The GPU integration test uses synthetic programs and guest memory, without game assets:

```sh
cmake --preset macos -B build/macos -DBUILD_TESTING=ON -DSNX_TEST_METAL=ON
cmake --build build/macos --target snx-test-metal -j 2
MTL_DEBUG_LAYER=1 build/macos/src/nx/snx-test-metal
```

A sandbox without GPU access returns skip code 77. Run on the real Apple GPU to validate results. Tests compare
compute output, draws, texture channel views, write masks, signed viewports, visibility counts, surface layouts,
DMA, packed depth/stencil, cubemap target aliases, GPU index conversion, dependent compute dispatches,
resets during pipeline compilation, cropped/flipped frames, signed-viewport culling, GPU mapping replacement,
framebuffer feedback, BGRA/sRGB target views, color/depth comparison sampling, large staging bands and cache pressure.
Game probes must also inspect captures:
a successful build and synthetic tests do not establish game compatibility or sustained 60 fps.

Remaining compatibility work includes indexed texture arrays, storage-image views, multisampled and layered guest
targets, geometry/tessellation/transform feedback, VIC/NVDEC transfers, some sampler modes, and indirect commands.
The native path does not yet implement the Vulkan backend's persistent shader preparation/cache or GPU timestamp
queries. Vulkan remains the default until game captures and sustained gameplay measurements justify changing it.

## M2 opening-scene verification

On the 8 GB M2, the native window with the FPS overlay, `resolution=1`, handheld mode, a 512 MiB cache and
asynchronous pipelines completed a 90-second run. Late five-second samples on character selection were approximately 59–60 fps;
peak process footprint was 3.14 GB and the process reported zero swaps. The 3,920 total frames include loading
and first-use compilation, so their average is not steady landscape performance. GPU API validation was off for
this measurement; a separate 60-second windowed validation run and the synthetic GPU suite also completed.
The 256 MiB comparison repeatedly evicted the landscape's working surfaces and was substantially slower.
The opening landscape transition still has loading and upload stalls. These late samples do not establish 60 fps
through that transition or during later gameplay. A later 60-second pass with upload batching, the enlarged entry
table and a 512 MiB budget produced 2,401 frames, late samples of 56–59 FPS, a 3.17 GB peak footprint and zero
reported process swaps. These remain character-selection samples. Local Vulkan comparisons also expose incorrect
landscape lighting on Metal, present in the saved pre-pass baseline. Exact shader math and synchronous pipeline
compilation did not remove it. Correct lighting and sustained landscape performance remain open verification work.

The updated packaged runtime completed a further 60-second windowed probe with dynamic resolution enabled:
2,568 frames including loading, late character-selection samples of 60 FPS, a 3.18 GB peak process footprint,
and zero reported process swaps. Two consecutive 45-second API-validation probes of the final sampling changes
also completed. The opening landscape still showed roughly 11–16 FPS in five-second samples during loading and
transition, with incorrect lighting. These measurements do not satisfy the landscape 60 FPS target.
