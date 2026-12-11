# inkypaint (a ScarletNX fork)

inkypaint is a static recompilation port of Splatoon 3, one build of it: the base game `0100C2500FC20000` with the
12.0.1 update (`v2883584`). It is a fork of ScarletNX, a Linux-first static recompiler for Switch games. The
recompiler translates ARM64 code to LLVM IR and compiles it into a game module (`recompiled/<id>/<id>_code.so`, by
title ID). The runtime in `src/nx/` emulates the OS (kernel, IPC, services) and the GPU. The GPU part takes Maxwell
command buffers and shaders, and draws them with Vulkan.

The first target is macOS on Apple silicon (MoltenVK), then
Windows and Linux. `README.md` has setup, `ROADMAP-INKYPAINT.md` inkypaint's plan, `docs/dev/roadmap.md` upstream's plan,
and `docs/dev/architecture.md` how the parts fit. This file holds the rules that sessions get wrong, and it points to the
skills that hold the procedures.

## inkypaint specifics

- This fork has no 3DS, Vita, GBA or Linux ABI driver. `upstream` is ScarletNX (`git fetch upstream && git merge
  upstream/main`). Keep changes to shared runtime files small and local, so that merges stay easy. Put the own code
  of inkypaint in files of its own (`src/nx/runtime/driver/inkypaint.c`).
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
- **A build is not a test.** To verify a runtime change, run the game (`snx-run` skill) through the scene that the
  change affects. The commit says what you ran. Run a fix for a crash enough times to show that the crash stopped.
  One run that passes is not sufficient for an intermittent crash.
- **Find the mechanism.** A fix explains why the game does what it does: what the game or SDK code expects
  (`tools/disasm.py`), and what the runtime gave it instead. Do not use changes of time or retries. Syncpoints above
  127 "worked" for a whole session, and all that time they wrote over the heap of the game.
- **Licenses.** ScarletNX is GPL-3.0-or-later (`LICENSE`). A new file starts with
  `SPDX-License-Identifier: GPL-3.0-or-later` and the copyright line of the project. You can port code under
  GPL-3.0, GPL-2.0-or-later (yuzu, suyu, sudachi, Citron, Eden), LGPL, MIT, BSD, ISC, zlib or Apache 2.0. Keep its
  copyright lines, name where it came from (Ryujinx is MIT), and list it in `docs/CREDITS.md`. You cannot port
  GPL-2.0-only code.
- **References.** The primary references are Switchbrew and the behavior of the SDK, from its disassembly. For
  how Horizon behaves, the reference is Atmosphère (the kernel of Mesosphère, the services of Stratosphère). It is
  GPL-2.0-only, so read it and never port it.
- **GPU work stays on the GPU.** Compute shaders do the swizzles, deswizzles, format conversions and decodes of
  surfaces (`docs/layers/gpu/blocklinear.md`), with no CPU fallback. The CPU copies guest memory to and from staging in whole
  ranges and nothing more. Never read GPU or PCIe-mapped memory from the CPU. A readback is the last resort, for
  bytes that the CPU of the guest must see. It reads host-cached memory that the GPU copied into.
- **Test-only code lives in `tests/`.** `src/` holds what the programs of ScarletNX build and ship. Some code only
  tests compile: a CPU reference for the output of the GPU, a decoder or a helper. Put it in `tests/support/`, with
  its declarations in a header beside it, never in a runtime header. Examples are the CPU decoders of ASTC, ETC2 and
  BCn, the `*_ref.c` engine references and the NVN decoders. Tests include it as `"support/name.h"`.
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
with the name of the game. The deploy step of the build makes these copies. `tools/decodetree` generates the A64 decoder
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

### C99 host driver (`src/nx/runtime/driver/`)

- `driver.c` (dispatch), `extract.c` (XCI/NSP), `recompile.c` (AOT workflow and data), `toolchain.c` (the runtime
  deploy build).
- `src/nx/loader/loader.c` (NSO/NRO, metadata).
- `src/common/cpu/recompiler/codegen.c` (functions) and `src/common/cpu/aarch64/a64_decoder.c` (the generated
  decoder, from `decode/`).
- `src/common/utilities/common.c` (host APIs).
- The LLVM backend: `src/common/cpu/recompiler/llvm/` and `src/nx/loader/module_llvm.c`. The backend has the IR
  emitters from QEMU, the ELF, COFF and Mach-O linkers, and `rtlib.c`.
- In the backend, `code_loader.c` loads objects into a code arena in the process. `gdb_jit.c` gives them to GDB
  under the `gdb_jit` setting. `jit_service.c` compiles guest code that the recompile did not find, at run time.

### Generated-code ABI

