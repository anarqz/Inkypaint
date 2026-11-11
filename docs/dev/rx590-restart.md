<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the ScarletNX contributors -->
# RX 590 primitive restart investigation

The supplied RX590 GME report runs Windows, AMD proprietary Vulkan driver 2.0.279
(marketing string 26.5.2), and build bed47f8. It presents 309 frames, then first
reports device loss in the graphics vkQueueSubmit2 call at 43.52 seconds. The
fault extension reports no fault details. This identifies the failed submission,
not the draw that caused the reset.

The log also warns that native primitive restart can reset GCN 4 GPUs, but leaves
it enabled. Dolphin documents the same driver problem in
[its Vulkan setup](https://github.com/dolphin-emu/dolphin/blob/257a6d0eac/Source/Core/VideoBackends/Vulkan/VulkanContext.cpp).
This is a plausible cause to isolate, not a confirmed diagnosis from the log.

## Candidate workaround

On AMD proprietary Windows drivers, device IDs 0x67df (Polaris RX 470/480/570/580/590)
and 0x6fdf (the reported RX590 GME) now ban native primitive restart. Other devices
retain their existing path. The compatibility table owns this choice, including
the existing vulkan_ban_ignore override for controlled driver retesting.

For direct indexed draws, a compute dispatch generates restart-free indirect
commands for each run between markers. Empty slots draw nothing. The commands
keep run order, instance order, first index, vertex offset and first instance.
Indices that an earlier GPU operation produced stay on the GPU. No index scan or
command readback waits for the CPU.

This costs a compute dispatch, a rendering pass break, and 20 bytes per source
index per instance. Very large draws can exceed the device's storage buffer
limit. Those draws are counted as skipped and logged. Indirect guest draws with
restart, transform feedback, geometry/tessellation stages, and fragment shaders
that read primitive IDs are also explicitly skipped: splitting those draws needs
additional emulation. The workaround must not silently change their semantics.

## Verification and hardware retest

The regression tests cover compatibility matching, command generation at all
three index widths, markers at run boundaries, negative vertex offsets and
multiple instances. The offscreen Vulkan tests force the fallback on any GPU,
including indices produced by a GPU copy. They compare rendered pixels and
check that generating the commands adds no CPU finish.

Run the local checks with:

```sh
cmake --build build/macos --target snx-test-vk-bans snx-test-texconv-glsl snx-test-vulkan -j2
ctest --test-dir build/macos -R '^(vk_extension_bans|texconv_glsl|vulkan_index_restart)$' --output-on-failure
```

On 2026-11-11, all three focused tests passed on Apple silicon through MoltenVK,
including the real SPIR-V dispatch and rendered-pixel checks. The full
vulkan_headless suite stopped earlier at check_draw_storage_stages, at its
geometry-stage storage-map assertion. It did not reach the index tests. There
is no local game data in this checkout, and no Windows cross compiler was
available, so neither the game scene nor a Windows build was tested here.

The RX590 retest needs a rebuilt Windows runtime. This renderer change does not
change the generated game-code ABI, so it does not require recompiling the game.
Keep the same save and settings, and repeat the reported opening scene at least
three times, continuing beyond the squid's appearance. Keep each run's log.

The new log must say:

```text
vulkan: native primitive restart off: indexed runs become restart-free draws on the GPU
```

Check the logs for device loss, restart-free draws left out, and skipped draws.
A successful build or an Apple GPU test cannot establish that the AMD driver
reset has stopped. The RX590 result remains pending until those runs pass.
