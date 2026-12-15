#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds a Linux x86-64 AppImage for Inkypaint nxnative.

Bundles inside <AppDir>/usr/bin/toolchain/:
  - Zig 0.14.0 (embedded upstream Clang + lld + ar/ranlib + libc++ + glibc 2.28 sysroot)
  - Portable CMake 3.31 + Ninja 1.12
  - Relocatable CPython 3.12 (Astral python-build-standalone, stripped)
  - Static OpenSSL 3.4 (libssl.a + libcrypto.a)
  - Static GLFW 3.4 (libglfw3.a, dynamically dlopen()ing X11/Wayland at runtime)
  - Static libjpeg-turbo 3.1 (libjpeg.a)
  - Khronos Vulkan-Headers + tiny libvulkan.so (SONAME libvulkan.so.1) link stub

The installed launcher can recompile games without host compilers, headers, or development packages.
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent

GLIBC_TARGET = "x86_64-linux-gnu.2.28"
TOOLCHAIN_STAMP_VERSION = "v3-zig0.14.0-cmake3.31.6-ninja1.12.1-openssl3.4.1-glfw3.4-jpeg3.1.0-vk1.4.309-py3.12"

PYTHON_WHEELS = {
    "lz4-4.4.5": (
        "https://files.pythonhosted.org/packages/55/d9/e3867222474f6c1b76e89f3bd914595af69f55bf2c1866e984c548afdc15/"
        "lz4-4.4.5-cp312-cp312-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl",
        "24092635f47538b392c4eaeff14c7270d2c8e806bf4be2a6446a378591c5e69e",
    ),
    "backports_zstd-1.6.0": (
        "https://files.pythonhosted.org/packages/6b/b2/d17b2722c636d64b4e77ddc68d8d0625719d39f94021be8719a218af4c0a/"
        "backports_zstd-1.6.0-cp312-cp312-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl",
        "1a99710fbb225d459d66def4dc2bb2cd4a9a0bdc8b799fc0621cfdd863be9c93",
    ),
}
WAYLAND_EGL_PLUGIN = Path("wayland-graphics-integration-client/libqt-plugin-wayland-egl.so")

URLS = {
    "zig": "https://ziglang.org/download/0.14.0/zig-linux-x86_64-0.14.0.tar.xz",
    "cmake": "https://github.com/Kitware/CMake/releases/download/v3.31.6/cmake-3.31.6-linux-x86_64.tar.gz",
    "ninja": "https://github.com/ninja-build/ninja/releases/download/v1.12.1/ninja-linux.zip",
    "vulkan_headers": "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.309.tar.gz",
    "glfw": "https://github.com/glfw/glfw/archive/refs/tags/3.4.tar.gz",
    "openssl": "https://github.com/openssl/openssl/releases/download/openssl-3.4.1/openssl-3.4.1.tar.gz",
    "libjpeg": "https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.1.0/libjpeg-turbo-3.1.0.tar.gz",
    "python": "https://github.com/astral-sh/python-build-standalone/releases/download/20261201/cpython-3.12.16%2B20261201-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz",
    "appimagetool": "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage",
    "linuxdeploy": "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage",
    "linuxdeploy_qt": "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage",
}

CLANG_WRAPPER_TMPL = """#!/bin/sh
set -eu
TC_BIN="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
TC_ROOT="$(dirname -- "$TC_BIN")"
CACHE_BASE="${{XDG_CACHE_HOME:-${{HOME:-/tmp}}/.cache}}/inkypaint/zig-cache"
export ZIG_GLOBAL_CACHE_DIR="${{ZIG_GLOBAL_CACHE_DIR:-$CACHE_BASE}}"
export ZIG_LOCAL_CACHE_DIR="${{ZIG_LOCAL_CACHE_DIR:-$CACHE_BASE}}"
mkdir -p "$ZIG_GLOBAL_CACHE_DIR" 2>/dev/null || true
n=$#
i=0
has_g=0
while [ "$i" -lt "$n" ]; do
    arg="$1"
    shift
    i=$((i + 1))
    case "$arg" in
        -g|-g[0-9]|-ggdb*|-gdwarf*|-glldb)
            has_g=1
            set -- "$@" "$arg"
            ;;
        -fuse-ld=*)
            ;;
        -Xlinker)
            if [ "$i" -lt "$n" ]; then
                next="$1"
                case "$next" in
                    --dependency-file=*)
                        shift
                        i=$((i + 1))
                        dep="${{next#--dependency-file=}}"
                        : > "$dep" 2>/dev/null || true
                        ;;
                    *)
                        set -- "$@" "$arg"
                        ;;
                esac
            else
                set -- "$@" "$arg"
            fi
            ;;
        -Wl,--dependency-file=*)
            dep="${{arg#-Wl,--dependency-file=}}"
            : > "$dep" 2>/dev/null || true
            ;;
        --dependency-file=*)
            dep="${{arg#--dependency-file=}}"
            : > "$dep" 2>/dev/null || true
            ;;
        *)
            set -- "$@" "$arg"
            ;;
    esac
done
if [ "$has_g" -eq 0 ]; then
    exec "$TC_ROOT/zig/zig" {subcmd} -target {target} -fno-sanitize=undefined -g0 "$@"
fi
exec "$TC_ROOT/zig/zig" {subcmd} -target {target} -fno-sanitize=undefined "$@"
"""

ZIG_TOOL_WRAPPER_TMPL = """#!/bin/sh
set -eu
TC_BIN="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
TC_ROOT="$(dirname -- "$TC_BIN")"
exec "$TC_ROOT/zig/zig" {subcmd} "$@"
"""


def run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None) -> None:
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None, env=env, check=True)


