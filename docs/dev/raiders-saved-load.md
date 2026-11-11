<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the ScarletNX contributors -->
# Raiders saved-game loading investigation

All three supplied logs were reported as saved-game loading failures. Two are
Windows runs of bed47f8-dirty. The third is a Linux run with no build revision.
They do not establish a save-format error or a GPU device loss.

The first Windows run stops presenting at 414 frames while large pipelines are
still compiling. It is closed at 28 seconds. The second is still reading assets
and presenting at about 60 FPS when its log ends at 97 seconds. The Linux run
lasts about 225 seconds: asset loading ends, compute and upload counts become
constant, and the loading screen continues to present at 60 FPS. This last log
establishes a persistent scene-loading wait, rather than just slow compilation.
None contains the blocked threads' stacks at that wait, or file-operation paths
and results that establish a failed save read.

## Confirmed shader defect

All three logs reject compute program 6a16b5386e442df8 with:

```text
CALL to 0x36b0 that the inlining can't take
```

The SM86 inliner scans from a CALL's destination to a later self-branch for a
RET. In this program, some predicated CALLs implement loop continuations.
Their own control flow reaches the main program's EXIT. A separate function
farther down has a RET, which the scan incorrectly attributes to the
continuations. Copying each continuation also copies its later CALLs, repeatedly
expanding the program until the inliner's copy limit rejects it.

The inliner now walks the continuation's reachable control flow, without
following nested CALLs into their callees, to decide whether it returns. A
continuation with no reachable RET becomes a branch. Actual returning
functions retain the existing inlining path. An indirect branch keeps the
conservative returning classification.

The regression in tests/shader_sm86.c generates this pattern synthetically.
It fails against the original implementation and passes with the fix. No game
shader bytes are included in the test or this document.

## Local checks on 2026-11-11

- The runtime builds on Apple silicon.
- shader_sm86 passes, including SPIR-V validation of the synthetic regression.
- The exact rejected program, captured locally, changes from translation failure
  to a module that passes spirv-val.
- A diagnostic installation was cloned from the launcher's app-data folder.
  The original installation and save were not modified. The first saved run
  stopped presenting at 708 frames. The fresh-save control continued to 5397
  frames over its 100-second run. With the patch and the original copied save,
  a 100-second run continued to 4943 frames without the earlier frame stall.

These Mac runs do not verify gameplay or prove the reported loading hang is
fixed. Their captured images are black, and MoltenVK rejects many shaders for
shaderFloat64 being unavailable, including the repaired compute program after
it now translates. That program still cannot execute on this test GPU.
Scheduling and shader-compilation timing also differ between runs. The loading
fix therefore remains unconfirmed on the testers' machines.

## Retest

Build the updated runtime. Recompiling the game's CPU code is not needed for
this shader change. Keep the existing save and repeat the failing load, allowing
at least as long as the Linux report. Verify that the CALL rejection above is
gone and that the scene actually becomes playable.

If the gears still spin indefinitely, press F5 while stuck and keep the log it
writes. A verbose run (-v) also writes threads.txt in the game's state/log folder
every 15 seconds. Capture it while the game is still stuck, before another run
overwrites it. The wait addresses and call stacks are needed to trace which
worker or completion event prevents the scene from finishing.
