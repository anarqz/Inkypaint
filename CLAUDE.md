# inkypaint (a ScarletNX fork)

inkypaint is a static recompilation port of Splatoon 3, one build of it: the base game `0100C2500FC20000` with the
11.3.0 update (`v2752512`). It is a fork of ScarletNX, a Linux-first static recompiler for Switch games: ARM64 code is
translated to LLVM IR and compiled into a game module (`recompiled/<id>/<id>_code.so`, by title ID), and the runtime
in `src/nx/` emulates the OS (kernel, IPC, services) and the GPU (Maxwell command buffers and shaders, drawn with
Vulkan). The first target is macOS on Apple silicon (MoltenVK), then Windows and Linux. `README.md` has setup,
`ROADMAP-INKYPAINT.md` inkypaint's plan, `docs/ROADMAP.md` upstream's, `docs/ARCHITECTURE.md` how the parts fit.
This file holds the rules sessions get wrong and points to the skills that carry the procedures.

## inkypaint specifics

- The 3DS, Vita, GBA and Linux ABI drivers are gone. `upstream` is ScarletNX (`git fetch upstream && git merge
  upstream/main`): keep changes to shared runtime files small and local so merges stay easy, and put inkypaint's own
  code in files of its own (`src/nx/runtime/driver/inkypaint.c`).
- The Splatoon-only gate lives in the driver (`inkypaint.c`). Runtime fixes still follow "find the mechanism":
  a fix explains what the game expects, even though only one game runs. Tests set `INKYPAINT_ANY_TITLE=1`.
- The user's Mac has 8 GB of memory. Recompiles run with few jobs (`inkypaint.sh`, `INKY_JOBS`).
- Commit messages may name Splatoon 3: it is the only game.
- On the Mac the checkout is the project folder, beside `the rom/` and `decryption keys/` (both in `.gitignore`).
  `inkypaint.sh` keeps the extraction, the recompiled game and its logs in `local/`, step logs in `logs/`.

## Rules

- **Claude files and agent messages use ASD-STE100.** CLAUDE.md, the Markdown files in `.claude/` and the memory
  files use Simplified Technical English. The prompts to subagents and the final reports of subagents also use it.
  The `ste100` skill gives the rules. Its checker runs in hooks on each edit, prompt and report, and in the ctest
  `claude_ste100`.
- **Nothing of the game goes into git or to a place outside this machine.** Keys, dumps (XCI, NSP, NCA), `work/`,
  `recompiled/` (code, data, saves, logs) and shader or texture dumps stay local. Commit messages and docs can quote
  addresses, symbol names and short disassembly, but never extracted files. `.claude/hooks/guard.py` blocks the
  obvious ways.
- **A build is not a test.** A runtime change is verified by running the game (`snx-run` skill) through the scene
  it affects, and the commit says what was run. A change meant to fix a crash is run enough times to show the crash
  is gone. A single passing run is insufficient for an intermittent crash.
- **Find the mechanism.** A fix explains why the game does what it does: what the game or SDK code expects
  (`tools/disasm.py`), and what the runtime gave it instead. No timing tweaks or retries. Syncpoints above 127 "worked" for a whole session while overwriting the game's heap.
- **Licensing.** ScarletNX is GPL-3.0-or-later (`LICENSE`). A new file starts with
  `SPDX-License-Identifier: GPL-3.0-or-later` and the project's copyright line. Code under GPL-3.0,
  GPL-2.0-or-later (yuzu, suyu, sudachi, Citron, Eden), LGPL, MIT, BSD, ISC, zlib or Apache 2.0 can be ported,
  keeping its copyright lines and naming where it came from (Ryujinx is MIT), and is listed in `docs/CREDITS.md`.
  GPL-2.0-only code can't be. Switchbrew and the SDK's own behavior, read from the disassembly, are the primary
  references, with Atmosphère (Mesosphère's kernel, Stratosphère's services) as the reference for how Horizon
  behaves. It is GPL-2.0-only, so it is read, never ported.