- `src/common/cpu/aarch64/`: `cpu.h` (with `SNX_ABI`) and `cpu_helpers.c`.
- Each game module compiles `cpu_helpers.c`. It includes the topic files from `helpers/`: `fp.c`, `fp_arithmetic.c`,
  `integer.c`, `crypto.c` and `vector.c`.

### The recompiler as a library (`docs/dev/library.md`, #171)

- `src/common/cpu/recompiler/snx_recompiler.h`: the interface.
- `library.c`: code in memory through the LLVM backend and `llvm/link.c`. It loads from memory, and it uses a small
  descriptor in place of the NX `SnxModule`.
- `CMakeLists.txt`: `scarletnx-recompiler`, one archive of the objects of the backend, with a CMake package for the
  install.
- `tests/recompiler_library.c`.

### 32-bit games (A32/Thumb)

- `src/common/cpu/arm/`: the block compiler (`README.md`). `rt_helpers.c` holds what blocks leave to the backend.
- `src/nx/loader/module_arm.c`: block discovery, the `SnxArmModule`.
- `src/nx/runtime/arm.c`: the thread loop, block tables, compiles and hints at run time, the NX `SnxArmRt`.
- `snx_svc32` in `hle/svc/svc.c`: the 32-bit SVC registers, which `hos.svc` generates.
- `mem_layout32` in `memory/mem.c`. `tests/nx_arm32_smoke.py` runs a synthetic game.

### Startup (`src/nx/runtime/`)

- `main.c`: the startup, the load of the game module, and the shader screen before the first thread of the game
  (`prepare_wait`).
- `options.c` (the .ini) and `ini.c` (it reads and writes the settings of a table).
- `settings.txt`: every setting, of the game, the launcher and the recompiler. From it, `tools/settingsgen` generates
  `snx_settings.h`, `struct Settings`, `g_settings` and the tables (`cmake/settings.cmake`).
- The member names come from the names of the settings. The LLVM that the build uses gives the passes and options of
  LLVM.
- `clock.c` (guest time), `rtapi.c` (what the game module calls), `crash.c`, `present.c` (the present of vi and the
  frame pace).
- `loader.c`: with `loader_segments`, the segments of the executables for the shader pass.
- `entry.c`, `startup.c` (the switches that the runtime parses before the load), `gdbstub.c`, and `guest_jit.c` (the
  NX side of the runtime JIT).

### Kernel and memory

- `src/nx/hle/kernel/`: `kernel.c` (handles, waits, events), `thread.c` (threads, the per-core lock), `sync.c`
  (mutexes, condition variables, address arbitration, WaitSynchronization) and `debug.c` (backtraces, dumps).
- `src/nx/hle/kernel/ipc.c`: the parse of HIPC and CMIF, the replies, sessions, domains and the service registry.
- `src/nx/hle/svc/svc.c`: the SVC handlers, `svc_<Name>`. `svc_mem.c` has the memory SVCs and GetInfo.
- `src/nx/hle/svc/hos.svc`: the SVC declarations of Eden. From it, `tools/svcgen` generates the registers of each
  SVC in the two ABIs, and the tables by number. The NX modules call them through `RtAPI.svcs`.
- `src/nx/memory/mem.c`, and `own.c`: guest memory that the GPU owns, with a trap until the CPU touches it
  (`docs/layers/gpu/ownership.md`).

### IPC interfaces

- A `.swipc` file beside its C file declares each service interface (the language of SwIPC, `docs/platforms/nx/ipc.md`).
- `tools/swipc/swipc.c` (C99) generates the dispatchers into the build folder. See `snx_swipc` in
  `cmake/swipc.cmake`, and the list in `src/nx/CMakeLists.txt`.
- The C file of a service includes its generated `.swipc.inc`. It defines one static handler for each command that
  is not a `@stub`: `nn_ns_IFoo_Command(SvcObj* self, args..., outs...)`.
- Put a new command in the `.swipc` file first.

### Services

- `src/nx/hle/services/`: one file for each family of services. Examples are `sm.c`, `am.c`, `set.c`, `time.c`,
  `acc.c` and `audio.c` (hwopus decodes with FFmpeg). `misc.c` holds the small ones, and `services.c` registers them.
- `audren.c` (the update of the audio renderer), `pl.c` (shared fonts), `hid.c`, `vi.c`, `ldr.c`, `network/` (bsd,
  nifm, dns), `nvdrv.c` (nvhost devices, syncpoints).
- `src/nx/hle/filesystem/`: `fs.c` and `fs_tree.c`.

### GPU (`src/nx/gpu/`)

- `gpu.c`: GPFIFO, the GPU thread.
- `maxwell/`: `engines.c` (the methods of the 3D engine), `mme.c` (macros), `compute.c`, `maxwell3d.c`, and
  `write_pages.c` (the last write of the GPU to each page).
