<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the ScarletNX contributors -->
# inkypaint docs!

just want to play? start with the [README](../README.md)! the launcher handles setup from your own game and keys.
these pages are for building, troubleshooting, or digging into how it works.

## Getting started

- [building](BUILD.md): the package scripts and the toolchains underneath them
- [usage](USAGE.md): launcher setup, runtime commands, settings and folders
- [multiplayer](NETWORKING.md): LAN / LinkSol ZeroTier, LinkSol, and the networking underneath them
- [what's next](../ROADMAP-INKYPAINT.md)
- [contributing](../CONTRIBUTING.md)
- [credits and licenses](CREDITS.md)

## Working on it

- [development](DEVELOPMENT.md): rebuilds, diagnostics and profiling
- [testing and reports](TESTING.md): what ran, on what machine, and what happened
- [architecture](ARCHITECTURE.md): the recompiler and runtime
- [CPU differences](DIVERGENCES.md)
- [recompiler library](LIBRARY.md)
- [older layouts and deprecations](DEPRECATIONS.md)

## Runtime and rendering

these are mostly technical references inherited from ScarletNX. some examples describe upstream features or
platforms rather than what inkypaint ships. this fork still only supports Splatoon 3 12.0.1!

- [IPC](IPC.md), [filesystem](FILESYSTEM.md), [memory accounting](MEMORY_ACCOUNTING.md)
- [NRO files](NRO.md) and [ldr:ro](LDR_RO.md)
- [GPU ownership](GPU_OWNERSHIP.md) and [buffers on unified memory](UMA_MEMORY.md)
- [block linear textures and conversions](BLOCKLINEAR.md), [ASTC uploads](ASTC.md)
- [VIC composition](VIC.md), [NVDEC](NVDEC.md)
- [NVN investigation](NVN_HLE.md) and [shader fixes](shader-audit/fixes-001.md)
- [framerate research](FRAMERATE-RESEARCH.md)
- [Apple platform notes](APPLE.md)

## Other pages

- [settings](SETTINGS.md), [install](INSTALL.md), [GUI launcher](GUI.md), [hooks](HOOKS.md)
- [inkypaint todo list](TODO-INKYPAINT.md) and [upstream's roadmap](ROADMAP.md)
- [Splatoon Raiders development](RAIDERS.md) and [Raiders boot compatibility audit](RAIDERS_BOOT_COMPATIBILITY.md)
- [Android](ANDROID.md) and [inkypaint on iOS](IOS-INKYPAINT.md)
- [AOT packs from the runtime JIT cache](AOT_PACKS.md), [NCE (native code execution)](NCE.md)
- [the shared fonts' Noto stand-ins](SHARED_FONTS.md), [glslc](GLSLC.md), [edenprobe](EDENPROBE.md)
- the CPU plan: [the plan](CPU_TRANSLATOR_PLAN.md), [how to work on it](CPU_TRANSLATOR_GUIDE.md),
  [its progress](CPU_TRANSLATOR_PROGRESS.md) and [the first SIMD milestone](CPU_SIMD_MILESTONE.md)
- other hosts upstream supports: [MIPS64](MIPS64.md), [NetBSD](NETBSD.md), [PowerPC64](PPC64.md),
  [RISC-V and LoongArch](RISCV-LOONGARCH.md), [s390x](S390X.md)
