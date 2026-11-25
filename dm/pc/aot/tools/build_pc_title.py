#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""End-to-end PC AOT + Vulkan build driver for a decrypted Switch ExeFS directory.

Automates:
  1. NSO extraction (nso.py)
  2. Static cross-module prelinking (link_images.py)
  3. Function discovery (funcs.py)
  4. AArch64 -> C++20 lifting (lift.py)
  5. CMake Release build of inkypaint-aot-run linked with the Vulkan NVN engine
     and RT_FORCE_INLINE enabled for 60 fps locked execution.
"""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys


TOOLS_DIR = Path(__file__).resolve().parent
PC_DIR = TOOLS_DIR.parents[1]


def run(cmd: list[str], cwd: Path | None = None):
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exefs", type=Path, help="path to unpacked Switch ExeFS directory (rtld, main, subsdk*, sdk)")
    parser.add_argument("work_dir", type=Path, help="scratch work directory outside this repository")
    parser.add_argument("--modules", default="rtld,main,sdk",
                        help="comma-separated module names to lift and compile (default: rtld,main,sdk)")
    parser.add_argument("--chunk", type=int, default=1000, help="functions per generated C++ file (default: 1000)")
    parser.add_argument("--only-file", type=Path, default=None, help="optional address subset file for bring-up")
    parser.add_argument("--window", action="store_true", help="enable GLFW desktop window presentation")
    parser.add_argument("--arch", default="", help="optional macOS CMAKE_OSX_ARCHITECTURES (e.g. x86_64)")
    parser.add_argument("--jobs", "-j", type=int, default=os.cpu_count() or 4, help="parallel CMake build jobs")
    parser.add_argument("--no-force-inline", action="store_true", help="disable RT_FORCE_INLINE (faster compile, slower runtime)")
    parser.add_argument("--o0-files", default="", help="comma-separated lifted .cpp basenames to compile at -O0")
    parser.add_argument("--skip-lift", action="store_true", help="reuse existing images/ and generated/ sources")
    parser.add_argument("--skip-build", action="store_true", help="only extract, link, and lift without running CMake")
    args = parser.parse_args()

    py = sys.executable
    work = args.work_dir.resolve()
    images = work / "images"
    linked = work / "linked"
    gen = work / "generated"
    build = work / "build"
    for d in (images, gen):
        d.mkdir(parents=True, exist_ok=True)

    modules = [m.strip() for m in args.modules.split(",") if m.strip()]
    if not modules:
        parser.exit(2, "Specify at least one module in --modules\n")

    if not args.skip_lift:
        run([py, str(TOOLS_DIR / "nso.py"), str(args.exefs.resolve()), str(images), "--no-elf"])
    if linked.exists():
        shutil.rmtree(linked)
    run([py, str(TOOLS_DIR / "link_images.py"), str(images), str(linked)])

    if not args.skip_lift:
        for mod in modules:
            run([py, str(TOOLS_DIR / "funcs.py"), str(images), mod])
            lift_cmd = [
                py, str(TOOLS_DIR / "lift.py"), str(images), mod, str(gen),
                "--chunk", str(args.chunk), "--include-leaf-returns",
            ]
            if args.only_file:
                lift_cmd += ["--only-file", str(args.only_file.resolve())]
            run(lift_cmd)

    if args.skip_build:
        print(f"Generated PC AOT sources in {gen} and linked images in {linked}")
        return

    cmake_cmd = [
        "cmake", "-S", str(PC_DIR), "-B", str(build),
        "-DCMAKE_BUILD_TYPE=Release",
        "-DINKYPAINT_PC_AOT=ON",
        f"-DINKYPAINT_AOT_FORCE_INLINE={'OFF' if args.no_force_inline else 'ON'}",
        f"-DINKYPAINT_PC_WINDOW={'ON' if args.window else 'OFF'}",
        f"-DINKYPAINT_AOT_RUN_MODULE={';'.join(modules)}",
        f"-DINKYPAINT_AOT_RUN_SOURCES={gen}",
    ]
    if shutil.which("ninja"):
        cmake_cmd += ["-G", "Ninja"]
    if sys.platform.startswith("linux"):
        if shutil.which("clang") and shutil.which("clang++"):
            cmake_cmd += ["-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"]
        if shutil.which("ld.lld"):
            cmake_cmd += ["-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld"]
    if args.o0_files:
        o0 = ";".join(f.strip() for f in args.o0_files.split(",") if f.strip())
        cmake_cmd.append(f"-DINKYPAINT_AOT_O0_FILES={o0}")
    if args.arch:
        cmake_cmd.append(f"-DCMAKE_OSX_ARCHITECTURES={args.arch}")
    run(cmake_cmd)
    run(["cmake", "--build", str(build), "--config", "Release", "--target", "inkypaint-aot-run",
         "--parallel", str(max(1, args.jobs))])

    print(f"\nBuilt inkypaint-aot-run in {build}")
    print("Run with:")
    print(f"  DM_ROMFS=/path/to/RomFS.img DM_PC_SHADER_DIR=/path/to/spv "
          f"DM_PC_PIPELINE_CACHE={work}/vk-pipeline.cache DM_PC_WINDOW={'1' if args.window else '0'} DM_PC_FPS=60 \\")
    print(f"    {build}/aot/inkypaint-aot-run {linked} --boot /path/to/game.tsv")


if __name__ == "__main__":
    main()
