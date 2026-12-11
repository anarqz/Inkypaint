# inkypaint todo list

Items marked **[Opus]** are big or risky enough that an Opus subagent should do them, with a precise brief.
Items marked **[me]** are small and the main session does them directly. Items marked **[you]** need the owner:
a machine, a log or a decision. Dated 2026-11-08, after v0.2.2.

## Raiders speed

- **[Opus] The runtime is limited by the CPU, not by the GPU. Measured 2026-11-12 with the existing report of
  `vk_gpu_profile=1` (gpuprof.c), 300 s run, steady part of 601 presents:**
  - The GPU queue takes **8.3 ms of a 16.66 ms frame** and is idle 8.35 ms.
  - The GPU waits for the CPU to record for **4.56 ms** of that idle (7.9 times a frame), and for its own submit to
    start for 2.3 ms. The GPU thread waits for the queue only **0.63 ms** a frame.
  - So the GPU has half a frame of slack, and the GPU thread's ~16 ms of recording is the wall. A CPU saving of
    1 ms is 6 % of the frame.
  - The storage-result path is **not** a large copy: 600 presents compare 467 KB a present and write back
    100 KB (21.5 % changed), and the writable-storage report counts 47 KB a present. The distinct paths that are
    timed (texture uploads 5.28 MB, constant buffers 1.65 MB, guest reads, buffer staging) add up to 0.76 ms of
- **[Opus] The small copies are moves now, and the mirror gathers into staging (2026-11-12).** `common/utilities/copy.h`
  has `snx_copy_small`: a copy of 256 bytes or less is a loop of 16-byte moves, each a constant size, so the compiler
  makes it loads and stores, and a longer one is `memcpy`. The recording path uses it for the snapshot of a command,
  the packet of a held pass, the arguments of every recorded command, the push constants, the descriptor sets, the
  vertex buffers, the viewport arrays, the clears and the barriers (`record.c`, `nvn_replay.c`). `objdump` finds one
  `memcpy` call left in `pass_flush` and three in `vk_rec_new_set`, and each is the fallback of a long copy.
  The harvest of the mirror writes each changed run straight into the staging ring now (`mirror.c` `up_bytes`), so the
  gather array and the copy of it into staging are gone, and the copies of one staging buffer go in one command.
  Both changes are built and not run. They need the interposer again for the count of the calls, and a 300 s
  `vk_gpu_profile=1` pair against the binary from before them for the frame time.