- **GPU work stays on the GPU.** Swizzling, deswizzling, format conversion and decoding of surfaces run as compute
  shaders (`docs/BLOCKLINEAR.md`), with no CPU fallback. The CPU copies guest memory to and from staging in whole
  ranges and nothing more. Never read GPU or PCIe-mapped memory from the CPU: a readback is the last resort, for
  bytes the guest's CPU must see, and it reads host-cached memory the GPU copied into.
- **Test-only code lives in `tests/`.** `src/` holds what ScarletNX's programs build and ship. A CPU reference the
  GPU's output is checked against, a decoder or a helper that only tests compile goes in `tests/support/` (the CPU
  decoders of ASTC, ETC2 and BCn, the `*_ref.c` engine references, the NVN decoders), with its declarations in a
  header beside it, never in a runtime header. Tests include it as `"support/name.h"`.
- Ask only real decisions. When the next step is obvious, take it.

## Environment

- The Bash tool runs **zsh**. `$t:s` is a zsh modifier, so write `"${t}:s"`. The scripts in the repo use bash
  shebangs.
- Put temporary files in the session scratchpad, never in the repo root. Use `run_in_background` for long runs.
- Never use `pkill`, `killall` or a `kill $(pgrep -f PATTERN)` loop. They match the shell that runs the command,
  because its command line contains the pattern. Two times, that killed the shell of the session.

  List the processes with `pgrep -a NAME` (or `pgrep -x cc1`, by process name). Then run `kill PID` with the numbers
  in a separate command. The same applies to a wait: `until ! pgrep -f PATTERN` matches its own shell and never
  ends. Wait for a file that the job writes, or use `pgrep -x NAME`.
- Do not build while a test that is sensitive to time runs. The build deploys a new runtime into `recompiled/` of
  the data folder, and it loads the CPU.
- Do not use `sudo` or install system packages. The user installs them.
- The context is small. Never print a whole log, a whole disassembly or a ninja log. A game log (`<id>.log`) grows to
  megabytes. Use `grep -n`, `tail`, or `tools/disasm.py` on one function.

## Build and run

| Task | Command |
| --- | --- |
| Build the runtime (with hactool in its driver) and the third-party libraries. The build deploys to each game in `recompiled/` of the data folder (`~/.local/share/scarletnx/` on Linux, `SNX_RECOMPILED_DIR`). | `cmake --preset default -B build && cmake --build build`. On Windows, run `scripts\bootstrap.ps1` one time, and `Set-ExecutionPolicy -Scope Process Bypass` and `. scripts\env.ps1` in each window. |
| Cross-build for Windows (llvm-mingw on PATH) | `cmake --preset windows-cross && cmake --build --preset windows-cross` |
| Extract a dump | `build/scarletnx -x "Game.xci" --name Game [--update u.nsp]` |
| Recompile a game into `recompiled/<id>/` of the data folder. The folder has the title ID as its name, or the name that you give after the folder. | `build/scarletnx -r work/Game` |
| Run with a script of inputs and a screenshot | `cd ~/.local/share/scarletnx/recompiled/<id> && ./<id> --seconds=60 --shot=/path/out --script=ms:hexbuttons,...` |
| Name addresses or disassemble game code | `tools/symbols.py work/Game ADDR...` / `tools/disasm.py work/Game FUNC` |
| Summarize a log (also the log of a player), or the game reports on GitHub | `build/scarletnx --scan-log LOG [--format markdown]` / `scripts/game-reports.py index [--title-id ID]`. The `scarletnx` MCP server (`build/scarletnx --mcp`, `.mcp.json`) has both, and the code of the game. Its GDB tools (`mcp_gdb.c`) debug a game that starts with `-S` or `-s`. |
| Run the tests | `ctest --test-dir build` (`-R swipc` for the IPC generator) |