def make_executable(path: Path) -> None:
    st = path.stat()
    path.chmod(st.st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def download(url: str, dst: Path, fallback_dirs: list[Path] | None = None) -> Path:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file() and dst.stat().st_size > 0:
        print(f"  [cached] {dst.name}", flush=True)
        return dst
    for fb in fallback_dirs or ():
        cand = fb / dst.name
        if cand.is_file() and cand.stat().st_size > 0:
            print(f"  [cached] {dst.name} (from {fb})", flush=True)
            shutil.copy2(cand, dst)
            return dst
    tmp = dst.with_suffix(dst.suffix + ".part")
    print(f"  [download] {url} -> {dst.name}", flush=True)
    req = urllib.request.Request(url, headers={"User-Agent": "inkypaint-packager"})
    with urllib.request.urlopen(req, timeout=120) as resp, tmp.open("wb") as out:
        shutil.copyfileobj(resp, out, length=1024 * 1024)
    tmp.replace(dst)
    return dst


def extract_archive(archive: Path, dst: Path, skip_parts: tuple[str, ...] = ()) -> Path:
    if dst.exists():
        shutil.rmtree(dst)
    dst.mkdir(parents=True, exist_ok=True)
    if archive.suffix == ".zip":
        with zipfile.ZipFile(archive) as zf:
            zf.extractall(dst)
    else:
        with tarfile.open(archive, "r:*") as tf:
            members = tf.getmembers()
            if skip_parts:
                members = [m for m in members if not any(sp in m.name.replace("\\", "/") for sp in skip_parts)]
            try:
                tf.extractall(dst, members=members, filter="tar")
            except TypeError:
                tf.extractall(dst, members=members)
    entries = [p for p in dst.iterdir()]
    return entries[0] if len(entries) == 1 and entries[0].is_dir() else dst


def generate_vulkan_stub(vulkan_core_h: Path, out_so: Path, clang_bin: Path, env: dict[str, str]) -> None:
    """Create a minimal ELF shared library with SONAME libvulkan.so.1 exporting core vk* symbols."""
    text = vulkan_core_h.read_text(encoding="utf-8", errors="replace")
    # Match declarations like: VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(
    syms = sorted(set(re.findall(r"VKAPI_CALL\s+(vk[A-Za-z0-9_]+)\s*\(", text)))
    if "vkCreateInstance" not in syms or "vkGetDeviceProcAddr" not in syms:
        raise RuntimeError(f"Failed to parse core Vulkan symbols from {vulkan_core_h}")

    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "vulkan_stub.c"
        lines = [
            "/* Auto-generated Vulkan link-time ABI stub (runtime resolves host libvulkan.so.1). */",
            *[f'__attribute__((visibility("default"))) void {sym}(void) {{}}' for sym in syms],
        ]
        src.write_text("\n".join(lines) + "\n", encoding="utf-8")
        out_so.parent.mkdir(parents=True, exist_ok=True)
        run([
            str(clang_bin),
            "-shared",
            "-fPIC",
            "-O1",
            "-Wl,-soname,libvulkan.so.1",
            "-o",
            str(out_so),
            str(src),
        ], env=env)
    print(f"  Generated Vulkan ABI link stub ({len(syms)} symbols, {out_so.stat().st_size} bytes)", flush=True)


def sanitize_toolchain_cmake_files(tc_root: Path) -> None:
    """Strip host-distro multiarch library paths (e.g. /usr/lib/x86_64-linux-gnu/librt.a)
    baked into installed CMake target files so builds work on Fedora/Arch/Bazzite/Ubuntu alike."""
    cmake_root = tc_root / "lib" / "cmake"
    if not cmake_root.is_dir():
        return
    host_lib_re = re.compile(
        r"/(?:usr/)?lib(?:64|/x86_64-linux-gnu)?/lib(rt|m|dl|pthread)\.(?:a|so(?:\.\d+)*)"
    )
    for path in cmake_root.rglob("*.cmake"):
        text = path.read_text(encoding="utf-8", errors="replace")
        patched = host_lib_re.sub(r"\1", text)
        if patched != text:
            path.write_text(patched, encoding="utf-8")
            print(f"  [sanitize] rewrote host lib paths in {path.relative_to(tc_root)}", flush=True)


def build_portable_toolchain(cache_dir: Path, jobs: int, force_rebuild: bool) -> Path:
    tc_root = (cache_dir / "toolchain").resolve()
    stamp_file = tc_root / ".toolchain-stamp"
    if not force_rebuild and stamp_file.is_file() and stamp_file.read_text(encoding="utf-8").strip() == TOOLCHAIN_STAMP_VERSION:
        sanitize_toolchain_cmake_files(tc_root)
        print(f"Reusing cached portable Linux toolchain in {tc_root}", flush=True)
        return tc_root

    dl_dir = cache_dir / "downloads"
    build_root = cache_dir / "src-build"
    if force_rebuild:
        if tc_root.exists():
            shutil.rmtree(tc_root)
    if build_root.exists():
        shutil.rmtree(build_root)
    tc_bin = tc_root / "bin"
    tc_inc = tc_root / "include"
    tc_lib = tc_root / "lib"
    for d in (tc_bin, tc_inc, tc_lib, build_root):
        d.mkdir(parents=True, exist_ok=True)

    print("[Toolchain 1/7] Downloading portable tools & library sources...", flush=True)
    legacy_dl = REPO_ROOT.parent / "nxnative-scratch" / "linux-portable-cache" / "downloads"
    fb_dirs = [legacy_dl] if legacy_dl.is_dir() and legacy_dl.resolve() != dl_dir.resolve() else []
    archives = {
        "zig": download(URLS["zig"], dl_dir / "zig-linux-x86_64-0.14.0.tar.xz", fb_dirs),
        "cmake": download(URLS["cmake"], dl_dir / "cmake-3.31.6-linux-x86_64.tar.gz", fb_dirs),
        "ninja": download(URLS["ninja"], dl_dir / "ninja-linux-1.12.1.zip", fb_dirs),
        "python": download(URLS["python"], dl_dir / "python-3.12-linux-x86_64-stripped.tar.gz", fb_dirs),
        "vulkan_headers": download(URLS["vulkan_headers"], dl_dir / "vulkan-headers-1.4.309.tar.gz", fb_dirs),
        "glfw": download(URLS["glfw"], dl_dir / "glfw-3.4.tar.gz", fb_dirs),
        "openssl": download(URLS["openssl"], dl_dir / "openssl-3.4.1.tar.gz", fb_dirs),
        "libjpeg": download(URLS["libjpeg"], dl_dir / "libjpeg-turbo-3.1.0.tar.gz", fb_dirs),
    }

    print("[Toolchain 2/7] Installing Zig 0.14.0 (Clang + LLD + glibc 2.28 + libc++)...", flush=True)
    zig_dst = tc_root / "zig"
    if not (zig_dst / "zig").is_file():
        zig_src = extract_archive(archives["zig"], build_root / "zig")
        if zig_dst.exists():
            shutil.rmtree(zig_dst)
        shutil.move(str(zig_src), str(zig_dst))
        shutil.rmtree(zig_dst / "doc", ignore_errors=True)
        make_executable(zig_dst / "zig")
    else:
        print("  [cached] Zig 0.14.0", flush=True)

    # Install POSIX wrapper scripts so CMake / build_pc_title.py see standard clang/clang++/ar/ranlib.
    (tc_bin / "clang").write_text(CLANG_WRAPPER_TMPL.format(subcmd="cc", target=GLIBC_TARGET), encoding="utf-8", newline="\n")
    (tc_bin / "clang++").write_text(CLANG_WRAPPER_TMPL.format(subcmd="c++", target=GLIBC_TARGET), encoding="utf-8", newline="\n")
    for name, sub in (("ar", "ar"), ("llvm-ar", "ar"), ("ranlib", "ranlib"), ("llvm-ranlib", "ranlib")):
        (tc_bin / name).write_text(ZIG_TOOL_WRAPPER_TMPL.format(subcmd=sub), encoding="utf-8", newline="\n")
    for name in ("clang", "clang++", "ar", "llvm-ar", "ranlib", "llvm-ranlib"):
        make_executable(tc_bin / name)

    print("[Toolchain 3/7] Installing portable CMake 3.31, Ninja 1.12, and Python 3.12...", flush=True)
    if not (tc_bin / "cmake").is_file() or not list((tc_root / "share").glob("cmake-*")):
        cmake_src = extract_archive(archives["cmake"], build_root / "cmake")
        for tool in ("cmake", "ctest"):
            shutil.copy2(cmake_src / "bin" / tool, tc_bin / tool)
            make_executable(tc_bin / tool)
        for share_dir in (cmake_src / "share").glob("cmake-*"):
            dst_share = tc_root / "share" / share_dir.name
            if dst_share.exists():
                shutil.rmtree(dst_share)
            shutil.copytree(share_dir, dst_share, ignore=shutil.ignore_patterns("Help"))
    else:
        print("  [cached] CMake 3.31", flush=True)

    if not (tc_bin / "ninja").is_file():
        ninja_src = extract_archive(archives["ninja"], build_root / "ninja")
        shutil.copy2(ninja_src / "ninja", tc_bin / "ninja")
        make_executable(tc_bin / "ninja")
    else:
        print("  [cached] Ninja 1.12", flush=True)

    py_dst = tc_root / "python"
    if not (py_dst / "bin" / "python3").is_file():
        py_src = extract_archive(archives["python"], build_root / "python", skip_parts=("share/terminfo/",))
        if py_dst.exists():
            shutil.rmtree(py_dst)
        shutil.move(str(py_src), str(py_dst))
        shutil.rmtree(py_dst / "share" / "terminfo", ignore_errors=True)
        for py_lib_dir in (py_dst / "lib").glob("python3.*"):
            for trim in ("test", "tests", "idlelib", "tkinter", "turtledemo", "ensurepip", "__pycache__"):
                shutil.rmtree(py_lib_dir / trim, ignore_errors=True)
    else:
        print("  [cached] Python 3.12", flush=True)
    # Shader splitting reads LZ4-compressed NSOs and Zstandard-compressed RomFS assets.
    site_packages = py_dst / "lib" / "python3.12" / "site-packages"
    for name, (url, sha256) in PYTHON_WHEELS.items():
        wheel = download(url, dl_dir / f"{name}.whl")
        if hashlib.sha256(wheel.read_bytes()).hexdigest() != sha256:
            raise RuntimeError(f"Checksum mismatch for {wheel}")
        with zipfile.ZipFile(wheel) as archive:
            archive.extractall(site_packages)
    for link_name in ("python3", "python"):
        link_path = tc_bin / link_name
        if link_path.exists() or link_path.is_symlink():
            link_path.unlink()
        link_path.symlink_to("../python/bin/python3")

    # Isolated build environment using the bundled Zig wrappers.
    zig_cache = cache_dir / "zig-build-cache"
    zig_cache.mkdir(parents=True, exist_ok=True)
    build_env = os.environ.copy()
    build_env["PATH"] = f"{tc_bin}:{build_env.get('PATH', '')}"
    build_env["ZIG_GLOBAL_CACHE_DIR"] = str(zig_cache)
    build_env["ZIG_LOCAL_CACHE_DIR"] = str(zig_cache)
    build_env["CC"] = str(tc_bin / "clang")
    build_env["CXX"] = str(tc_bin / "clang++")
    build_env["AR"] = str(tc_bin / "ar")
    build_env["RANLIB"] = str(tc_bin / "ranlib")

    print("[Toolchain 4/7] Installing Khronos Vulkan-Headers + generating libvulkan.so.1 stub...", flush=True)
    if not (tc_lib / "libvulkan.so").is_file() or not (tc_inc / "vulkan" / "vulkan_core.h").is_file():
        vk_src = extract_archive(archives["vulkan_headers"], build_root / "vulkan-headers")
        shutil.rmtree(tc_inc / "vulkan", ignore_errors=True)
        shutil.copytree(vk_src / "include" / "vulkan", tc_inc / "vulkan")
        if (vk_src / "include" / "vk_video").is_dir():
            shutil.rmtree(tc_inc / "vk_video", ignore_errors=True)
            shutil.copytree(vk_src / "include" / "vk_video", tc_inc / "vk_video")
        generate_vulkan_stub(tc_inc / "vulkan" / "vulkan_core.h", tc_lib / "libvulkan.so", tc_bin / "clang", build_env)
    else:
        print("  [cached] Vulkan-Headers + libvulkan.so stub", flush=True)

    print("[Toolchain 5/7] Building static OpenSSL 3.4 (glibc 2.28)...", flush=True)
    if not ((tc_lib / "libssl.a").is_file() and (tc_lib / "libcrypto.a").is_file() and (tc_inc / "openssl" / "ssl.h").is_file()):
        ossl_src = extract_archive(archives["openssl"], build_root / "openssl")
        ossl_env = build_env.copy()
        ossl_env["CFLAGS"] = "-O2"
        run([
            "./Configure",
            "linux-x86_64",
            "no-shared",
            "no-tests",
            "no-apps",
            "no-docs",
            "no-dso",
            "no-engine",
            f"--prefix={tc_root}",
            "--libdir=lib",
            "--openssldir=/etc/ssl",
        ], cwd=ossl_src, env=ossl_env)
        run(["make", f"-j{jobs}", "build_libs"], cwd=ossl_src, env=ossl_env)
        run(["make", "install_dev"], cwd=ossl_src, env=ossl_env)
        shutil.rmtree(tc_lib / "pkgconfig", ignore_errors=True)
        shutil.rmtree(tc_lib / "cmake" / "OpenSSL", ignore_errors=True)
    else:
        print("  [cached] static OpenSSL 3.4", flush=True)

    print("[Toolchain 6/7] Building static GLFW 3.4 (runtime dlopen X11/Wayland, glibc 2.28)...", flush=True)
    if not ((tc_lib / "libglfw3.a").is_file() and (tc_lib / "cmake" / "glfw3" / "glfw3Config.cmake").is_file()):
        glfw_src = extract_archive(archives["glfw"], build_root / "glfw")
        glfw_build = build_root / "glfw-build"
        has_x11_hdrs = Path("/usr/include/X11/Xlib.h").is_file()
        has_wayland_hdrs = (
            Path("/usr/include/wayland-client-core.h").is_file()
            and Path("/usr/include/xkbcommon/xkbcommon.h").is_file()
            and bool(shutil.which("wayland-scanner"))
        )
        if not has_x11_hdrs and not has_wayland_hdrs:
            raise RuntimeError(
                "Building static GLFW 3.4 requires X11/Wayland headers on the packaging host (WSL).\n"
                "Install them once in WSL:\n"
                "  sudo apt update && sudo apt install -y libx11-dev libxrandr-dev libxinerama-dev "
                "libxcursor-dev libxi-dev libwayland-dev wayland-protocols libxkbcommon-dev"
            )
        # Use -idirafter /usr/include ONLY while compiling GLFW so Zig's glibc 2.28 headers still win
        # over host glibc headers, while X11/Wayland protocol headers from /usr/include remain visible.
        # Pass host multiarch lib dirs via CMAKE_LIBRARY_PATH so FindX11.cmake finds X11_X11_LIB;
        # GLFW 3.4 itself dlopen()s libX11.so.6 / libwayland-client.so.0 at runtime without linking them.
        glfw_cflags = "-O2 -idirafter /usr/include"
        glfw_cmake = [
            str(tc_bin / "cmake"),
            "-S", str(glfw_src),
            "-B", str(glfw_build),
            "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_C_COMPILER={tc_bin / 'clang'}",
            f"-DCMAKE_AR={tc_bin / 'ar'}",
            f"-DCMAKE_RANLIB={tc_bin / 'ranlib'}",
            f"-DCMAKE_C_FLAGS={glfw_cflags}",
            "-DCMAKE_INCLUDE_PATH=/usr/include",
            "-DCMAKE_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu;/usr/lib64;/usr/lib",
            f"-DCMAKE_INSTALL_PREFIX={tc_root}",
            "-DCMAKE_INSTALL_LIBDIR=lib",
            "-DBUILD_SHARED_LIBS=OFF",
            "-DGLFW_BUILD_EXAMPLES=OFF",
            "-DGLFW_BUILD_TESTS=OFF",
            "-DGLFW_BUILD_DOCS=OFF",
            f"-DGLFW_BUILD_X11={'ON' if has_x11_hdrs else 'OFF'}",
            f"-DGLFW_BUILD_WAYLAND={'ON' if has_wayland_hdrs else 'OFF'}",
        ]
        run(glfw_cmake, env=build_env)
        run([str(tc_bin / "cmake"), "--build", str(glfw_build), "--parallel", str(jobs)], env=build_env)
        run([str(tc_bin / "cmake"), "--install", str(glfw_build)], env=build_env)
        sanitize_toolchain_cmake_files(tc_root)
        print(f"  Built static libglfw3.a (X11={has_x11_hdrs}, Wayland={has_wayland_hdrs})", flush=True)
    else:
        sanitize_toolchain_cmake_files(tc_root)
        print("  [cached] static GLFW 3.4", flush=True)

    print("[Toolchain 7/7] Building static libjpeg-turbo 3.1 (glibc 2.28)...", flush=True)
    if not ((tc_lib / "libjpeg.a").is_file() and (tc_inc / "jpeglib.h").is_file()):
        jpeg_src = extract_archive(archives["libjpeg"], build_root / "libjpeg")
        jpeg_build = build_root / "libjpeg-build"
        run([
            str(tc_bin / "cmake"),
            "-S", str(jpeg_src),
            "-B", str(jpeg_build),
            "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_C_COMPILER={tc_bin / 'clang'}",
            f"-DCMAKE_AR={tc_bin / 'ar'}",
            f"-DCMAKE_RANLIB={tc_bin / 'ranlib'}",
            f"-DCMAKE_INSTALL_PREFIX={tc_root}",
            "-DCMAKE_INSTALL_LIBDIR=lib",
            "-DENABLE_SHARED=OFF",
            "-DENABLE_STATIC=ON",
            "-DWITH_TURBOJPEG=OFF",
            "-DWITH_SIMD=OFF",
        ], env=build_env)
        run([str(tc_bin / "cmake"), "--build", str(jpeg_build), "--parallel", str(jobs)], env=build_env)
        run([str(tc_bin / "cmake"), "--install", str(jpeg_build)], env=build_env)
    else:
        print("  [cached] static libjpeg-turbo 3.1", flush=True)
    # Remove unused CLI utilities installed by libjpeg-turbo to keep bin/ tidy.
    for extra in ("cjpeg", "djpeg", "jpegtran", "rdjpgcom", "wrjpgcom"):
        (tc_bin / extra).unlink(missing_ok=True)
    shutil.rmtree(tc_root / "share" / "doc", ignore_errors=True)
    shutil.rmtree(tc_root / "share" / "man", ignore_errors=True)
    shutil.rmtree(tc_lib / "pkgconfig", ignore_errors=True)

    shutil.rmtree(build_root, ignore_errors=True)
    stamp_file.write_text(TOOLCHAIN_STAMP_VERSION + "\n", encoding="utf-8")
    print(f"Portable Linux toolchain ready in {tc_root}", flush=True)
    return tc_root


def build_linux_launcher(scratch: Path, jobs: int) -> Path:
    build_dir = scratch / "launcher-qt-linux"
    if not (build_dir / "CMakeCache.txt").is_file():
        run([
            "cmake",
            "-S", str(REPO_ROOT / "src" / "launcher-qt"),
            "-B", str(build_dir),
            "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
        ])
    run(["cmake", "--build", str(build_dir), "--parallel", str(jobs)])
    run(["ctest", "--test-dir", str(build_dir), "--output-on-failure"])
    exe = build_dir / "inkypaint"
    if not exe.is_file():
        raise RuntimeError(f"Expected built launcher at {exe}")
    return exe


def stage_fresh_appdir(appdir: Path, launcher: Path, downloads: Path) -> None:
    deploy = download(URLS["linuxdeploy"], downloads / "linuxdeploy-x86_64.AppImage")
    deploy_qt = download(URLS["linuxdeploy_qt"], downloads / "linuxdeploy-plugin-qt-x86_64.AppImage")
    for tool in (deploy, deploy_qt):
        make_executable(tool)

    desktop = appdir.parent / "inkypaint.desktop"
    desktop.write_text(
        "[Desktop Entry]\nType=Application\nName=Inkypaint\nExec=inkypaint\n"
        "Icon=inkypaint\nCategories=Game;\nTerminal=false\n", encoding="utf-8",
    )
    icon = appdir.parent / "inkypaint.png"
    shutil.copy2(REPO_ROOT / "dist" / "launcher" / "AppIcon-256.png", icon)
    env = os.environ.copy()
    qmake = env.get("QMAKE") or shutil.which("qmake6") or shutil.which("qmake")
    if not qmake:
        raise RuntimeError("Qt's qmake was not found. Set QMAKE to the Qt 6 qmake used for the launcher.")
    qt_plugins = Path(subprocess.check_output([qmake, "-query", "QT_INSTALL_PLUGINS"], text=True).strip())
    platforms = ["libqoffscreen.so", *sorted(p.name for p in (qt_plugins / "platforms").glob("libqwayland*.so"))]
    if env.get("EXTRA_PLATFORM_PLUGINS"):
        platforms.extend(env["EXTRA_PLATFORM_PLUGINS"].split(";"))
    env.update({
        "APPIMAGE_EXTRACT_AND_RUN": "1",
        "PATH": f"{downloads}{os.pathsep}{env.get('PATH', '')}",
        "QMAKE": qmake,
        "QML_SOURCES_PATHS": str(REPO_ROOT / "src" / "launcher-qt" / "qml"),
        "EXTRA_PLATFORM_PLUGINS": ";".join(dict.fromkeys(filter(None, platforms))),
    })
    run([str(deploy), "--appdir", str(appdir), "--executable", str(launcher),
         "--desktop-file", str(desktop), "--icon-file", str(icon), "--plugin", "qt"], env=env)

    # Qt loads this plugin at runtime. Deploying the Wayland platform plugins alone can omit it.
    egl_plugin = qt_plugins / WAYLAND_EGL_PLUGIN
    if egl_plugin.is_file():
        staged_plugin = appdir / "usr" / "plugins" / WAYLAND_EGL_PLUGIN
        staged_plugin.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(egl_plugin, staged_plugin)

    apprun = appdir / "AppRun"
    if apprun.is_symlink():
        apprun.unlink()
    apprun.write_text(
        '#!/bin/sh\nHERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"\n'
        'export QT_PLUGIN_PATH="$HERE/usr/plugins"\n'
        'export QML_IMPORT_PATH="$HERE/usr/qml"\n'
        'exec "$HERE/usr/bin/inkypaint" "$@"\n', encoding="utf-8",
    )


def build_linux_helpers(usr_bin: Path, scratch: Path, dotnet: str) -> None:
    tools_dir = usr_bin / "tools"
    tools_dir.mkdir(parents=True, exist_ok=True)
    for name, project in (
        ("nx_extract", REPO_ROOT / "dm" / "tools" / "nx_extract" / "nx_extract.csproj"),
        ("dmsh_xlate", REPO_ROOT / "dm" / "gfx" / "tools" / "dmsh_xlate" / "dmsh_xlate.csproj"),
    ):
        artifacts = scratch / "linux-helpers" / name
        output = artifacts / "publish"
        run([dotnet, "publish", str(project), "-c", "Release", "-r", "linux-x64",
             "--artifacts-path", str(artifacts / "build"), "-o", str(output),
             "-p:InvariantGlobalization=true"])
        shutil.copy2(output / name, tools_dir / name)


def bundle_qt_portal_theme(appdir: Path) -> None:
    """Ensure Qt's xdg-desktop-portal platform theme plugin is bundled for native Linux file pickers."""
    plugin_dst = appdir / "usr" / "plugins" / "platformthemes" / "libqxdgdesktopportal.so"
    if not plugin_dst.is_file():
        plugin_candidates: list[Path] = []
        for qmake in ("qmake6", "qmake"):
            qmake_exe = shutil.which(qmake)
            if qmake_exe:
                try:
                    pdir = subprocess.check_output([qmake_exe, "-query", "QT_INSTALL_PLUGINS"], text=True).strip()
                    if pdir:
                        plugin_candidates.append(Path(pdir) / "platformthemes" / "libqxdgdesktopportal.so")
                except (OSError, subprocess.CalledProcessError):
                    pass
        plugin_candidates.extend([
            Path("/usr/lib/x86_64-linux-gnu/qt6/plugins/platformthemes/libqxdgdesktopportal.so"),
            Path("/usr/lib64/qt6/plugins/platformthemes/libqxdgdesktopportal.so"),
            Path("/usr/lib/qt6/plugins/platformthemes/libqxdgdesktopportal.so"),
        ])
        for cand in plugin_candidates:
            if cand.is_file():
                plugin_dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(cand, plugin_dst)
                print(f"  Bundled native desktop portal plugin: {cand}", flush=True)
                break
        else:
            print(
                "  [warn] libqxdgdesktopportal.so not found on build host; Linux file picker will use Qt fallback.\n"
                "         Install it once in WSL for native KDE/GNOME/portal file pickers:\n"
                "           sudo apt install -y qt6-xdgdesktopportal-platformtheme",
                flush=True,
            )
            return

    # Ensure libQt6DBus.so.6 is present in AppDir/usr/lib if required by libqxdgdesktopportal.so.
    usr_lib = appdir / "usr" / "lib"
    dbus_dst = usr_lib / "libQt6DBus.so.6"
    if not dbus_dst.is_file():
        lib_candidates: list[Path] = []
        for qmake in ("qmake6", "qmake"):
            qmake_exe = shutil.which(qmake)
            if qmake_exe:
                try:
                    ldir = subprocess.check_output([qmake_exe, "-query", "QT_INSTALL_LIBS"], text=True).strip()
                    if ldir:
                        lib_candidates.append(Path(ldir) / "libQt6DBus.so.6")
                except (OSError, subprocess.CalledProcessError):
                    pass
        lib_candidates.extend([
            Path("/usr/lib/x86_64-linux-gnu/libQt6DBus.so.6"),
            Path("/usr/lib64/libQt6DBus.so.6"),
            Path("/usr/lib/libQt6DBus.so.6"),
        ])
        for cand in lib_candidates:
            if cand.is_file():
                shutil.copy2(cand, dbus_dst)
                print(f"  Bundled {cand.name} for xdg-desktop-portal plugin", flush=True)
                break


def patch_apprun(apprun_path: Path) -> None:
    text = apprun_path.read_text(encoding="utf-8")
    marker = "export QT_PLUGIN_PATH="
    if 'export APPDIR="${APPDIR:-$HERE}"' not in text:
        if text.count(marker) != 1:
            raise RuntimeError(f"Unrecognized AppRun format in {apprun_path}")
        inject = (
            'export APPDIR="${APPDIR:-$HERE}"\n'
            'export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"\n'
        )
        text = text.replace(marker, inject + marker, 1)
    if "INKYPAINT_ORIG_QT_QPA_PLATFORMTHEME" not in text:
        if text.count(marker) != 1:
            raise RuntimeError(f"Unrecognized AppRun format in {apprun_path}")
        portal_block = (
            'if [ "${QT_QPA_PLATFORM:-}" != "offscreen" ] && [ -f "$HERE/usr/plugins/platformthemes/libqxdgdesktopportal.so" ]; then\n'
            '    export INKYPAINT_ORIG_QT_QPA_PLATFORMTHEME="${QT_QPA_PLATFORMTHEME:-}"\n'
            '    export QT_QPA_PLATFORMTHEME="${INKYPAINT_QT_PLATFORMTHEME:-xdgdesktopportal}"\n'
            'fi\n'
        )
        text = text.replace(marker, portal_block + marker, 1)
    apprun_path.write_text(text, encoding="utf-8")
    make_executable(apprun_path)


def verify_staged_appdir(appdir: Path, jobs: int) -> None:
    print("[Verify] Checking launcher Qt libraries, headless launch, and isolated portable toolchain build...", flush=True)
    launcher = appdir / "usr" / "bin" / "inkypaint"
    usr_lib = str(appdir / "usr" / "lib")

    # 1. Verify Qt6 libs come from inside AppDir (for launcher and native portal theme plugin).
    ldd_env = os.environ.copy()
    ldd_env["LD_LIBRARY_PATH"] = usr_lib
    targets_to_check = [launcher]
    portal_plugin = appdir / "usr" / "plugins" / "platformthemes" / "libqxdgdesktopportal.so"
    wayland_egl_plugin = appdir / "usr" / "plugins" / WAYLAND_EGL_PLUGIN
    targets_to_check.extend(plugin for plugin in (portal_plugin, wayland_egl_plugin) if plugin.is_file())
    for elf in targets_to_check:
        ldd_out = subprocess.check_output(["ldd", str(elf)], env=ldd_env, text=True, errors="replace")
        if "not found" in ldd_out:
            raise RuntimeError(f"Missing shared library for {elf.name}:\n{ldd_out}")
        for line in ldd_out.splitlines():
            parts = line.strip().split()
            if parts and parts[0].startswith("libQt6") and (len(parts) < 3 or not parts[2].startswith(usr_lib + "/")):
                raise RuntimeError(f"Qt6 library resolved outside AppDir for {elf.name}: {line}")
    if portal_plugin.is_file():
        print("  [ok] Native xdg-desktop-portal file picker plugin verified", flush=True)

    with tempfile.TemporaryDirectory() as td:
        stage = Path(td)
        for sub in ("config", "data", "cache", "runtime", "rt-build"):
            (stage / sub).mkdir(parents=True, exist_ok=True)
        (stage / "runtime").chmod(0o700)

        # 2. Verify headless Qt launcher boot + screenshot render.
        gui_env = {k: v for k, v in os.environ.items()
                   if k not in ("LD_LIBRARY_PATH", "QT_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH")}
        gui_env.update({
            "XDG_CONFIG_HOME": str(stage / "config"),
            "XDG_DATA_HOME": str(stage / "data"),
            "XDG_CACHE_HOME": str(stage / "cache"),
            "XDG_RUNTIME_DIR": str(stage / "runtime"),
            "QT_QPA_PLATFORM": "offscreen",
            "QT_QUICK_BACKEND": "software",
            "INKYPAINT_NO_UPDATE_CHECK": "1",
            "INKYPAINT_SCREENSHOT": str(stage / "launcher.png"),
        })
        res = subprocess.run(
            ["timeout", "15s", str(appdir / "AppRun")],
            env=gui_env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
        )
        if res.returncode != 0 or not (stage / "launcher.png").is_file() or (stage / "launcher.png").stat().st_size == 0:
            raise RuntimeError(f"Packaged launcher headless check failed (rc={res.returncode}):\n{res.stdout}")
        print("  [ok] Packaged Qt 6 launcher booted & rendered offscreen", flush=True)

        # 3. Verify prepare_pc_title.py --check-toolchain using ONLY bundled toolchain!
        tc_root = appdir / "usr" / "bin" / "toolchain"
        tc_bin = tc_root / "bin"
        iso_env = {
            "HOME": str(stage),
            "XDG_CACHE_HOME": str(stage / "cache"),
            "PATH": f"{tc_bin}:/bin:/usr/bin",
            "APPDIR": str(appdir),
        }
        run([str(tc_bin / "python"), "-I", "-c",
             "import lz4.block, lz4.frame; from backports import zstd"], env=iso_env)
        run([
            str(tc_bin / "python"),
            str(appdir / "usr" / "bin" / "nxnative" / "scripts" / "prepare_pc_title.py"),
            "--check-toolchain",
        ], env=iso_env)
        for name in ("nx_extract", "dmsh_xlate"):
            run([str(appdir / "usr" / "bin" / "tools" / name), "--source-sha"], env=iso_env)

        # 4. Compile & test AOT runtime + Vulkan probe using the STAGED prepare_pc_title.build_env()
        # and build_pc_title.bundled_linux_cmake_args() under hostile host env vars (simulating
        # Fedora/Bazzite/Arch/Ubuntu desktops with conflicting host compilers/libs/pkg-config).
        import importlib.util

        def _load_mod(name: str, path: Path):
            spec = importlib.util.spec_from_file_location(name, str(path))
            assert spec is not None and spec.loader is not None
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            return mod

        staged_prepare = _load_mod(
            "staged_prepare_pc_title",
            appdir / "usr" / "bin" / "nxnative" / "scripts" / "prepare_pc_title.py",
        )
        staged_build = _load_mod(
            "staged_build_pc_title",
            appdir / "usr" / "bin" / "nxnative" / "dm" / "pc" / "aot" / "tools" / "build_pc_title.py",
        )
        saved_env = os.environ.copy()
        try:
            os.environ.clear()
            os.environ.update({
                "HOME": str(stage),
                "XDG_CACHE_HOME": str(stage / "cache"),
                "PATH": "/usr/local/bin:/usr/bin:/bin",
                "APPDIR": str(appdir),
                "LD_LIBRARY_PATH": f"{appdir}/usr/lib:/usr/lib64:/usr/lib/x86_64-linux-gnu",
                "PKG_CONFIG_PATH": "/usr/lib64/pkgconfig:/usr/lib/x86_64-linux-gnu/pkgconfig:/usr/share/pkgconfig",
                "CC": "/usr/bin/gcc",
                "CXX": "/usr/bin/g++",
                "CFLAGS": "-I/usr/include -L/usr/lib64",
                "CXXFLAGS": "-I/usr/include -L/usr/lib64",
                "LDFLAGS": "-L/usr/lib64",
                "CPATH": "/usr/include",
                "C_INCLUDE_PATH": "/usr/include",
                "CPLUS_INCLUDE_PATH": "/usr/include",
                "LIBRARY_PATH": "/usr/lib64:/usr/lib",
                "OPENSSL_ROOT_DIR": "/usr",
                "OPENSSL_CONF": f"{appdir}/usr/lib/nonexistent-openssl.cnf",
                "CMAKE_PREFIX_PATH": "/usr:/usr/local",
            })
            her_env = staged_prepare.build_env(tc_bin)
        finally:
            os.environ.clear()
            os.environ.update(saved_env)

        detected_tc = staged_build.detect_bundled_linux_toolchain(tc_root)
        if detected_tc != tc_root.resolve():
            raise RuntimeError(f"detect_bundled_linux_toolchain mismatch: got {detected_tc}, want {tc_root.resolve()}")

        rt_build = stage / "rt-build"
        cmake_cmd = [
            str(tc_bin / "cmake"),
            "-S", str(appdir / "usr" / "bin" / "nxnative" / "dm" / "pc"),
            "-B", str(rt_build),
            "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DINKYPAINT_PC_AOT=ON",
            "-DINKYPAINT_PC_WINDOW=ON",
            *staged_build.bundled_linux_cmake_args(tc_root.resolve(), str(tc_bin / "python")),
        ]
        run(cmake_cmd, env=her_env)

        # Assert CMakeCache.txt resolved EVERY dependency strictly inside the bundled toolchain.
        cache_vals: dict[str, str] = {}
        for line in (rt_build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines():
            if "=" in line and not line.startswith(("//", "#")):
                k, v = line.split("=", 1)
                cache_vals[k.split(":", 1)[0]] = v
        tc_prefix = str(tc_root.resolve()) + "/"
        for key in (
            "CMAKE_C_COMPILER",
            "CMAKE_CXX_COMPILER",
            "OPENSSL_INCLUDE_DIR",
            "OPENSSL_SSL_LIBRARY",
            "OPENSSL_CRYPTO_LIBRARY",
            "Vulkan_INCLUDE_DIR",
            "Vulkan_LIBRARY",
            "glfw3_DIR",
            "JPEG_INCLUDE_DIR",
            "JPEG_LIBRARY",
        ):
            val = cache_vals.get(key, "")
            if not val.startswith(tc_prefix):
                raise RuntimeError(f"CMake leaked non-bundled dependency: {key}={val!r} (expected under {tc_prefix})")
        if cache_vals.get("CMAKE_FIND_USE_CMAKE_SYSTEM_PATH") != "OFF":
            raise RuntimeError("Expected CMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF in CMakeCache.txt")
        if cache_vals.get("CMAKE_DISABLE_FIND_PACKAGE_PkgConfig") != "ON":
            raise RuntimeError("Expected CMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON in CMakeCache.txt")
        # Assert neither bundled CMake files nor generated build.ninja leak host multiarch paths
        # like /usr/lib/x86_64-linux-gnu/librt.a (which fail on Fedora/Arch).
        leaked_host_re = re.compile(r"/(?:usr/)?lib(?:64|/x86_64-linux-gnu)/lib\w+\.(?:a|so)")
        for check_path in [rt_build / "build.ninja", *(tc_root / "lib" / "cmake").rglob("*.cmake")]:
            if check_path.is_file():
                m = leaked_host_re.search(check_path.read_text(encoding="utf-8", errors="replace"))
                if m:
                    raise RuntimeError(f"Non-portable host library path {m.group(0)!r} leaked into {check_path}")
        print("  [ok] CMakeCache.txt & build.ninja 100% isolated inside bundled toolchain (hostile env verified)", flush=True)

        run([
            str(tc_bin / "cmake"), "--build", str(rt_build), "--parallel", str(jobs),
            "--target", "inkypaint-aot-smoke", "inkypaint-aot-grid0-test",
            "inkypaint-vulkan-probe", "inkypaint-pc-vulkan-engine",
        ], env=her_env)
        run([
            str(tc_bin / "ctest"), "--test-dir", str(rt_build), "--output-on-failure",
            "-R", "^(aot-guest|aot-startup|aot-grid0)$",
        ], env=her_env)

        # 5. Inspect compiled ELF DT_NEEDED & GLIBC symbol floor!
        if shutil.which("readelf"):
            probe_bin = rt_build / "inkypaint-vulkan-probe"
            grid0_bin = rt_build / "aot" / "inkypaint-aot-grid0-test"
            allowed_needed = {
                "libvulkan.so.1", "libc.so.6", "libm.so.6",
                "libpthread.so.0", "libdl.so.2", "librt.so.1", "ld-linux-x86-64.so.2",
            }
            for binary in (probe_bin, grid0_bin):
                dyn = subprocess.check_output(["readelf", "-d", str(binary)], text=True, errors="replace")
                needed = re.findall(r"Shared library:\s+\[([^\]]+)\]", dyn)
                unexpected = [n for n in needed if n not in allowed_needed]
                vers = subprocess.check_output(["readelf", "-V", str(binary)], text=True, errors="replace")
                glibcs = sorted(set(re.findall(r"GLIBC_([0-9]+\.[0-9]+)", vers)),
                                key=lambda s: tuple(int(x) for x in s.split(".")))
                max_glibc = glibcs[-1] if glibcs else "none"
                print(f"  [ok] {binary.name}: NEEDED={needed}, max GLIBC={max_glibc}", flush=True)
                if unexpected:
                    raise RuntimeError(f"{binary.name} unexpectedly linked against non-portable libs: {unexpected}")
                if glibcs and tuple(int(x) for x in max_glibc.split(".")) > (2, 28):
                    raise RuntimeError(f"{binary.name} requires GLIBC_{max_glibc} > 2.28")


def find_or_download_appimagetool(scratch: Path, dl_dir: Path) -> Path:
    for cand in (scratch / "appimagetool", dl_dir / "appimagetool"):
        if cand.is_file() and os.access(cand, os.X_OK):
            return cand
    found = shutil.which("appimagetool")
    if found:
        return Path(found)
    dst = download(URLS["appimagetool"], dl_dir / "appimagetool")
    make_executable(dst)
    return dst


def main() -> int:
    if not sys.platform.startswith("linux"):
        print("ERROR: package_linux_appimage.py must be run on x86-64 Linux (e.g. WSL).", file=sys.stderr)
        return 2

    default_scratch = REPO_ROOT.parent / "nxnative-scratch"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-appimage", type=Path,
                        help="Optional existing Linux AppImage to reuse for Qt 6 and tools")
    parser.add_argument("--dotnet", default="dotnet", help=".NET 10 SDK executable for fresh Linux helpers")
    parser.add_argument("--launcher-exe", type=Path, default=None,
                        help="Prebuilt Linux inkypaint launcher binary (builds src/launcher-qt if omitted)")
    parser.add_argument("--paintball-zip", type=Path,
                        help="Bundle Project Paintball Display from the supplied font archive")
    parser.add_argument("--scratch-dir", type=Path, default=default_scratch,
                        help="Directory for the launcher build and local packaging inputs")
    parser.add_argument("--out", type=Path, default=None,
                        help="Output portable AppImage path")
    default_cache = Path(os.environ.get("XDG_CACHE_HOME") or (Path.home() / ".cache")) / "inkypaint-linux-portable"
    parser.add_argument("--cache-dir", type=Path, default=default_cache,
                        help="Persistent native-Linux cache for downloaded tools and prebuilt static libraries")
    parser.add_argument("--jobs", "-j", type=int, default=max(1, os.cpu_count() or 4),
                        help="Parallel build workers")
    parser.add_argument("--rebuild-toolchain", action="store_true",
                        help="Force rebuilding the cached portable Linux toolchain")
    parser.add_argument("--check-only", action="store_true",
                        help="Stage and verify the AppDir without packing the final AppImage")
    parser.add_argument("--skip-check", action="store_true",
                        help="Skip the isolated verification build before packing")
    args = parser.parse_args()
    scratch = args.scratch_dir.resolve()

    base_appimage = args.base_appimage.resolve() if args.base_appimage else None
    if base_appimage and not base_appimage.is_file():
        raise RuntimeError(f"Base AppImage not found: {base_appimage}")

    cache_dir = args.cache_dir.resolve()
    cache_dir.mkdir(parents=True, exist_ok=True)

    # 1. Build (or reuse) the self-contained distro-agnostic Linux toolchain.
    tc_root = build_portable_toolchain(cache_dir, args.jobs, args.rebuild_toolchain)

    # 2. Build (or use) the fresh Linux Qt 6 launcher.
    launcher_exe = args.launcher_exe.resolve() if args.launcher_exe else build_linux_launcher(scratch, args.jobs)

    # 3. Stage the AppDir from the base AppImage + fresh launcher + nxnative sources + portable toolchain.
    with tempfile.TemporaryDirectory(prefix="inkypaint-appimage-") as td:
        stage = Path(td)
        appdir = stage / "squashfs-root"
        if base_appimage:
            prev = stage / "previous.AppImage"
            shutil.copy2(base_appimage, prev)
            make_executable(prev)
            run([str(prev), "--appimage-extract"], cwd=stage)
        else:
            stage_fresh_appdir(appdir, launcher_exe, cache_dir / "downloads")
        usr_bin = appdir / "usr" / "bin"

        # Refresh nxnative/ sources cleanly using the shared Windows/Linux source list.
        nx_dst = usr_bin / "nxnative"
        if nx_dst.exists():
            shutil.rmtree(nx_dst)
        sys.path.insert(0, str(SCRIPT_DIR))
        from package_windows_launcher import package_nxnative_sources
        package_nxnative_sources(usr_bin)

        # Install fresh launcher, licenses, artwork notice, and bundled font if available.
        if base_appimage:
            shutil.copy2(launcher_exe, usr_bin / "inkypaint")
        make_executable(usr_bin / "inkypaint")
        for lic in ("LICENSE", "LICENSE-INKYPAINT"):
            p = REPO_ROOT / lic
            if p.is_file():
                shutil.copy2(p, nx_dst / lic)
        artwork = REPO_ROOT / "dist" / "launcher" / "ARTWORK.md"
        if artwork.is_file():
            shutil.copy2(artwork, usr_bin / "ARTWORK.md")
        icon_packs_src = REPO_ROOT / "dist" / "launcher" / "icon-packs"
        if icon_packs_src.is_dir():
            icon_packs_dst = usr_bin / "icon-packs"
            if icon_packs_dst.exists():
                shutil.rmtree(icon_packs_dst)
            shutil.copytree(icon_packs_src, icon_packs_dst)
        # Bundle libSDL3.so.0 for Steam Controller HIDAPI + rumble if supplied or present on host.
        for sdl_cand in (
            os.environ.get("INKYPAINT_SDL3_SO", ""),
            "/usr/lib/x86_64-linux-gnu/libSDL3.so.0",
            "/usr/lib64/libSDL3.so.0",
            "/usr/lib/libSDL3.so.0",
        ):
            if sdl_cand and Path(sdl_cand).is_file():
                usr_lib = appdir / "usr" / "lib"
                usr_lib.mkdir(parents=True, exist_ok=True)
                shutil.copy2(Path(sdl_cand).resolve(), usr_lib / "libSDL3.so.0")
                break
        for font_cand in (
            os.environ.get("INKYPAINT_PAINTBALL_FONT", ""),
            str(scratch / "Inkypaint-win64" / "project-paintball.ttf"),
            str(scratch / "Inkypaint-win64-hud-launcher" / "Inkypaint-win64" / "project-paintball.ttf"),
        ):
            if font_cand and Path(font_cand).is_file():
                shutil.copy2(font_cand, usr_bin / "project-paintball.ttf")
                break
        if args.paintball_zip:
            member = "Project Paintball/Project Paintball Display/Project Paintball Display.ttf"
            with zipfile.ZipFile(args.paintball_zip) as archive:
                font = archive.read(member)
            (usr_bin / "project-paintball.ttf").write_bytes(font)

        # Refresh dmsh_xlate managed assemblies (e.g. updated Ryujinx.Graphics.Shader.dll) if prebuilt.
        dmsh_src = scratch / "dmsh-xlate"
        dmsh_dst = usr_bin / "tools" / "dmsh_xlate"
        if not base_appimage:
            build_linux_helpers(usr_bin, cache_dir, args.dotnet)
        elif dmsh_src.is_dir() and dmsh_dst.is_dir():
            for f in dmsh_src.iterdir():
                if f.is_file() and f.suffix.lower() in (".dll", ".json"):
                    shutil.copy2(f, dmsh_dst / f.name)

        # Bundle the self-contained portable Linux toolchain into <AppDir>/usr/bin/toolchain.
        tc_dst = usr_bin / "toolchain"
        if tc_dst.exists():
            shutil.rmtree(tc_dst)
        shutil.copytree(tc_root, tc_dst, symlinks=True)
        for wrapper_name, subcmd in (("clang", "cc"), ("clang++", "c++")):
            content = CLANG_WRAPPER_TMPL.format(subcmd=subcmd, target=GLIBC_TARGET)
            for root_dir in (tc_root, tc_dst):
                wp = root_dir / "bin" / wrapper_name
                wp.write_text(content, encoding="utf-8")
                make_executable(wp)
        sanitize_toolchain_cmake_files(tc_dst)
        (tc_dst / ".toolchain-stamp").unlink(missing_ok=True)

        bundle_qt_portal_theme(appdir)
        patch_apprun(appdir / "AppRun")
        run(["chmod", "-R", "a+rX", str(appdir)])
        make_executable(appdir / "AppRun")

        if not args.skip_check:
            verify_staged_appdir(appdir, args.jobs)

        if args.check_only:
            print("\nStaged portable Linux AppDir passed all checks (--check-only).", flush=True)
            return 0

        appimagetool = find_or_download_appimagetool(scratch, cache_dir / "downloads")
        out_path = args.out.resolve() if args.out else scratch / "Inkypaint-x86_64-portable.AppImage"
        out_path.parent.mkdir(parents=True, exist_ok=True)
        packed = stage / out_path.name
        pack_env = os.environ.copy()
        pack_env["ARCH"] = "x86_64"
        pack_env["APPIMAGE_EXTRACT_AND_RUN"] = "1"
        pack_cmd = [str(appimagetool)]
        if base_appimage:
            # Keep the base image's runtime along with its Qt and helper binaries.
            offset = int(subprocess.check_output([str(prev), "--appimage-offset"], text=True))
            runtime = stage / "appimage-runtime"
            with prev.open("rb") as source:
                runtime.write_bytes(source.read(offset))
            pack_cmd.extend(["--runtime-file", str(runtime)])
        run([*pack_cmd, str(appdir), str(packed)], env=pack_env)
        shutil.copy2(packed, out_path)
        make_executable(out_path)
        size_mb = out_path.stat().st_size / (1024 * 1024)
        print(f"\nBuilt portable Linux AppImage: {out_path} ({size_mb:.1f} MiB)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