- **[Opus] Where the copies are (2026-11-12). The CPU profile charges 12.3 % of the GPU thread to `memcpy`. An
  LD_PRELOAD interposer that tallies `memcpy` and `memmove` by return address (source `/tmp/mc/mc.c`, build with
  `nix shell nixpkgs#gcc -c 'gcc -O2 -shared -fPIC -o mc.so mc.c -ldl -lpthread'`, run the game with
  `LD_PRELOAD=/tmp/mc/mc.so`; it writes `/tmp/mc/out.bin` every 5 s, and `/tmp/mc/an.py` symbolizes it against the
  binary, so no rebuild of the runtime is needed) found, over 40 s and 1,748 frames:**
  - **188 million calls, 36.6 GB. That is 107,000 calls and 21 MB a frame.** Of the 2.14 ms a frame, about 0.5 to
    1 ms is only entering `memcpy`, in many calls of a few dozen bytes.
  - The largest volumes a frame: `own_stage` 3.0 MB (5,000 calls), `hook_memmove` 1.8 (the game's own memmove,
    a frame: `own_stage` 3.0 MB (5,000 calls), `hook_memmove` 1.8 (the game's own memmove,
    4,600), `pass_flush` 1.4 (8,350 calls, record.c), `own_begin` 1.4 (25), `cut_nl` 1.4 (24, own.c),
    `vk_mirror_done` **1.3 twice** (the same pages copied into the owner and into the shadow, mirror.c:296 to 318),
    `sync` 1.1 (nvn_draw.c), `stage_set` 1.0, `romfs_read` 0.83 (10 calls, a file read a frame), `patch_apply` 0.65
    (1,346 calls), `vk_rec_new_set` 0.87 + 0.24, `snapshot` 0.57 in **16,800 calls** (nvn_replay.c, about 34 bytes a
    call), `render_draw` 0.87, `gmmu_aliases` 0.29.
  - So the owned and mirror path is about 7 MB a frame of the 21, and the mirror copies each harvested 4 KB page
    twice. The tiny calls (`snapshot` 16,800, `vk_rec_new_set` 9,850, `sync` 1,600) are not the bytes but the call
    overhead.
- **[Opus] The mirror harvest copies every changed page three times** (mirror.c, read 2026-11-12):
  The gather array exists only because `up_end` must know the size before it asks `vk_stage_upload` for the staging.
  The way to take a copy out is to ask the ring for the staging first, with a capacity the harvest cannot exceed
  (the ring's big-buffer path takes any size, cmd.c), and gather straight into it. Then the gather array and the copy
  at `:212` both go, the shadow stays, and the harvest does two copies a page instead of three. A smaller capacity
  falls back to the gather array. Do not try to copy from the shadow in `up_end` instead: the shadow is indexed by
  page and the changed runs are scattered, so that copy is one per run again, the same work as the gather.
  Verify with the interposer: the two ~1.3 MB `vk_mirror_done` entries must become one, and the frame time with
  `vk_gpu_profile=1` must not get worse.
  - Copy the page into the shadow only, and copy the shadow into the staging in `up_end` (the shadow is one array
    indexed by page, so the region descriptors become `srcOffset = p * 4096 + k`). One copy goes, and the shadow
    stays the only baseline.
  - Better: ask the ring for the staging first, with a capacity the harvest cannot exceed, and gather straight into
    it. Then the gather array and its copy both go, and the shadow stays. This needs the ring's big-buffer path
    (`vk_stage_upload` takes any size, cmd.c) and a bound on the harvest size.
  Verify with the interposer: the two ~1.3 MB `vk_mirror_done` entries must become one, and the frame time with
  `vk_gpu_profile=1` must not get worse.
- **[Opus] The only change left with a large win is to record the draws on more than one thread.** The GPU thread
    call), `render_draw` 0.87, `gmmu_aliases` 0.29.
  - So the owned and mirror path is about 7 MB a frame of the 21, and the mirror copies each harvested 4 KB page
    twice. The tiny calls (`snapshot` 16,800, `vk_rec_new_set` 9,850, `sync` 1,600) are not the bytes but the call
    overhead.
  - First target: the mirror's double copy. Then `own_stage` and the `own_begin`/`cut_nl` pair. Then the fixed call
    overhead of the tiny copies.
- **[Opus] The only change left with a large win is to record the draws on more than one thread.** The GPU thread
  holds one serial state machine (`g_draw`, `g_dyn` in render.c), the descriptor pools, the staging rings and the
  landings. A split needs:
  1. One command buffer a worker (the GPU thread already submits 16.8 times a frame, so the frame splits naturally
     into chunks).
  2. Per-worker descriptor pools and per-worker copies of the draw state, with the pipeline cache shared.
  3. The caches keyed by state, so that the order of the workers does not change the descriptors (`desc_set_cached`).
  4. The landings and the write tracking stay off the workers.
  Measure with `vk_gpu_profile=1`: the target is that "the CPU still recording the next one" goes to zero while the
  GPU queue's busy time stays at 8.3 ms.
- **[Opus]** The run cache of guest memory (`mem_mapped_run`, `src/nx/memory/mem.c`) was 64 direct-mapped slots per
  thread, keyed by 1 MiB granule. The GPU thread asks about thousands of granules a frame, so it thrashed and every miss
  took `g_mem_lk` and searched the blocks. Raised to 512 (8 KiB a thread). 300 s runs: 46.1 fps with 64 (one run),
  47.0 and 48.2 with 512 (two runs). Suggestive, not proven: the scene varies 1.2 fps between identical runs, so a
   longer A/B (or a profile of `mem_mapped_run`/`gmmu_run`, 2 % + 2.2 % of the GPU thread) is needed before calling it
  a win. The next step of the same kind is a generation-checked L1 cache in `gmmu_run` (nvdrv.c), which walks the GPU
  page tables on the same hot path.
- **[Opus]** Where a draw's CPU cost is, measured 2026-11-12 (90 s scripted runs, counters now permanent: `g_vk_*` in
  `gpu/vk/render.c`, the ring callers under `vk_buffer_stats` in `gpu/vk/cmd.c`). This corrects the estimates that
  `docs/dev/draw-cost.md` and the readback notes gave:
  - Item 7 (bindless textures): 2.4 texture slots per stage set and **no set with an indexed texture array** (8.0 M
    stage sets, 17.8 M slots, 22.8 M resolves with 88 % memo hits, 17.8 M view and sampler binds in 90 s). All of the
    texture work is tex_resolve 2.5 % plus part of stage_set 6.9 % of a 17.4 ms GPU thread, so 2 to 3 % fps, and the
    rewrite needs a handle-indexed heap with per-frame-slot copies and pinned views.
  - Item 2 (uniform staging): 1.3 MB copied a frame (1,490 copies, 5.56 M over 90 s). The 9.7 MB a frame an earlier
    note used was the range sizes requested, not the bytes copied.
  - The memcpy 12.3 % of the GPU thread is spread: `guest_read` 0.94 MB a frame, texture `stage_bl` 0.92,
    `harvest_batch` 0.84, constant buffers 0.41, `buf_get` 0.39. About 3.5 MB a frame at 1.7 GB/s, so the cost is the
    first-touch page faults of the staging chunks (owned.c measures 7 ms for an 8 MiB source), not bandwidth.
  - Timed copies over 600 presents (`g_stage_cost_*`, printed under `vk_buffer_stats`): texture uploads 2.67 MB a
    present at 6.8 GB/s (0.41 ms), constant buffers 0.64 MB at 6.4 GB/s (0.10 ms), buffer staging 0.44 MB at 8.4 GB/s
    (0.05 ms), device guest reads 9 MB at 50 GB/s (GPU copies, cheap). The GPU thread takes 402 minor page faults a
    present (1.6 MB of 4 KiB pages), about 0.6 ms, charged to the instruction that touches the page.
  - Turning write tracking off is a big loss: `write_tracking=2` ran the same scene at 31.7 fps against 42.1 fps with
    tracking on. The scanner (470 leaves of 4 MiB a present, 2.1 ms on its own thread, 7.0 epochs a present) pays.
  - So no cheap win is left in the texture, uniform, descriptor or write-tracking paths. The remaining candidates: the
    page faults of the staging writes, item 1's mirror bindings (0.8 MB of the 3.5 MB), the per-draw CPU of render_draw
    (7.5 %), and the 7 submits a present (ioctl 7.4 %). Measure a candidate before building it.
