# Splatoon Raiders development

Raiders (`0400380020056000`) is an experimental Switch 2 target. Accepting its dump and compiling its CPU code does not yet establish that it can render or play correctly.

## Preparing a decrypted dump

Select **Splatoon Raiders** in the launcher, then choose the directory containing both `exefs/main` and the `romfs` directory. Select **Prepare Splatoon Raiders**. This route does not run extraction or ask for decryption keys. The driver checks the input title; selecting Raiders does not turn an unrelated game into a supported input.

Both launchers pass the selected title through `INKYPAINT_EXPECT_TITLE` during recompilation. The driver rejects a mismatched main program before compiling, including another supported Splatoon title. This guard has been implemented but has not yet been built or exercised under the current static-only work constraint.

The command-line equivalent is:

```sh
/path/to/scarletnx -r /path/to/decrypted-raiders --outdir /path/to/recompiled --jobs 4 -O 2
```

The source folder is remembered separately for each title. Executables, settings, logs and mods use `recompiled/<title ID>/`, so changing the selected game changes which settings the launcher edits. Game settings save as they are edited. The LinkSol patch downloader currently provides Splatoon 3 patches only and refuses to install them for Raiders.

Keep an untouched backup before importing an existing save. Development tests use a copy of the Eglantine save and isolated configuration/data/cache directories.

## Verification and remaining work

- A complete Linux x86-64 compile finished: 259,610 functions, 390 compilation units.
- Diagnostic runs now pass the original authenticated-return, RCpc-load and pointer-stripping failures and reach game startup; rendering is not verified.
- The recompiler now selects the Raiders CPU extension profile for AOT analysis and runtime JIT. Pointer authentication follows the EL1-disabled model: signing/authentication preserve the pointer; combined returns and branches still transfer control. This does not emulate enabled PAC keys or PAC failure handling. XPAC pointer stripping and PACGA generic generation now have tested implementations; PACGA uses QARMA5 and the virtual CPU model's immutable zero APGA key.
- The NVN driver version reader now stops at authenticated returns. Raiders previously appeared as API 4.39 because it read a constant from the following function; the corrected static scan identifies API 231.39. Synthetic version-reader regressions pass.
- Synthetic tests execute authenticated returns/branches and signing/authentication hints through both compiled and JIT paths. The original Switch CPU profile is retained for other games.
- NVN2 compute programs get the bank 0 layout their control section gives: their buffers from 0x10, then their texture and image handles. The title screen's 3D scene renders in a 70 s headless run.
- The title screen's upscaler is a tensor-core network (HMMA) that the lowering refuses. A bilinear scale on the GPU stands in for it, from the texture at bank 0 + 0x90 into the image at + 0xa0, after LinkSol Eglantine. This is a stand-in and not the game's upscaler. It reconstructs and sharpens nothing. The program ends by decoding its result from sRGB to linear, so the stand-in decodes too when it finds that decode in the program, as Eglantine does. Without it the frame came out washed out.
- The Qt launcher builds, its per-title path tests pass, and its Raiders setup screen has been rendered in an isolated configuration.
- Swift launcher changes require a macOS build and interactive validation.
- A refreshed diagnostic module allocates its 3200 MiB heap and reaches native graphics and display initialization. This retry uses `--memory_fit_mode=1`: automatic fitting can currently lower the advertised pool below the game's fixed graphics reservation. The native display adapter and core-5 scheduling pass their tests and live boot reaches shader loading through the new NVN2 program-builder API. NVN2 control parsing and an Ampere-to-Maxwell translation bridge are wired into the renderer, but no live shader submission or rendered frame has been verified. Gameplay remains unverified.

## Boot audit

[Boot compatibility matrix](RAIDERS_BOOT_COMPATIBILITY.md) records the Eglantine reference calls, confirmed fixes and remaining Switch 2 gaps. Regenerate the payload-free inventory with `tools/eglantine_boot_audit.py`.

## Research references

[nxnative's Raiders notes](https://github.com/seedds/nxnative/blob/main/dm/games/0400380020056000/README.md) report working opening gameplay on an M4 Pro, including Switch 2 memory requirements, NVN2 API 231.39 and shader issues. This is evidence about that project, not verification of Inkypaint. [pokopia-recomp](https://github.com/drakolordx7/pokopia-recomp) also documents a Switch 2 Vulkan/NVN2 runtime. Their ABI and shader work are useful references; any imported implementation must retain its license and credits.

## Current work constraint

Development currently proceeds through static discovery and implementation only. Builds, automated tests and game launches are deferred until the user authorizes them again. Prior diagnostic launches caused host memory and I/O pressure, with NVIDIA system-memory allocation failures in the kernel log. Normal startup responsiveness is not verified.

Auto memory fitting now rejects a host budget below the current 9,809 MiB guest-pool model before graphics initialization. Raiders' fixed startup reservations cannot be scaled down with the existing Switch 1 fitting policy. This conservative guard is unbuilt and untested, and is not a measured host-memory requirement or a solution to the driver's allocation pressure. The explicit fitting-Off mode bypasses Auto and retains its prior behavior.

The latest traces show a progressing BC texture border-fill sequence using repeated 16-byte reads from one source block and writes down another texture’s right edge. This is an initialization bottleneck, not evidence of an infinite loop. The queued-mapping experiment was reverted; the source retains readback phase counters for future diagnosis.

## Recompiling quickly

`tools/raiders_recompile.sh [dev|fast|full] [JOBS]` recompiles the test build. It always uses the same cache folder
(`local/upstream-validation/cache`), because the unit cache keys each compiled code unit on its IR: a change that
leaves a unit's IR alone takes the unit from the cache, so a recompile takes seconds to a minute and not an hour.
Do not clean that folder. `dev` is `-O0` for testing the runtime, `fast` is `-O2` with `llvm_batch=ipo`, and `full`
is the release `-O2`. The script keeps the old module until the new one is complete.

