# Inkypaint nxnative Windows handoff

Updated December 13, 2026.

## December 13, 2026 (RADV renderer follow-up)

The [Splatoon 3 game note](dm/games/0100C2500FC20000/README.md#radv-ink-re-entry-and-decals-current)
records the repro and what remains open. The offline range run showed the squid at the surface with a
wake after leaving and re-entering ink. It also reproduced the black plaza decals. The run logged
no readback for the swimming texture and skipped no shader programs, so neither path explains this
reproduction. The match menu and locker screenshots were not reproduced during the offline route.

The worktree fixes a read-only depth pass surviving a descriptor-cache hit, reads the requested
texture mip and array layers on the CPU, and includes storage layout in the texture cache key. The
readback uses a transfer fence so a concurrent guest waiter keeps its own frame fence. Inline
uniform shadows now restart when the submission changes, which prevents a new draw using the old
submission's transforms or material data. The PC suite passed on the RX 5600 XT with the prepared
Splatoon shaders, including the nonzero mip and array-layer readback and the two-submission uniform test.

The December 5 runner showed the squid submerged in the comparison frames and the black decals
already present. The pre-fix runner showed both artifacts even with dynamic uniform bindings
disabled and the aspect ratio locked to 16:9. With the uniform shadow fix, the squid submerged
again on the offline range route. The black plaza decals remain visible.

The RX 5600 XT exposes a compute queue family that can present to the window. The renderer now
uses it for presentation while graphics still performs the blit. In the offline plaza test,
recording fell from 21.48 ms to 18.23 ms across four 120-frame windows. Frame time stayed near
33.3 ms. The two runs used the same binary and copied saves and pipeline caches. The shared-queue
comparison sets `DM_PC_SHARED_PRESENT_QUEUE=1`.

`DM_PC_CAPTURE_MISSING_SHADERS` can name an existing directory to capture guest shader stages
that miss the SPIR-V cache. The December 13 player logs still show missing keys while the offline
route produced no captures. The AppImage for this pass is
`.linux-build/Inkypaint-x86_64-radv-renderer.AppImage`.

## December 13, 2026 (tester) — running the game from the worktree

The agent can now build and run the game itself: `dm/pc` builds incrementally in the prepared game
folder (`pc/build`, one changed engine file plus a link, about a minute) and the recorded route in
`.linux-build/perf` drives city -> Equip -> weapons range with scripted painting and swimming.

- **`shader_spilling_rate=2` is back on for every driver.** Turning it off for RADV (an Intel ANV
  workaround) was the last change before ink swimming was reported broken, and an A/B run of the
  `shoot-refill` route with and without it shows the same swimming frame, so it is restored rather
  than replaced. `DM_PC_NO_SPILLING_RATE=1` asks for the driver default.
- **What the recorder spends, measured:** of a 5.1-8.8 ms frame recording, `desc` 1.2-1.4 ms, `tex`
  0.4-1.4 ms, the rest of `cb_prepare_draw` 0.3 ms; by opcode `draw_idx` 4.9 ms for ~277 draws while
  every bind and state record is under 0.3 ms. Inside a draw the driver's `vkCmdDrawIndexed` is 0.5
  us; the bulk of that average is `cb_maybe_split` (3.1 ms a frame) waiting in `vkQueueSubmit` for the
  previous present to finish.
- New log fields: `ops(ms/submit ...)=[draw_idx=... tex=... state=...]` per record opcode and
  `emit(ms/submit N draws)=...` for the driver's draw calls, plus `split=` for the split submit.
- **Ink state is still broken; handed off (December 13, late).** The player reports that ink
  swimming is wrong *after spending a while out of ink and then re-entering it* (a battle, squid at
  the ink surface instead of submerged, with the ink wake still playing). It is not reproduced by
  the offline `shoot-refill` route: frames 2030/2200/3200/4800 show the squid swimming in ink with
  the spilling override on and off, so the scene that shows it needs a battle. Tried and ruled out
  so far: `shader_spilling_rate` (A/B, identical frames, restored to on); the flush gate below (a
  plausible cause, kept because it is right, but it did not fix what the player sees). Untouched
  candidates, in the order to check them, are listed under "Where to look next for the ink state".
- **Ink state change kept anyway:** a memory-pool flush now replaces only images whose
  contents came from guest memory (`CachedTexture::guest_sourced`, cleared by a render pass, a copy
  into the image, a clear or a compute write). Before, the flush after each frame's uniform and
  vertex writes re-uploaded stale guest bytes over Splatoon 3's ink map, which the game reads back
  for the player's swim state, so re-entering ink after a spell out of it could leave the state
  wrong. `WriteTexels`/`FlushTexels` still mark a texture guest-owned.
- **Open:** decouple the record thread from the present (a second queue for present, or a mutex
  around the queue calls rather than waiting for the present to complete), then re-measure in a
  battle; splits are not worth removing on their own (recording 7.0 -> 3.5 ms but the frame time did
  not improve).

### Where to look next for the ink state

What the game does: Splatoon 3 paints its ink map into R8 render targets (the log's `[TEX-R8/LIN]`
entries are eight `3200x120` strips covering a `3200x960` map) and its own logic then reads that map
on the CPU to decide whether the player is in their ink (swim) or in the enemy's. Everything the port
does between "the GPU painted" and "the game read it" is therefore in the swim state's path.

Search a player log for these first; each is a place the guest can be left with stale ink bytes:

1. `[PC Vulkan] ReadTexels on 0x… has no uploaded image …, the guest keeps its own bytes` — thrown by
   `VulkanNvnEngine::on_texture_read_texels` when the cached image is missing or `uploaded` is false.
   The readback is dropped, so whatever the game reads afterwards is its own old copy. `DM_PC_LOG_READBACK=1`
   traces the readback path; check whether the ink map's address appears.
2. The same function copies only mip 0, layer 0 of the first color aspect after `wait_graphics_idle()`.
   `wait_graphics_idle()` covers work already *submitted*, not a split part still being recorded on the
   submit thread, so a readback issued between the game's report counter and the frame's submit can
   copy the previous frame's ink. Compare the ink map's guest bytes before and after a paint frame.
3. `on_memory_pool_flush` / `drain_pending_flushes_locked` (with `CachedTexture::guest_sourced`) — the
   only path that replaces a cached image from guest memory. If the ink map ever ends up
   `guest_sourced` (an upload, `WriteTexels`, `FlushTexels`), a later flush replaces painted ink.
   Confirm with a breakpoint or an added log line at that call for the ink map's address.
4. `register_texture`'s dirty slots (`dm/pc/aot/runtime/nvn_texture.cpp`) and `nvn_texels.cpp`'s
   `nvnTextureReadTexels` / `nvnTextureInvalidateTexels` (which call `on_texture_read_texels`) — verify
   the game actually uses these for the ink map rather than a buffer the GPU wrote with a copy
   (`cb_copy_t2b`) into a CPU-visible pool; the latter publishes at fence completion and has its own
   history ([Texture readbacks published before CPU-visible events](docs/reference/nvn-objects.md#texture-readbacks-published-before-cpu-visible-events)).
5. `same_submit_counters_`, `cb_reset_counter`, `cb_report_counter`, `invalidate_known_counters` — the
   game brackets its own counters around ink passes; a counter read that returns the wrong value makes
   the game take its "no ink here" branch.

How to reproduce and measure without a second player: run the recorded route and script the sequence
the player describes. Buttons are raw Switch HID bits in `DM_PC_INPUT_SCRIPT`
(`start-end:hex[:lx:ly:rx:ry]`): A `0x1`, ZR `0x200`, **ZL `0x100`** (swim). `cpu-shoot-refill-route.txt`
already alternates ZR and ZL; to test the reported sequence, paint, walk out of the ink for two or
three seconds, then hold `0x100` with the left stick. Dump frames with `DM_PC_DUMP_FRAME=<prefix>
DM_PC_DUMP_FRAMES=<n,n,...>` (P6 PPM), and read `skips=`, `texmiss=`, `prof=`, `ops=` and `emit=` from
the same log. Build with `cmake --build <work>/pc/build --target inkypaint-aot-run` after pointing
`<work>/pc/.nx` at this checkout; one engine file plus a link takes about a minute.

## December 13, 2026 (mod crash) — a draw blocked behind the whole compile queue

- **What happened:** with a RomFS model mod the game froze on shader compilation and the kernel killed
  it for memory (`game-0100C2500FC20000-20261213-202726-658.log`): one frame took 11.55 s with
  `pipeline_ms` 11.6 s, `async_wait_ms` 11.6 s, `pipelines` 323 and `async_jobs` 5; afterwards the log
  is only pool allocations (946 → 1,583 pools, 1.9 GiB of 4.7 GiB device heap) and no presents.
- **Cause:** the mod's materials make hundreds of pipeline states new at once. They queue for the
  background compilers, and a draw whose pipeline was still pending blocked in `future::get()` until
  its job reached the front — behind all of them. With the frame blocked, the game's loader thread
  kept streaming assets into guest memory with no present to retire them, so the process grew until
  the kernel ended it. `shader_spilling_rate=2` (an Intel ANV workaround the engine set for every
  non-Windows driver) made the RADV compiles slower and hungrier on top of that.
- **Fix:** draws and dispatches wait at most `DM_PC_PIPELINE_WAIT_MS` (default 100 ms) for a pipeline
  and then skip for the frames still waiting, like a cache miss (`async_skips=` in the present line);
  the spilling override now applies only when Intel's driver is selected (`DM_PC_ANV_SPILLING=1`
  forces it); the memory line also names `pipelines/passes/framebuffers/programs/pending`.
- **Open:** the console-side freeze itself is gone, but the memory peak during a first-use burst is
  still whatever the driver's compilers need. A run with the fix will show whether the guest still
  runs away; the new cache counts name any structure that grows.

## December 13, 2026 (later) — match-time recording and recompile time

**Recording (the frame drops below 60 in eight-player matches).** The new `prof` field showed where
the time went; 73% of `rec_ms` was outside every phase measured so far, and the phases that were
measured put 2.25 ms a frame in descriptor binding and 0.56 ms in texture preparation.

- **Uniform range queries** are now served by a flat open-addressed page table keyed by the exact
  page. The old `unordered_map` cost a pointer chase per page of every bound range, and its page
  bitset folded page numbers modulo 4096, so unrelated pages looked dirty and forced the exact
  check. The per-layout answer is also memoized on the layout plus the two uniform generations.
- **Inline UBO snapshots** keep a CPU shadow per range: assembled once per submission (or again after
  any CPU flush) and patched only with the writes that arrived since. Before, each inline update
  re-read the whole range from guest memory and re-walked its pages, per draw; Splatoon 3 issues 376
  inline updates a frame in a match.
- `prof` now reports `front tex pipe desc state tail pass ub rest` per submission, so a remaining
  hotspot is named rather than inferred.
- Still open: whether the match drops are fully gone. The next run's `present #` lines carry the
  phase split; `rec_ms` should sit well under the 16.7 ms budget with `gpu_ms` around 4-5.

**Recompile (every AppImage launch rebuilt all 542 lifted chunks, ~25 minutes).**

- **Cause:** the build's compiler lives inside the AppImage, which mounts at a fresh
  `/tmp/.mount_*` path each launch. Clang's depfiles record every header it opens, including the
  toolchain's own libc++ (opened through the toolchain's real location by `zig cc`): ninja's dep
  database held 267,532 such paths. On the next launch all of them were missing, so every object was
  out of date. The stable `<work>/.tc` symlink did not help because the spelling came from the
  toolchain itself.
- **Fix:** `build_pc_title.py` mirrors the bundled toolchain once into
  `<XDG_CACHE_HOME>/inkypaint-linux-portable/toolchain-<content key>` (~550 MB, newest two kept) and
  points the build at that path. A toolchain already at a stable path is used as it is.
- **Follow-up (same day):** the first version of the key hashed the toolchain files' size and
  *mtime*. The packager rewrites the clang wrapper on every AppImage build, so the key changed for
  every new AppImage, the mirror moved, and the full rebuild came back. The key is now a digest of
  the toolchain's contents, the mirror the build already uses is kept while its contents match
  (`.tc` is consulted), and an older mirror holding the same toolchain is adopted instead of
  copied. Three mirrors made by the old key all hash to the same digest, which is the evidence.
- The first Recompile with either version still rebuilds everything once (it replaces the dead
  dependency spellings); every one after that only rebuilds what changed.

## December 13, 2026 — stale texture content and wrong shader keys

Three independent ways the renderer could show the wrong picture are fixed. Each one matches the
artifacts the player reported (black floor decals, decals missing on the lobby lockers, a flat
magenta UI card).

- **A shader key cache returned another variant's key** (`nvn_program.cpp`). Keys were cached by the
  addresses of the control section and code area plus the first and last 8 bytes of each; games write
  variants of a program into the same staging memory and reuse one control section for many
  variants, so a variant with the same head and tail was handed the previous one's key and drew the
  previous one's SPIR-V. The cache is gone; every `nvnProgramSetShaders` hashes what it was given,
  and a code length past the bytes it read is rejected. This was in the tree from another session
  and is what the December 13 screenshots predate.
- **A memory-pool flush could miss textures** (`engine.cpp`). The flush path only invalidated cached
  images through a per-pool flag that recorded whether that pool had ever uploaded, so a pool that
  is finalized and initialized again (Splatoon 3 logs 946 pools in one run) started with the flag
  clear while the images made before it stayed cached and current: every later rewrite of theirs was
  never read. A flush now invalidates any cached image the flushed range covers. A texture whose
  guest data cannot be read at all is named once, and the 1x1 fallback texture is cleared to zero
  like the Mac host's dummy textures (it was never cleared, so an unresolvable slot sampled
  undefined bytes in arbitrary colours).