- **[Opus]** Measure with the frame time, not the run average. A 300 s run of one build reported 47.5 fps, and its
  last 600 presents were **599 intervals of 16.67 ms**: the light part of the scene is paced at the console's 60 Hz and
  the average is set by the phases before it (the load) and by the heavy parts. So a CPU change of 2 or 3 % hides in
  the ±1.2 fps between runs. Compare the display line's percentiles (1st to 99th) of a fixed scripted window, or count
  the frames over 16.67 ms, instead of the average.
- **[Opus]** Three small changes, 2026-11-12, flat at 47.5 fps against 47.0 and 48.2: `mem_mapped_run` at 2048 entries
  (from 512) with the generation in each entry, so a change of the blocks needs no memset; `stage_note` off unless
  `buffer_copy_stats` is set; the writeback comparison of 1 KB chunks inlined (writeback.c's `wb_same`) instead of a
  libc `memcmp` call. The first says the conflicts of 512 were not the cost, the last says the 2 % `memcmp` is a call
  count that a vectorized loop does not take back. Keep them, but they are not the next win.
- **[Opus]** Where a draw's CPU cost is, measured 2026-11-12 (90 s scripted runs, counters now permanent: `g_vk_*` in
  building.** Two 300 s runs of one build: baseline 13,816 frames (46.1 fps, cache 24 of 189,966 kept = 0.0 %, 54.6 s
  waiting for the GPU), and with a temporary diagnostic that returned from `nvn_read_texels` without its copy, 14,225
  frames (47.4 fps). The 54.6 s of waits overlap with the GPU thread, and 2.8 % is inside the ±2 fps that 300 s runs of
  this scene vary. If the cache is ever finished: `read_levels` shows 128,455 of 189,966 reads with a fully matching
  entry but only 24 hits, so the entries are skipped by `busy` or by the gate, and a counter per branch would say
  which; `nvn_write_texels` still blocks by the whole storage (or 0/~all), and `vk_mem_stamp_same` checks
  `vk_written_since` over the whole 33 MB storage. The old notes follow.
- **[Opus]** Texel readbacks: each of the 68000 readbacks in a map load still lands its page for the CPU (about 265
  microseconds each, about 18 s of the load). A CPU shadow of the texel writes would skip the GPU, but it must know
  when the GPU wrote the texture in between. The design needs a proof that it is exact. Measured 2026-11-12 on the 300 s
  run: 186,551 reads, 56.3 s waiting for the GPU, 13.8 reads a frame, about 4 ms of each 22 ms frame. A change that
  waited for the recording only, and let the game's read land the copy, was slower (67.9 s, and 13,222 frames against
  13,503): the landing was already free, so the round trip itself is the cost and no restructuring of the waits removes
  it. Only the CPU shadow does.
  - Design, and what is still missing (checked 2026-11-12). The shadow of a level is its texels in linear pitch
    layout: `wb` bytes a block row, `rows` rows, `depth` slices, the rows `tex_plane` already gives. A CPU texel write
    copies its rows into the shadow, a read copies the region's rows out, and neither needs a swizzle. A region may
    be served from the shadow only while no producer wrote the texture since its stamp, and there are three kinds:
    1. GPU commands that stamp guest pages (the DMA engine, compute, the 2D engine). `gpu_mem_dirty_since(stamp, gva,
       size)` covers them, because each of them calls `gpu_mem_written` when it records.
    2. 3D draws into a render target do not stamp the guest range: their pixels stay in the image, and `vk_surf_wrote`
       bumps only that surface's `wseq` and `wgen`. This is the gap. `vk_surf_write_stamp(gva, u64* stamp)` is now in
       (`surface.c`, declared in `vk.h`): the largest `wseq` of the table's chain at `gva`, under `vk_lock`, 0 when no
       surface is there. Nothing calls it yet: the cache below does, with the bucket's epoch (`vk_surf_epoch_at`)
    3. The game writing the texture's memory pools itself: `vk_written_since(gmem_host(gva, size), size, &seen)`, as
       `tex_resolve` and `vk_rt_drawn_fresh` already do for a texture's header and a target's pixels.
    The stamp of a shadow's own update cannot be taken at the CPU call: the write's DMA publishes the destination as
    GPU-owned and stamps the range afterwards, on the GPU thread. Take it there, or the shadow drops on its own write.
    Two steps: the renderer query above with a counter of its answers, then the shadow and its guard with statistics of
    hits and misses, so one run shows the rate.