- `maxwell/fermi2d.c` and `maxwell/dma.c` give their copies to the renderer. The tests compare the GPU with their CPU
  references, `tests/support/fermi2d_ref.c` and `dma_ref.c`.
- `renderer.h` (the `Renderer` table for Vulkan, `g_renderer`) and `renderer.c` (the shared state of the renderer).
- `shader/`: Maxwell to SPIR-V. `shader.c` does the program hashes and the flow. `decode.c` is the decoder, with its
  matcher from `maxwell_opcodes.def` (`tools/shaderdec`).
- In `shader/`, `spirv_translate.c` and `spirv_compute.c` emit stages through `src/common/utilities/spirv_emit.c`.
  `corpus.c` records shaders. `shipped.c` finds the programs that a game ships in its files and executables.
- `shipped_pass.c`: the walk over those files and executables, which gives each program to the renderer.
- `texture/`: `depth.c` (packed depth and stencil texels). `blocklinear.comp` deswizzles and swizzles on the GPU.
  `texconv.comp` converts the formats that the host cannot take (`docs/layers/gpu/blocklinear.md`).
- `nvn_trace.c` (`nvn_trace`): the NVN functions that a game resolves and calls.
- `tests/support/nvn_control.c` and `nvn_command_gap.c` decode the macro calls of NVN and the write effects of the
  Maxwell methods. Their tests compile them in (`docs/layers/gpu/nvn.md`).

### Vulkan renderer (`src/nx/gpu/vk/`)

- `vk.h` (it lists the parts), `device.c` (instance, device, queues, swapchain, VMA), `cmd.c` (frames in flight,
  staging).
- `surface.c` and `format.c` (render targets, formats), `texture.c` (textures, samplers), `astc.c` (ASTC uploads in
  compute).
- `blocklinear.c` and `texconv.c`: the deswizzles, swizzles and format conversions of the GPU.
- `buffer.c` (guest memory as buffers), `render.c` (render passes, clears, draws).
- `pipeline.c`: shader modules, pipelines, the shaders that the runtime keeps across runs and the shaders that the
  game ships. `pipeline_file.c` writes the files that keep them, `.vkshaders` and `.vkshipped`.
- `compute.c`: compute on the compute queue, with results that land in guest memory.
- `owned.c`: results that stay on the GPU. The runtime publishes them over guest memory, and they land when the CPU
  touches them.
- `dma.c` (the DMA engine), `blit.c` (the blits of the 2D engine from memory), and `vic.c` (VIC), all on the GPU.
- `nvdec.c`: NVDEC pictures on the GPU, with Vulkan Video under the experimental `vulkan_video` setting.
- `renderer.c` (its side of the renderer interface, and the present) and `vma.cpp` (the implementation of VMA).
- Vulkan-Headers, volk and VMA are CPM packages (`cmake/dependencies.cmake`).

### Shader corpus

- `--shader_corpus=dir` (the `[Debug]` setting `shader_corpus`) records each translated shader.
- `build/snx-shaderc dir --validate` translates the corpus directly to SPIR-V and validates it with `spirv-val`. The
  `spirv-val` tool must be on PATH.
- Run it with `--out DIR` from two builds and compare the output. Equal output shows that a translator change kept
  the output.

### Video (`src/nx/gpu/video/`)

- `host1x.c`: IOVA, ioctls, and a channel for each NVDEC or VIC fd of nvdrv. Each NVDEC channel has its own decoder.
- `nvdec.c`: H.264 and VP9 with libavcodec of FFmpeg. The GPU puts the picture in the surface that its job names.
- `vic.c`: the jobs that VIC composes on the GPU (`vic_compose.glsl`).
- The CPU references for the tests are `tests/support/nvdec_ref.c` and `vic_ref.c`.

### Platform (`src/nx/runtime/platform/`)

- `plat.c` (the log, fatal), and `plat_posix.c` and `plat_win32.c` (threads, locks, time, memory and files for each
  OS). Also `profiler_win32.c`.
- `unattended.c`: scripted input, the timed exit and screenshots, for the two backends.
- `overlay.c`: the menu in the game, which the UI quads of the renderer draw.
- `prepare_screen.c`: the shader screen before the game, which the runtime draws the same way.
- `backend/sdl3.c` (Linux and Windows, in a window or headless) and `backend/gamepad.c` (SDL gamepads, the map and
  the settings of each player).
- `src/common/platform/runtime.rc` and `runtime.manifest`: the resources of each Windows program (the UTF-8 code
  page, the icon).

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
- `game-tag`: the opaque tag that stands for a game in a commit message, an issue or a doc (`tools/game_tag.py`). It
  also checks a text for titles and title IDs.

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

