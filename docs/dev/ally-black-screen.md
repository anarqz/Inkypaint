<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the ScarletNX contributors -->
# ROG Ally / SteamOS black-screen investigation

The supplied Splatoon 3 log identifies an AMD Ryzen Z1 Extreme with RADV PHOENIX,
Mesa 26.0.0-devel (driver version 25.99.99), and bed47f8-dirty. The tester reports
sound and a black screen. This is distinct from the RX590 Windows device-loss
report: this run records no device loss or shader-translation error.

The recording ends after ten seconds, with 232 frames presented. Its only
complete FPS sample is 16.8 FPS. It does not establish sustained full-speed
operation. The game is still reading assets near the end.

The automatic device path selects shared guest memory (UMA) and descriptor
buffers, because descriptor heaps are unavailable. One guest-memory import fails
and the renderer temporarily falls back to copies for that range. This is a
lead to isolate, not proof of the cause: imports are allowed to fail and the
code has an explicit copy fallback. The log does not identify which draws
produced visible pixels or include a captured frame.

Nondefault settings include asynchronous pipelines, dynamic resolution with a
120 FPS target, vsync off, and 16x anisotropy. The compatibility comparison below
holds the first two fixed to make first-frame rendering easier to assess.

## Tester comparison

Preserve the save and current settings. Launch from the game's directory:

```sh
./0100C2500FC20000 --vk_memory=1 --vk_descriptors_mode=0 --async_pipelines=0 --dynamic_resolution=0
```

Alternatively set the corresponding existing keys in its INI:

```ini
[Graphics]
async_pipelines=0
dynamic_resolution=0

[Debug]
vk_memory=1
vk_descriptors_mode=0
```

Merge these values into the existing sections. Do not duplicate entire sections
or replace the other settings. Allow at least 60 seconds to distinguish an
initial pipeline-compilation pause from persistent black output.

The log should say graphics descriptors use sets, and guest buffers are copied.
Press F3 while the screen is black and keep the screenshot and log from that
same run. A captured frame with visible game content points toward presentation
or SteamOS composition; a black capture keeps the focus on rendering or the
source image used by the presenter. Neither result alone identifies a driver bug.

If that comparison restores the picture, repeat with only one GPU path restored:

| Run | vk_memory | vk_descriptors_mode | Purpose |
| --- | --- | --- | --- |
| Compatibility | 1 | 0 | Copied buffers and descriptor sets |
| UMA | 0 | 0 | Restore automatic shared guest memory |
| Descriptor buffers | 1 | 3 | Restore automatic graphics descriptors |

Keep async_pipelines=0 and dynamic_resolution=0 for all three. If only one run
loses the picture, that identifies the path to reproduce and patch. If all three
remain black, the screenshot and a longer log are needed before choosing another
change. A later graphics-pipeline-library comparison is possible, but the
historical RADV warning in this log does not prove that extension causes this
black screen.

No Ally-specific runtime workaround or blanket RADV ban was added from this log.
The affected RADV paths cannot be reproduced faithfully on this Apple GPU.