- **A partial update to a texture handle was dropped** (`read_guest_ubo_bytes`, already in the tree
  from the previous session): a write covering only part of a handle used to fall through to guest
  memory, which does not hold inline uniform updates. The current code takes the newest overlapping
  write for the bytes it covers and resolves the rest around it.

Recording diagnostics (for the frame-time work):

- `prof(avg/sampled 1/8)=[tex desc pipe state ub pass]` is printed with every `present #` line: one
  submission in eight is timed by phase and the sums are scaled to the window. `DM_PC_REC_PROF=0`
  turns it off, `=1` times every submission.
- `res=tex/samp`, `pools=`, `syncs=tex/samp` (per window) and `alias=` join `desc=` in that line, so
  descriptor churn is visible without another run.
- `DM_PC_TEXMISS_LOG=1` names each texture binding that still falls back to the zero texture (pool,
  descriptor slot, shader keys), which is the family that draws black or invisible surfaces.

## December 13, 2026 — recording-time bottleneck: descriptor pool switches

- **Root cause:** `sync_tex_pool_cache` and `sync_samp_pool_cache` kept one resolution table for
  the whole device and threw it away whenever the game bound a different NVN descriptor pool. The
  same code cleared the shared dirty-slot list (losing the other pool's invalidation) and
  invalidated the descriptor fast path. Splatoon 3 binds a pool per view and per pass — 100 to 180
  times a frame — so almost every texture and sampler binding re-resolved from the guest
  descriptor: engine mutex, guest descriptor copy, texture-map lookup, upload check.
- **Evidence:** in `game-0100C2500FC20000-20261213-140435-997.log` the plaza (frames 99,000+) and a
  battle (frames 79,000-84,000) have the same draw count (~680 a frame) but `rec_ms` 5.05 vs 14.28
  while `gpu_ms` is 3.6 vs 5.9: about 11 µs per descriptor set bound. `rec_ms` correlates 0.89 with
  descriptor binds a frame and only 0.15 with draws.
- **Fix:** one `TexPoolTable`/`SampPoolTable` per pool address (eight remembered, LRU), each with its
  own generation, epoch and entries; dirty slots are applied to every remembered pool. A guest
  upload that cannot succeed is retried once per submission, not once per binding. The direct-mapped
  inline-UBO snapshot cache replaced its hash map.
- **New observables:** `res=tex/samp` (resolutions that missed the cache), `pools=` (pool switches) and
  `syncs=tex/samp` per window in the `present #` line; `DM_PC_REC_PROF=1` for the recording phases.
- **Also fixed:** a program that lost a declared stage used to keep drawing with the stages that
  loaded (no fragment stage), which leaves black or stale attachment content. Such programs are
  skipped now with one `[RED]` line. Four of the December 13 runs logged 12–26 such keys (13 fragment
  stages). A fresh `shader_split.py` scan of the same 12.0.1 RomFS yields the same 27,287 shaders and
  holds none of those keys, so the pack is not stale.
- **Open:** the black ground decals. They sample content that reads as zero while the ink map that
  should hide them reads as zero too. `DM_PC_TEXMISS_LOG=1` names any binding that fell back to the
  dummy texture; a pass dump of such a frame (`DM_PC_PASSDUMP=<n>`) names the program.

## December 1, 2026 — AMD Windows GPU fault root cause & in-game verification

- **Root cause:** On AMD's proprietary Windows driver (`amdvlk64.dll` 26.11.2,
  RX 5600 XT / RX 5700 XT, `0x1002:0x731f`), rendering directly into mip levels
  (`level >= 1`) of compressed BC textures through
  `VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT` integer color attachments
  (`RGBA32UI` into `BC3_SRGB_BLOCK`, e.g. Splatoon 3's `1230x1790` atlas mip
  chain at submit ~88-90) miscalculates the mip offset and writes ~9-12 MiB past
  the `VkDeviceMemory` allocation, triggering
  `VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT` and `VK_ERROR_DEVICE_LOST`.
  Because the page fault lands in the first unmapped VA gap several megabytes
  away while breadcrumbs advance, unsynchronized runs previously blamed later
  textures (`1140x1325` RGBA8 or `120x415` BC3).