- `origin` is `https://git.doughston.dev/LinkSol-Network/Inkypaint`. All the repositories of the LinkSol-Network organization
  live under `https://git.doughston.dev/LinkSol-Network/`, and each one pushes there. `github` is the old GitHub copy
  (`git@github.com:LinkSol-Network/Inkypaint.git`), `personal` is `git@github.com:doughston/Inkypaint.git`, and `upstream` is
  `https://github.com/scarletnx/ScarletNX` (public). Push only when asked. Never force-push a pushed branch.
- Releases: a pushed `v*` tag runs `.github/workflows/release.yml`. It builds Linux (`scripts/package-linux.sh`, in
  Ubuntu 22.04), Windows (`scripts/package-windows.sh`, a cross-build on Linux) and macOS (`./inkypaint.sh launcher`).
  Then it publishes them as the release of the tag. `checks.yml` runs `tests/tracked_material.py` on every push.
- Commit subjects use a bracketed area prefix (for example, `[gpu]` or `[build]`) followed by an imperative sentence.
  The body says why, and how you verified the change. Check every claim in the message against the staged diff.
- In files that upstream shares, comments and docs say what a game did, not which game it was. Then they merge
  cleanly. The own files of inkypaint and commit messages may name Splatoon 3.
- Stage files by name. Check `git diff --cached --stat` immediately before the commit. A commit takes all of the index,
  also a `git mv` or `git rm` from earlier in the session. Commits end with the `Co-Authored-By` line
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
- An Ounce game does not use Maxwell shaders. Its shaders are SM86 SASS, with 128-bit instructions.
  A previous session matched Maxwell tables against the wrong bytes. It recorded "Maxwell SASS" as a fact, and that
  was wrong.

  Before you trust a match of an ISA, find the end of a program in the bytes. On SM86, EXIT is `0x794d`, and a BRA
  to itself comes after it. `docs/platforms/nx/ounce.md` has the facts of the Ounce that the captures prove.
- `g_frames` counts presents, not frames with content. A hash that changes does not show that a frame has content.
  Look at the count of draws and skipped draws in the log, or take a screenshot.
- An Ounce game calls about 170 NVN functions that the Switch does not have. `tools/nvn_missing.py work/Game`
  lists the functions that `nvn.hook` does not implement for the API version of the game. Read the body of each
  function in the driver before you write its handler. Many are setters that store at a fixed offset.
- A check of `tests/gui_sdl.c` can fail on Windows alone because of the state that an `#ifdef SNX_XDG` block
  leaves. Those blocks run on Linux only. One of them presses ESC on the Keys page, and ESC clears `app->message`
  before the next check reads the tips. CMake registers `gui_sdl_events` only when `NOT APPLE`, so the Mac builds
  `snx-test-gui-sdl` and runs it in no test. Run it by hand (`snx-build`, "The screen tests"). Then look at the frame
  that the check failed on.
- A GPU lockup on MoltenVK is not a descriptor-limit problem. The `gpuEvent` report says `firmware-detected lockup`. A
  set of each shader's own bindings did not stop it, and neither did `MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=0`
  (`docs/hosts/apple.md` has the rates). Count the draws that a run skips before you trust a workaround. The runs that did
  not lock up skipped the over-limit draws. Measure an intermittent GPU fault over 8 runs of one route on one save.
- An Ounce game does not use Maxwell shaders. Its shaders are SM86 SASS, with 128-bit instructions.
  A previous session matched Maxwell tables against the wrong bytes. It recorded "Maxwell SASS" as a fact, and that
  was wrong.

  Before you trust a match of an ISA, find the end of a program in the bytes. On SM86, EXIT is `0x794d`, and a BRA
  to itself comes after it. `docs/platforms/nx/ounce.md` has the facts of the Ounce that the captures prove.
- `g_frames` counts presents, not frames with content. A hash that changes does not show that a frame has content.
  Look at the count of draws and skipped draws in the log, or take a screenshot.
- An Ounce game calls about 170 NVN functions that the Switch does not have. `tools/nvn_missing.py work/Game`
  lists the functions that `nvn.hook` does not implement for the API version of the game. Read the body of each
  function in the driver before you write its handler. Many are setters that store at a fixed offset.
- A vertex program can make a NaN position with 0 times an infinity. One game makes the infinity with the hardware's
  reciprocal of a zero parameter. The console's rasterizer drops the primitive that such a position describes.
  An NVIDIA GPU stops responding on one: no work for 15 s, then the loss of the device. The runtime cannot stop the
  driver, so the draws of such a program are left out. `skip_render_map.ini` in `src/nx/runtime`, which the build writes beside each
  game, names the programs of each title id, and the setting `skip_draw_program` names one program for any game. Both log a
  warning for each draw they leave out. Get a program's hash from the stall's checkpoint (`--vk_checkpoints`) and its
  vertex program from `--diag_draw`.