- **[Opus]** Pipeline barriers end 40% of all rendering passes (`renderer.c:216`). Find which game barriers need to end
  a pass and which can be hoisted like the new buffer copy (`vk_render_hoist`).
- **[Opus]** The other pass-ending copies and layout changes (`texture.c`, `surface.c`): move them in front of the open
  pass the way commit a669e3a1 did for new buffers.
- **[Opus]** The GPU thread does all draw work alone. On weak CPUs it is the limit. Splitting the recording from the
  replay needs a design of its own.
- **[Opus]** `snx_fp_env` costs about 3.7% of the game thread. Fixing it changes the generated code, so it needs an
  ABI bump (`SNX_ABI`) and a recompile of both games.

## Raiders bugs

- **[Opus]** Resolution below 1: the picture is darker and slower at 0.5. Port the Splatoon 3 engine hooks (viewport
  scale) to Raiders, or find which texture reads are still wrong.
- **[Opus]** Black lamps and buoys flicker (seen in the OBS recording). Needs frame by frame captures and a draw trace.
- **[Opus]** The crash after ZR and ZL. Use `crash-triage` first.
- **[you]** Lizzy's silent crash after the title screen: needs the Windows Event Viewer entry (faulting module) and her
  `scarletnx-error.log`. An Intel Arc A750 driver problem is the first guess.