Clang is the only compiler. The configure step stops on any other compiler. The recompiler builds game code with LLVM,
its only backend, and the build must have LLVM. The third-party libraries are CPM packages, with their versions in
`cmake/dependencies.cmake`. The build downloads them one time into `.cache/cpm`, and builds them in the same tree as
the runtime.

The runtime finds its game module by its own file name. For this reason, each game has its own copy of the runtime,
with the name of the game. The deploy step of the build makes these copies. `tools/a64dec` generates the A64 decoder
from `a64.decode` of QEMU and `a64.profile` of ScarletNX (`src/common/cpu/aarch64/decode/`). The LLVM emitters
(`src/common/cpu/recompiler/llvm/ir_int.c`, `ir_ldst.c`, `ir_fpu.c`, `ir_vec*.c`) come from `translate-a64.c` of
QEMU.

Check a change to the decoder or the emitters against `qemu-aarch64` with
`ctest --test-dir build -R llvm_qemu_differential`. Give `--sweep` to the binary for more words and states.
`tests/llvm_qemu_expected.txt` lists the groups that still differ. A new group that differs makes the test fail. A
group in the list that no longer differs also makes the test fail.

Recompile the game code (`_code.so`) only when one of these changes. Together they make the ABI between the generated
code and the runtime:

- `src/common/cpu/recompiler/codegen.c`
- the decoder (`src/common/cpu/aarch64/decode/`, `a64_decoder.c`)
- `loader.c`
- the backend (`src/common/cpu/recompiler/llvm/`, `src/nx/loader/module_*.c`)
- anything in `src/common/cpu/aarch64/`.

If a change there keeps `SNX_ABI` (`cpu.h`), the runtime loads and runs the old code and gives no warning. If you
increase `SNX_ABI`, the runtime refuses each module that a build made before the change. Then you must recompile
each game.

## Where things are

