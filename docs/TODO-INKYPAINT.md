# inkypaint todo list

Items marked **[Opus]** are big or risky enough that an Opus subagent should do them, with a precise brief.
Items marked **[me]** are small and the main session does them directly. Items marked **[you]** need the owner:
a machine, a log or a decision. Dated 2026-11-08, after v0.2.2.

## Raiders speed

- **[Opus]** Texel readbacks: each of the 68000 readbacks in a map load still lands its page for the CPU (about 265
  microseconds each, about 18 s of the load). A CPU shadow of the texel writes would skip the GPU, but it must know
  when the GPU wrote the texture in between. The design needs a proof that it is exact.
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
- **[you]** Iran connectivity to GRID0+: needs the failing step from a log.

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
  wording), `grid0_service` (presence JSON), `docs_check` (indexes, a missing `3DS.md`), `llvm_tuning`, `hle_flat`,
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