- **[me]** Floor ink did not work once, then worked. Add a log line for the ink render targets and watch for a repeat.
- **[you]** Iran connectivity to LinkSol: needs the failing step from a log.

## Splatoon 3

- **[me]** Salmon Run speckled lighting on Cop_Shakelift: note the stage and time if it returns.
- **[Opus]** Faster recompiles. Setup takes half an hour to an hour. See the roadmap.
- **[Opus]** Async shader compile in the background, with new shaders appearing when ready. See the roadmap.
- **[Opus]** The Windows startup hang on an Intel Iris Xe PC, and the GTX 1080 report. Needs their logs first.
- **[Opus]** A 30 FPS option and smoother rendering above 60 FPS, with the game's logic kept at its normal speed.
- **[you]** More DLC testing, including Side Order.

## Checks that wait on something

- **[you]** Install `vulkan-validation-layers`. Then **[me]** run the Raiders script with `pass_hoist=0` and `1` and
  with the texel change, and compare the validation messages.
- **[you]** Run the new pass hoist and texel readback changes on the Mac, where the gain should be largest and the
  in-place publish takes the old path.
- **[me]** 15 ctest tests still fail on main, none from the v0.2.2 changes. Fixed since: `gnu_extensions` and
  `draw_state_groups` (the point size register had no group, a real stale state bug). Left: `claude_ste100` (`CLAUDE.md`
  wording), `linksol_service` (presence JSON), `docs_check` (indexes, a missing `3DS.md`), `llvm_tuning`, `hle_flat`,
  `runtime_architecture` (undeclared `getenv` options in the Ampere and render dump code), `gui_settings` (the "Unit
  cache limit" key), `gui_sdl_events`, the two `shader_direct` tests (subnormal flush on R64) and five
  `vulkan_headless` tests (a 60 s timeout on this PC). Most come from the Raiders reconstruction (36855c18). Fix them
  one by one, so the release CI runs on a green tree.

## Project and release

- **[Opus]** Merge ScarletNX upstream (`git fetch upstream && git merge upstream/main`). It needs care with shared
  runtime files.
- **[me]** Test a real update from an older install, so the new release notes popup runs end to end.

## Done since

- A map load benchmark, `scripts/bench-raiders-load.py`. It prints the load time for each run and the median. Use five
  runs or more, as one binary gave 29.4 s and then a run that did not start the level.
- `rt_cpu_read` in the renderer table: no renderer sets it, so the hook in `inkypaint_graphics.c` does nothing. It is
  harmless, so it stays.
- The release workflow publishes the release to Forgejo too (it needs the `FORGEJO_TOKEN` secret, which **[you]** must
  add to the repository). v0.2.2 was tagged before this step, so its Forgejo release needs a manual upload.
- `scripts/forgejo-mirror-org.sh` sets up push or pull mirrors for a whole organization. It needs `FORGEJO_TOKEN` and
  `GITHUB_TOKEN`, and has a `--dry-run`.