- **Fix:** [Staged uncompressed BC render targets](docs/reference/rendering.md#rendering-to-compressed-bc-mips-through-block-texel-views-on-amd-windows)
  (`amd_staged_block_rt_`, default on for AMD proprietary Windows, overridable
  via `DM_PC_STAGED_BLOCK_RT=0/1`) render compressed block views into cached
  uncompressed integer color attachments (`ceil(mip_w/4) x ceil(mip_h/4)`) and
  copy blocks back to the BC mip via a device-local transfer buffer on
  `end_render_pass`, keeping compressed images free of
  `VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT`.
- **Bonus fix:** Removed the viewport clamp in `apply_viewport_and_scissor`
  (keeping only the lossless scissor clamp after lower-left flip), which was
  distorting vertex projection when a viewport exceeded a smaller paired
  attachment (fixing `vulkan_engine_test.cpp`'s `64x64` color + `48x48` depth
  partial stencil clear test). Also sized `gpu_markers_` to 256 KiB (`65536`
  markers) and included `feedback_snapshots_` in `log_fault_bindings`.
- **Verification (RX 5600 XT):**
  - 15/15 `ctest` tests pass, including a new mipmapped non-multiple-of-4 BC3
    (`30x46`, 4 mips) staged color-attachment regression test with partial-scissor
    reload, with zero `VK_LAYER_KHRONOS_validation` errors.
  - Splatoon 3 boots cleanly through loading, title screen, and into Splatsville
    (1,050+ frames, 985k+ draws, 1,050+ compute dispatches, zero `DEVICE_LOST`,
    verified clean 1920x1080 frame dumps).

The Windows x86-64 AOT runner has booted Splatoon 3 11.3.0 (title ID
`0100C2500FC20000`) and reaches character creation, tutorial gameplay, the city,
and battles. It runs the game through the nxnative Horizon and NVN runtime with
a Vulkan renderer. The goal is to replace ScarletNX in Inkypaint once rendering,
frame pacing, and audio hold up in gameplay. Recent testing covers Intel Arc
A750 and NVIDIA GeForce GTX 1050 Ti (4 GB VRAM, Pascal, driver `582.78`).

## November 29, 2026 — GTX 1050 Ti bring-up & recent Vulkan/runtime updates

### Tester build and rendering follow-up

- The Windows link stopped on undefined runtime symbols after Ninja scheduled only the link step. The bundled sources define those symbols. [PC runtime rebuilds](dm/pc/README.md#rebuilding-the-runtime-from-an-updated-package) now refresh the host compile commands when the source bytes change.
- The RX 6600 RADV log `game-0100C2500FC20000-20261129-164813-868.log` reached 6,600 presents. The title UI and some actors drew over black map geometry. Vulkan replay now [orders attachment stores before the next pass loads](docs/reference/rendering.md#vulkan-passes-reload-attachments-in-the-same-layout).
- In areas that permit firing ink, the player can stay in the enemy-ink state when standing on clean ground. [Texture readbacks and CPU-visible events](docs/reference/nvn-objects.md#texture-readbacks-published-before-cpu-visible-events) now publish at fence completion. The reported map and ink symptoms still need tester confirmation.

### Fedora build and RX 5700 XT startup report

- The Fedora compiler found the common OpenSSL headers and could not open
  `openssl/configuration-x86_64.h`. The [configure check](dm/pc/README.md#openssl-development-files-on-linux)
  now verifies that the selected headers and libraries work together.
- `game-0100C2500FC20000-20261129-212238-244.log` ends on the RX 5700 XT
  after present 10 and pool 110. It records zero compute dispatches and less
  than 1 MiB of mirrors at the last present. It contains no Vulkan error or
  allocation failure. The tester reported a VRAM spike and driver reset.
- Replay now shares backing buffers across same-address NVN pool handles,
  checks the driver's [memory budget](docs/reference/rendering.md#vulkan-allocation-pressure-during-startup)
  before allocating mirrors, and stops accepting work after a fatal replay
  error. The next run will log image bytes and device heap usage.
- The follow-up log `game-0100C2500FC20000-20261129-222337-545.log` reaches
  present 120 with 207 MiB used out of a 7,382 MiB device heap budget, including
  14 MiB in mirrors. It ends after pool 110 with no Vulkan error. The tester
  again reported a VRAM spike and driver reset. Review found two ways for
  replay to submit invalid memory ranges. See [host memory imports and texture
  transfers](docs/reference/rendering.md#vulkan-host-memory-imports-and-texture-transfer-ranges).

### RX 5700 XT depth/stencil clear crash

`game-0100C2500FC20000-20261130-014838-424.log` reaches present 120 with
192 MiB used out of 7,382 MiB. Host imports, mirrors, and robustness2 were off.
After pool 235, Windows reports `0xc0000005` in `amdvlk64.dll+0x3852d3`
reading `0x8`. A rebuild with the portable toolchain places runner RVA
`0xd9869` immediately after the call to `vkCmdClearAttachments` in
`cb_clear_ds`. The replay caller also matches the return address in the log.
[Depth/stencil clear path](docs/reference/rendering.md#amd-windows-depthstencil-clear-fault)

The follow-up `game-0100C2500FC20000-20261130-021553-826.log` confirms
`depth_load_clear=1` and reaches pool 430. Vulkan reports `VK_ERROR_DEVICE_LOST`
at the split queue submit for guest submit 231. The driver reports an invalid
GPU write at `0x328c1c000` with 4 KiB precision. Heap use was 389 / 7,382 MiB,
with no mirrors or compute dispatches. The nearest reported allocations are
BC1 sRGB and BC4 UNORM textures, both 141×224. Neither contains the faulting
address. The logged shader pair comes from `agl_common.sharcb`. The fragment
stage samples a 2D texture and writes a color output. The queue submit and
shader keys are leads for the next trace. The write's source remains open.
[Compressed texture clear rules](docs/reference/rendering.md#vulkan-clears-through-compressed-texture-views)

`game-0100C2500FC20000-20261130-024036-887.log` confirms the same
`amdvlk64.dll+0x3852d3` access violation reading `0x8`, now after pool 252.
The current portable-toolchain runner maps `0xd9b87` to the return address
of `vkCmdBeginRenderPass` inside `clear_depth_with_load_op`. That call goes
through `graphics-hook64.dll+0xde59`, OBS's Vulkan capture layer. The earlier
depth/stencil stack used `vkCmdClearAttachments` and went through
`vulkan-1.dll`. Test the same runner with only the OBS layer disabled before
changing another renderer path. [OBS isolation steps](build.md#isolate-the-obs-vulkan-hook)

### GTX 1050 Ti device loss during startup

The 10:35 log, `game-0100C2500FC20000-20261129-103559-894.log`, reports
`VK_ERROR_DEVICE_LOST` at submit 176 with zero compute dispatches. The driver
reports an invalid GPU write at `0x21c3c29000` after the first mirror demotion.
The fault address does not identify a Vulkan resource. The
[async buffer retirement fix](docs/reference/rendering.md#async-vulkan-buffer-retirement-follows-submitted-fences)
addresses a premature completion race and orders dirty-page mirror copies.
The rebuilt runner got past that point in
`game-0100C2500FC20000-20261129-104955-599.log`. It lost the device at
`vkQueueSubmit (split part)` on submit 451 after 24 compute dispatches.
The invalid write was at `0x21c3b29000`. These logs do not identify the
resource written or the command that wrote it.

The next Release runner enables Vulkan address-binding reports on NVIDIA
devices that support them. A device-loss log now includes recent binds and
unbinds around the fault address and identifies matching guest pools, mirrors,
or textures when available. Set `DM_PC_NO_FAULT_BINDINGS=1` to turn off that
diagnostic. The runner also clips [cached sparse buffer lookups](docs/reference/nvn-objects.md#vulkan-buffer-offsets-from-sparse-runs)
to their backing Vulkan buffers and includes vertex, index, and uniform reads
in the Vulkan barrier after compute writes. The city crash and frame pacing
still need player validation.

### GTX 1050 Ti `VK_ERROR_DEVICE_LOST` (`VkResult -4`) at city entry
- **Symptom**: On GTX 1050 Ti (dynamic aspect ratio off), the loading screen ran
  cleanly through ~360–480 presents, then crashed immediately on city entry with
  `wait frame slot fence failed (VkResult -4)`. Windows System Event Logs
  confirmed an immediate GPU hardware/channel fault (`nvlddmkm` Event ID `153`
  × 3 followed by `Display` Event ID `4101` TDR) right as Splatoon 3 first ran
  compute shaders (`dispatches: 0 → 255`) and mirrored VRAM pools.
- **Fixes applied** in [engine.h](dm/pc/vulkan/engine.h) and
  [engine.cpp](dm/pc/vulkan/engine.cpp) (synced to `Inkypaint-win64\nxnative\`):
  - Enabled `robustBufferAccess`, `VK_EXT_robustness2` (`robustBufferAccess2` +
    `robustImageAccess2`, opt-out via `DM_PC_NO_ROBUST=1`), and
    `shaderResourceMinLod` (41 Splatoon 3 shaders declare `OpCapability MinLod`).
  - Added `VK_BUFFER_USAGE_STORAGE_BUFFER_BIT` to `kMirrorUsage` in
    `sync_mirrored_pools()` so compute `BindingKind::SbufCsUbo` bindings on
    mirrored pools are Vulkan-valid, and switched `retire_buffer_deferred()` to
    `completed_ticket_atomic_`.
  - Clamped UBO ranges to `[1, maxUniformBufferRange]` (65,536 B on Pascal vs.
    128 MB on Arc), staged UBO offsets misaligned to
    `minUniformBufferOffsetAlignment` (256 B on Pascal vs. 64 B on Arc), and
    clamped SSBO ranges to `[1, maxStorageBufferRange]`.
  - Preserved `VK_IMAGE_LAYOUT_GENERAL` when a texture is bound as both
    `STORAGE_IMAGE` and sampled in the same layout, guarded non-`storage_capable`
    textures on storage bindings, and validated vertex formats/offsets/strides
    in `DYN_VIN` (`vkCmdSetVertexInputEXT`).
  - Enabled `VK_EXT_device_fault` (`log_device_fault()`) so any future
    `VK_ERROR_DEVICE_LOST` dumps NVIDIA's exact fault description, faulting GPU
    address/type, vendor fault code, and last VS/FS/CS shader keys.
- **Validation pending**: Try city entry once the rebuilt runner clears startup.

### Windows runtime and launcher changes
- **Longshot Vulkan optimizations** (`guest_arena.*`, `replay.*`, `shader_lib.*`,
  `engine.*`): discrete-GPU `DEVICE_LOCAL` VRAM buffer mirroring via Windows
  `MEM_WRITE_WATCH` (`GetWriteWatch`), back-to-back barrier deduplication,
  `VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC` for game UBOs, and mid-submit
  command-buffer splitting (`cb_maybe_split`). Verified on Arc A750 (`gpu_ms`
  20.0 ms → 6.2 ms, `rec_ms` 12.6 ms → 5.0 ms, `wait_ms` 6.1 ms → 0.002 ms).
- **Enemy-ink & own-ink stencil fixes** (`engine.*`): cumulative
  `SAMPLES_PASSED` occlusion queries (`OccQueriesPerSlot = 4096`) and
  GPU-ordered `vkCmdUpdateBuffer` for `TIMESTAMP`/`TIMESTAMP_TOP` reports.
- **Performance overlay & fullscreen toggle** (`engine.*`, `src/launcher-qt/`):
  launcher-toggleable performance graph HUD and fullscreen toggle (`F11` /
  `Alt+Enter` / launcher setting).
- **Dynamic aspect ratio**: the docked runtime now sizes the
  [guest graphics heap for the widened backing](docs/reference/rendering.md#dynamic-aspect-backing-exceeds-the-guest-graphics-heap-budget).
  The game reached the news scene with Dynamic selected. A follow-up adds a
  [16:9 HUD viewport](docs/reference/rendering.md#ultrawide-presentation-stretches-layout-draws)
  and needs visual validation in that scene.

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
| Windows work | `codex/nxnative-windows`, targeting `origin/nxnative` |
| Local tools and diagnostic logs | `nxnative-scratch` beside the worktree |
| Prepared game files | `0100C2500FC20000-work` beside the local game dump |

Use separate saves and caches for diagnostic runs. The player's save is under
`pc-save` in the prepared game directory.

## Build and run

Use MSYS2 CLANG64. [build.md](build.md) covers the Windows packages, game
preparation, a build with symbols, and debugging startup in GDB.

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

- The current Release runner built successfully. All 16 Windows PC CTests and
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
| `DM_PC_REC_PROF=0` / `=1` | Recording phases beside `rec_ms` (`prof(avg/sampled 1/8)=[tex desc pipe state ub pass]`); on by default, `0` turns it off, `1` times every submission |
| `DM_PC_TEXMISS_LOG=1` | Name each texture binding that falls back to the dummy (black) texture: pool, descriptor slot, shader keys |
| `DM_PC_DRAW_SUMMARY=1` | Every 120 presents, list the programs that drew and their colour/depth draw counts (a program with depth draws but no colour draws explains a missing model) |
| `DM_PC_SKIP_MISSING_SHADERS=0` | Draw a program whose declared stage has no SPIR-V anyway (error instead of skipping its draws) |
| `DM_PC_PIPELINE_WAIT_MS=100` | How long a draw or dispatch waits for a background pipeline compile before skipping it (0 = wait forever) |
| `DM_PC_NO_SPILLING_RATE=1` | Use the driver's default register-spilling rate instead of `shader_spilling_rate=2` (which the app sets for every driver; turning it off broke swimming in ink) |
| `DM_PC_PIPE_WORKERS=N` | Number of background pipeline-compile threads (1-16) |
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