| Area | Files |
| --- | --- |
| C99 host driver (`src/nx/runtime/driver/`) | `driver.c` (dispatch), `extract.c` (XCI/NSP), `recompile.c` (AOT workflow/data), `toolchain.c` (runtime deploy build); `src/nx/loader/loader.c` (NSO/NRO, metadata), `src/common/cpu/recompiler/codegen.c` (functions) + `src/common/cpu/aarch64/a64_decoder.c` (the generated decoder, from `decode/`), `src/common/utilities/common.c` (host APIs); the LLVM backend: `src/common/cpu/recompiler/llvm/` (IR emitters ported from QEMU, ELF/COFF/Mach-O linkers, `rtlib.c`, `code_loader.c` loading objects into an in-process code arena, `gdb_jit.c` handing them to GDB under the `gdb_jit` setting, `jit_service.c` compiling missed guest code at run time) + `src/nx/loader/module_llvm.c` |
| Generated-code ABI | `src/common/cpu/aarch64/`: `cpu.h` (with `SNX_ABI`), `cpu_helpers.c` (compiled into each game module, with the topic files it includes from `helpers/`: `fp.c`, `fp_arithmetic.c`, `integer.c`, `crypto.c`, `vector.c`) |
| The recompiler as a library (`docs/LIBRARY.md`, #171) | `src/common/cpu/recompiler/snx_recompiler.h` (the interface), `library.c` (code in memory through the LLVM backend and `llvm/link.c`, a small descriptor instead of the NX `SnxModule`, loaded from memory), `CMakeLists.txt` (`scarletnx-recompiler`, one archive of the backend's objects, installed with a CMake package), `tests/recompiler_library.c` |
| 32-bit games (A32/Thumb) | `src/common/cpu/arm/` (the block compiler, `README.md`; `rt_helpers.c`, what blocks leave to the backend), `src/nx/loader/module_arm.c` (block discovery, the `SnxArmModule`), `src/nx/runtime/arm.c` (thread loop, block tables, run-time compiles and hints, the NX `SnxArmRt`), `snx_svc32` in `hle/svc/svc.c` (the 32-bit SVC registers, generated from `hos.svc`), `mem_layout32` in `memory/mem.c`; `tests/nx_arm32_smoke.py` runs a synthetic one |
| Startup | `src/nx/runtime/`: `main.c` (startup, loading the game module, the shader loading screen before the game's first thread: `prepare_wait`), `options.c` (the .ini), `settings.txt` (every setting, the game's, the launcher's and the recompiler's: `tools/settingsgen` generates `snx_settings.h`, `struct Settings` and `g_settings`, member names from the settings' names, and their tables, with LLVM's passes and options filled in from the LLVM built against; `cmake/settings.cmake`), `ini.c` (reading and writing a table's settings), `clock.c` (guest time), `rtapi.c` (what the game module calls), `crash.c`, `present.c` (vi's present and the frame pacing), `loader.c` (with `loader_segments`, the executables' segments for the shader pass), `entry.c`, `startup.c` (switches parsed before loading), `gdbstub.c`, `guest_jit.c` (the runtime JIT's NX side) |
| Kernel and memory | `src/nx/hle/kernel/`: `kernel.c` (handles, waits, events), `thread.c` (threads, the per-core lock), `sync.c` (mutexes, condition variables, address arbitration, WaitSynchronization), `debug.c` (backtraces, dumps), `ipc.c` (HIPC/CMIF parsing and replies, sessions, domains, the service registry); `src/nx/hle/svc/`: `svc.c` (the SVC handlers, `svc_<Name>`), `hos.svc` (Eden's SVC declarations: `tools/svcgen` generates each SVC's registers in both ABIs and the tables by number, which the NX modules call through `RtAPI.svcs`), `svc_mem.c` (memory SVCs, GetInfo); `src/nx/memory/mem.c`, `own.c` (guest memory the GPU owns, trapped until the CPU touches it: `docs/GPU_OWNERSHIP.md`) |
| IPC interfaces | Every service interface is declared in a `.swipc` file beside its C file (SwIPC's language, `docs/IPC.md`). `tools/swipc/swipc.c` (C99) generates the dispatchers into the build folder (`snx_swipc` in `cmake/swipc.cmake`, the list in `src/nx/CMakeLists.txt`). A service's C file includes its generated `.swipc.inc` and defines one static handler per command that isn't a `@stub`, `nn_ns_IFoo_Command(SvcObj* self, args..., outs...)`. A new command goes in the `.swipc` file first |
| Services | `src/nx/hle/services/`: one file per service family (`sm.c`, `am.c`, `set.c`, `time.c`, `acc.c`, `audio.c` (hwopus decodes with FFmpeg), `misc.c` for the small ones, `services.c` registers them), `audren.c` (the audio renderer's update), `pl.c` (shared fonts), `hid.c`, `vi.c`, `ldr.c`, `network/` (bsd, nifm, dns), `nvdrv.c` (nvhost devices, syncpoints); `src/nx/hle/filesystem/` (`fs.c`, `fs_tree.c`) |
| GPU | `src/nx/gpu/`: `gpu.c` (GPFIFO, the GPU thread), `maxwell/` (`engines.c` 3D engine methods, `mme.c` macros, `compute.c`, `fermi2d.c`, `dma.c` (both hand their copies to the renderer; their CPU references, which the tests hold the GPU to, are `tests/support/fermi2d_ref.c` and `dma_ref.c`), `maxwell3d.c`, `write_pages.c`: the last GPU-side write to each page), `renderer.h` (the `Renderer` table for Vulkan, `g_renderer`), `renderer.c` (shared renderer state), `shader/` (Maxwell to SPIR-V: `shader.c` handles program hashing and flow, `decode.c` the decoder, its matcher generated from `maxwell_opcodes.def` by `tools/shaderdec`, `spirv_translate.c` and `spirv_compute.c` emit stages through `src/common/utilities/spirv_emit.c`, `corpus.c` records shaders, `shipped.c` finds the programs a game ships in its files and executables), `shipped_pass.c` (the walk over those files and executables that hands each program to the renderer), `texture/` (`depth.c`: packed depth/stencil texels; `blocklinear.comp` deswizzles and swizzles on the GPU, `texconv.comp` converts formats the host can't take, `docs/BLOCKLINEAR.md`), `nvn_trace.c` (`nvn_trace`: the NVN functions a game resolves and calls); `tests/support/nvn_control.c` and `nvn_command_gap.c` decode NVN's macro calls and Maxwell methods' write effects, built into their tests (`docs/NVN_HLE.md`) |
| Vulkan renderer | `src/nx/gpu/vk/`: `vk.h` (lists the parts), `device.c` (instance, device, queues, swapchain, VMA), `cmd.c` (frames in flight, staging), `surface.c` and `format.c` (render targets, formats), `texture.c` (textures, samplers), `astc.c` (ASTC compute uploads), `blocklinear.c` and `texconv.c` (the GPU's deswizzles, swizzles and format conversions), `buffer.c` (guest memory as buffers), `pipeline.c` (shader modules, pipelines, the shaders kept across runs and those the game ships), `pipeline_file.c` (the files they are kept in, `.vkshaders` and `.vkshipped`), `render.c` (rendering passes, clears, draws), `compute.c` (compute on the compute queue, results landing in guest memory), `owned.c` (results kept on the GPU, published over guest memory, landed when the CPU touches it), `dma.c`, `blit.c`, `nvdec.c` and `vic.c` (the DMA engine, the 2D engine's blits from memory, NVDEC pictures, with Vulkan Video under the experimental `vulkan_video` setting, and VIC, all on the GPU), `renderer.c` (its side of the renderer interface, presenting), `vma.cpp` (VMA's implementation); Vulkan-Headers, volk and VMA are CPM packages (`cmake/dependencies.cmake`) |
| Shader corpus | `--shader_corpus=dir` (the `[Debug]` setting `shader_corpus`) records each translated shader; `build/snx-shaderc dir --validate` translates it directly to SPIR-V and validates it with `spirv-val`, which must be on PATH (`--out DIR` from two builds, diffed, shows a translator change kept the output) |
| Video | `src/nx/gpu/video/`: `host1x.c` (IOVA, ioctls, a channel per nvdrv NVDEC or VIC fd, each NVDEC one with its own decoder), `nvdec.c` (H.264 and VP9 with FFmpeg's libavcodec, the picture laid out in the surface its job names on the GPU), `vic.c` (the jobs VIC composes on the GPU, `vic_compose.glsl`); their CPU references for the tests are `tests/support/nvdec_ref.c` and `vic_ref.c` |
| Platform | `src/nx/runtime/platform/`: `plat.c` (logging, fatal), `plat_posix.c` and `plat_win32.c` (threads, locks, time, memory, files per OS), `profiler_win32.c`, `unattended.c` (scripted input, timed exit, screenshots, shared by both backends), `overlay.c` (the in-game menu, drawn with the renderer's UI quads), `prepare_screen.c` (the shader loading screen before the game, drawn the same way), `backend/sdl3.c` (Linux and Windows, windowed or headless), `backend/gamepad.c` (SDL gamepads, each player's mapping and settings); `src/common/platform/runtime.rc` and `runtime.manifest`, every Windows program's resources (the UTF-8 code page, the icon) |

The components of the NX runtime are CMake object libraries in `src/nx/CMakeLists.txt`: `core`, `kernel`, `hle`,
`video`, `gpu`, `platform`, `shader` and `vk`. Game modules compile the ABI helpers separately. Write includes from
`src/` (`#include "nx/gpu/vk/vk.h"`).

Declare a function or a global that another file uses one time. Put the declaration in the header next to the file
that defines it (`hle/kernel/kernel.c` and `hle/kernel/kernel.h`). Make everything else static. The build enforces
this with `-Werror=missing-prototypes` and `missing-variable-declarations`.

## Skills and agents

The skills in `.claude/skills/`:

- `snx-build`: how to build the runtime and the games, the deploy step, the Clang presets, and what fails with no
  message.
- `snx-run`: how to run the game with no user: scripted input, screenshots, logs, and repeat runs for intermittent
  bugs.
- `snx-crash`: from a crash report or `svcBreak` to the mechanism, with the symbol and disassembly tools.
- `snx-service`: how to implement or fix an HLE service for what the SDK code of the game expects.
- `snx-code-quality`: the C rules of RFC #142 (strict ISO C99, no redundant state, one allocation for each owner)
  for C in `src/`.
- `snx-gpu-shader`: how to write and optimize our compute shaders (constant tables, bit operations, uniform branches,
  fewer fetches, workgroup structure). It also tells how to prove that they give the bytes of the CPU reference.
- `record-lesson`: where a lesson goes, so that the next session finds it.
- `code-audit`: the audit and fix loop in many passes, with the `snx-*-reviewer` agents in `.claude/agents/review/`.
- `ste100`: the ASD-STE100 rules for the Claude files and for agent prompts and reports, and the checker that the
  hooks run.

The agents in `.claude/agents/` keep disassembly and logs out of the main context:

- `crash-triage` (read-only): symbolizes and disassembles a crash, and reports the mechanism with its evidence.
- `sdk-scout` (read-only): finds what a function of a game or of the SDK does, and what it expects from the runtime.

The domain experts in `.claude/agents/experts/` give advice, design or implementation. The prompt says which, and if
the agent can build and run. Only one agent at a time can build and run.

- `snx-c-expert`: ISO C, undefined behavior, `__atomic` and the memory model, C99 as #142 requires, LLP64.
- `snx-kernel-expert`: the Horizon kernel (SVCs, threads, sync, memory) and the Linux and Windows kernels under it.
- `snx-arm64-expert`: the exact semantics of ARMv8-A userspace (EL0) for the decoder profile and the IR emitters of
  the recompiler.
- `snx-emu-expert`: how Ryujinx, the yuzu family, Citra, Cemu and others solved a problem, with the license of the
  code.
- `snx-vulkan-expert`: Vulkan 1.3 and SPIR-V, synchronization, lifetimes, and how Maxwell state maps onto Vulkan.
- `snx-perf-expert`: how to profile and judge optimizations with perf, bpftrace, heaptrack and llvm-mca.
- `snx-gamemath-expert`: math, algorithms and physics in the runtime, the HLE services, the shader translator and
  the renderer. Examples are numerics, linear algebra, DSP, sensors, color and time. It also knows the poor
  algorithms to reject there.

## Git

- `origin` is `https://git.doughston.dev/GRID0-net/Inkypaint`. All the repositories of the GRID0-net organization
  live under `https://git.doughston.dev/GRID0-net/`, and each one pushes there. `github` is the old GitHub copy
  (`git@github.com:GRID0-net/Inkypaint.git`), `personal` is `git@github.com:doughston/Inkypaint.git`, and `upstream` is
  `https://github.com/scarletnx/ScarletNX` (public). Push only when asked. Never force-push a pushed branch.
- Releases: a pushed `v*` tag runs `.github/workflows/release.yml`, which builds Linux (`scripts/package-linux.sh`, in
  Ubuntu 22.04), Windows (`scripts/package-windows.sh`, cross-built on Linux) and macOS (`./inkypaint.sh launcher`)
  and publishes them as the tag's release. `checks.yml` runs `tests/tracked_material.py` on every push.
- Commit subjects use a bracketed area prefix (for example, `[gpu]` or `[build]`) followed by an imperative sentence.
  The body says why, and how it was verified. Check
  every claim in the message against the staged diff.
- In files shared with upstream, comments and docs say what a game did, not which game it was, so they merge
  cleanly. inkypaint's own files and commit messages may name Splatoon 3.
- Stage files by name, and check `git diff --cached --stat` right before committing: a commit takes everything
  staged, including a `git mv` or `git rm` from earlier in the session. Commits end with the `Co-Authored-By` line
  the session's instructions give.

## Text for users

README, ROADMAP, commit messages, and the messages that the runtime prints for players are plain prose. They have no
em dash between clauses, no semicolon between sentences, and no spaced hyphen as a dash. They have no rule-of-three
flourishes. This rule does not apply to code comments. The Claude files follow ASD-STE100 (the first rule above).

## Lessons that cost a session

- The stream library of NVIDIA has tables of 128 entries, one entry for each syncpoint
  (`NvRmChannelNumSyncPoints` is a stub that fails). Each syncpoint comes from `syncpt_alloc()` in
  `hle/services/nvdrv.c`.
- The SDK asserts (`svcBreak`) when a service answers in a way that real hardware never does. An example is an npad
  that reports two styles. Look for the condition of the assert in the caller before you change anything else.
- A service that "does nothing" can still stop a game. The movie player of CRI waits until the audio service
  releases the audio buffers.
- In NVN dual vertex programs, VertexA (slot 0) writes the position, and VertexB writes the varyings. Without
  VertexA, the screen is black, and each draw call succeeds.
- The old runtime build of the recompiler dropped the H.264 decoder (OpenH264 at that time) with no message. This
  occurred when the library was not there, and movies stayed black. Now only CMake builds the runtime, and it fetches
  FFmpeg with the other libraries.
- SPIR-V lets the driver assume that a shader has no infinities or NaNs, unless the shader declares
  SignedZeroInfNanPreserve. Maxwell shaders use infinities and NaNs (the compiler of NVIDIA makes -inf with
  `MUFU.LG2` of zero). Without the declaration, the lighting showed NaN blocks. The direct SPIR-V emitter declares the
  float controls that `spirv_translate.c` requests for supported shader modules.
- The setup of a draw must not submit to the GPU or wait for it (`vk_finish`, or a readback like `vk_surf_flush`). The
  descriptor pools and staging of a frame now live until its next present. But a wait lands storage results into
  guest memory that the setup possibly read before. So the draw starts its setup again when `vk_submit_number()`
  changed. Copy on the GPU instead.
- A render target with a wrong guest extent corrupts memory. It is not a local bug. The renderer took a 3D color
  target as an array, because the old Maxwell decoder read the volume bit from the wrong register (now `nvn_draw.c`).
  The target spanned 63 MB. Its
  write-backs replaced the movie frames of a game and the history of its temporal upscaler. Its flushes cost 24 GPU
  waits in each frame.

  Look for this when the image breaks in places that share nothing, and the frame rate falls too. Then first log
  `rt_bytes()` of the targets that the renderer flushes.
- The submodule pins were wrong for a week of commits. A `git submodule add` records the tip of the default branch,
  not the tag that you check out after it. The libraries are now CPM packages (`cmake/dependencies.cmake`), each a
  release URL with its SHA-256. A bump changes both, and the build checks the hash against the download. The
  `OPTIONS` of CPM become cache variables of the whole build.
- A check of `tests/gui_sdl.c` can fail on Windows alone because of the state that an `#ifdef SNX_XDG` block
  leaves. Those blocks run on Linux only. One of them presses ESC on the Keys page, and ESC clears `app->message`
  before the next check reads the tips. CMake registers `gui_sdl_events` only when `NOT APPLE`, so the Mac builds
  `snx-test-gui-sdl` and runs it in no test. Run it by hand (`snx-build`, "The screen tests"). Then look at the frame
  that the check failed on.
