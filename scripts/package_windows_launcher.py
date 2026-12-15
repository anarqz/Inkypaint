#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Packages Inkypaint Qt 6 launcher + portable Windows x86-64 nxnative compiler toolchain
into a standalone directory that requires NO MSYS2, Python, CMake, Clang, or .NET install.
"""

import argparse
import fnmatch
import os
from pathlib import Path
import re
import shutil
import subprocess
import zipfile


REPO_ROOT = Path(__file__).resolve().parents[1]
DLL_RE = re.compile(r"DLL Name:\s+(\S+)", re.IGNORECASE)


def run_windows(exe: Path, *args: str | Path, wine: Path | None, clang64: Path):
    env = os.environ.copy()
    bin_dir = clang64 / "bin"
    if wine:
        # Wine exposes the Unix filesystem through its default Z: drive.
        def win_path(path: Path) -> str:
            return "Z:" + str(path.resolve()).replace("/", "\\")

        wine_paths = [win_path(bin_dir), win_path(clang64 / "share" / "qt6" / "bin")]
        if env.get("WINEPATH"):
            wine_paths.append(env["WINEPATH"])
        env["WINEPATH"] = ";".join(wine_paths)
        cmd = [str(wine), win_path(exe), *(win_path(a) if isinstance(a, Path) else a for a in args)]
    else:
        env["PATH"] = str(bin_dir) + os.pathsep + env.get("PATH", "")
        cmd = [str(exe), *(str(a) for a in args)]
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, env=env, check=True)


def collect_mingw_dlls(binaries: list[Path], search_dir: Path, objdump: Path) -> set[Path]:
    """Recursively resolve every DLL in search_dir imported by the given PE binaries."""
    found: set[Path] = set()
    queue: list[Path] = [b for b in binaries if b.is_file()]
    visited: set[Path] = set()
    lookup = {p.name.lower(): p for p in search_dir.glob("*.dll")}

    while queue:
        cur = queue.pop()
        key = cur.resolve()
        if key in visited:
            continue
        visited.add(key)
        res = subprocess.run([str(objdump), "-p", str(cur)], capture_output=True, text=True,
                             errors="replace", check=True)
        for m in DLL_RE.finditer(res.stdout):
            dll_name = m.group(1).lower()
            src = lookup.get(dll_name)
            if src and src not in found:
                found.add(src)
                queue.append(src)
    return found


def copy_if_newer(src: Path, dst: Path):
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() and dst.stat().st_size == src.stat().st_size and int(dst.stat().st_mtime) == int(src.stat().st_mtime):
        return
    shutil.copy2(src, dst)


def copy_tree_filtered(src: Path, dst: Path, ignore_dirs: set[str] | None = None,
                       include_globs: tuple[str, ...] | None = None):
    ignore_dirs = ignore_dirs or set()
    for root, dirs, files in os.walk(src):
        dirs[:] = [d for d in dirs if d not in ignore_dirs and not d.startswith(".")]
        rel = Path(root).relative_to(src)
        for f in files:
            if include_globs and not any(fnmatch.fnmatch(f, g) for g in include_globs):
                continue
            copy_if_newer(Path(root) / f, dst / rel / f)


SHIM_C_SOURCE = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <stdlib.h>

static void append_quoted(wchar_t *dst, size_t cap, const wchar_t *arg) {
    size_t len = wcslen(dst);
    if (len > 0 && len + 1 < cap) { dst[len++] = L' '; dst[len] = 0; }
    if (len + 1 < cap) { dst[len++] = L'"'; dst[len] = 0; }
    for (const wchar_t *p = arg; *p && len + 2 < cap; ++p) {
        if (*p == L'"') { dst[len++] = L'\\'; }
        dst[len++] = *p;
    }
    if (len + 1 < cap) { dst[len++] = L'"'; dst[len] = 0; }
}

int wmain(int argc, wchar_t **argv) {
    wchar_t self[MAX_PATH];
    if (!GetModuleFileNameW(NULL, self, MAX_PATH)) return 1;
    wchar_t *slash = wcsrchr(self, L'\\');
    if (!slash) return 1;
    *slash = 0;

    wchar_t dotnet_root[MAX_PATH], dotnet_exe[MAX_PATH], target_dll[MAX_PATH];
    swprintf(dotnet_root, MAX_PATH, L"%ls\\dotnet", self);
    swprintf(dotnet_exe, MAX_PATH, L"%ls\\dotnet\\dotnet.exe", self);
    swprintf(target_dll, MAX_PATH, L"%ls\\" TARGET_REL_DLL, self);

    SetEnvironmentVariableW(L"DOTNET_ROOT", dotnet_root);
    SetEnvironmentVariableW(L"DOTNET_MULTILEVEL_LOOKUP", L"0");

    size_t cap = 32768;
    wchar_t *cmd = (wchar_t *)calloc(cap, sizeof(wchar_t));
    if (!cmd) return 1;
    append_quoted(cmd, cap, dotnet_exe);
    append_quoted(cmd, cap, target_dll);
    for (int i = 1; i < argc; ++i) append_quoted(cmd, cap, argv[i]);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    if (!CreateProcessW(dotnet_exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        free(cmd);
        return 127;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    free(cmd);
    return (int)code;
}
'''


def find_dotnet_runtime(explicit: Path | None) -> Path:
    candidates: list[Path] = []
    if explicit:
        candidates.append(explicit if explicit.is_dir() else explicit.parent)
    candidates.append(REPO_ROOT.parent / "nxnative-scratch" / "dotnet")
    candidates.append(Path(r"C:\Program Files\dotnet"))
    for cand in candidates:
        if (cand / "dotnet.exe").is_file() and (cand / "shared" / "Microsoft.NETCore.App").is_dir():
            return cand.resolve()
    raise RuntimeError("No .NET runtime found (pass --dotnet)")


def package_managed_tools(out_dir: Path, clang64: Path, dotnet_root: Path, managed_dir: Path,
                          wine: Path | None):
    tools_dir = out_dir / "tools"
    tools_dir.mkdir(parents=True, exist_ok=True)

    # 1. Bundle portable .NET 10 runtime and its redistribution notices.
    rt_dst = tools_dir / "dotnet"
    copy_if_newer(dotnet_root / "dotnet.exe", rt_dst / "dotnet.exe")
    for name in ("LICENSE.txt", "ThirdPartyNotices.txt"):
        if (dotnet_root / name).is_file():
            copy_if_newer(dotnet_root / name, rt_dst / name)
    if (dotnet_root / "host").is_dir():
        copy_tree_filtered(dotnet_root / "host", rt_dst / "host")
    app_rt_root = dotnet_root / "shared" / "Microsoft.NETCore.App"
    versions = [d for d in app_rt_root.glob("10.*") if d.is_dir()]
    if not versions:
        raise RuntimeError(f"No .NET 10 runtime under {app_rt_root}")
    for ver in versions:
        copy_tree_filtered(ver, rt_dst / "shared" / "Microsoft.NETCore.App" / ver.name)

    # 2. Copy prebuilt nx_extract & dmsh_xlate assemblies.
    for src_name, dst_name in (("nx-extract", "nx_extract"), ("dmsh-xlate", "dmsh_xlate")):
        src_dir = managed_dir / src_name
        for suffix in (".dll", ".deps.json", ".runtimeconfig.json"):
            if not (src_dir / (dst_name + suffix)).is_file():
                raise RuntimeError(f"Incomplete managed publish for {dst_name}: {src_dir}")
        dst_dir = tools_dir / dst_name
        # Copy top-level assemblies/json only (skip localized satellite subdirs to keep bundle clean).
        dst_dir.mkdir(parents=True, exist_ok=True)
        for f in src_dir.iterdir():
            if f.is_file() and f.suffix.lower() != ".pdb":
                copy_if_newer(f, dst_dir / f.name)

    # 3. Compile tiny native Win32 .exe shims so tools/nx_extract.exe & tools/dmsh_xlate.exe work standalone.
    clang = clang64 / "bin" / "clang.exe"
    shim_c = tools_dir / ".shim.c"
    shim_c.write_text(SHIM_C_SOURCE, encoding="utf-8")
    try:
        for exe_name, rel_dll in (
            ("nx_extract.exe", r"nx_extract\\nx_extract.dll"),
            ("dmsh_xlate.exe", r"dmsh_xlate\\dmsh_xlate.dll"),
        ):
            run_windows(clang, "-O2", "-municode", f'-DTARGET_REL_DLL=L"{rel_dll}"',
                        shim_c, "-o", tools_dir / exe_name, wine=wine, clang64=clang64)
    finally:
        shim_c.unlink(missing_ok=True)


def package_qt_app(launcher_exe: Path, out_dir: Path, clang64: Path, objdump: Path,
                   wine: Path | None):
    copy_if_newer(launcher_exe, out_dir / "inkypaint.exe")

    windeployqt = clang64 / "bin" / "windeployqt6.exe"
    if not windeployqt.is_file():
        windeployqt = clang64 / "bin" / "windeployqt.exe"
    if not windeployqt.is_file():
        raise RuntimeError(f"windeployqt6.exe not found in {clang64 / 'bin'}")

    qml_dir = REPO_ROOT / "src" / "launcher-qt" / "qml"
    run_windows(
        windeployqt, "--qmldir", qml_dir,
        "--no-translations",
        "--no-opengl-sw",
        "--no-compiler-runtime",
        out_dir / "inkypaint.exe",
        wine=wine, clang64=clang64,
    )

    # Ensure Qt TLS OpenSSL backend plugin is deployed for GRID0+ HTTPS.
    qt_tls_src = clang64 / "share" / "qt6" / "plugins" / "tls"
    if qt_tls_src.is_dir():
        copy_tree_filtered(qt_tls_src, out_dir / "tls", include_globs=("*.dll",))

    translations = clang64 / "share" / "qt6" / "translations"
    if translations.is_dir():
        copy_tree_filtered(translations, out_dir / "translations",
                           include_globs=("qtbase_*.qm", "qtdeclarative_*.qm"))

    # Copy all transitive Clang64 DLLs for inkypaint.exe and every deployed Qt plugin/QML module.
    # Skip toolchain/, tools/, and nxnative/ so re-packaging into an existing dir never duplicates
    # LLVM/Clang/Python DLLs into the top-level launcher folder.
    skip_roots = {"toolchain", "tools", "nxnative"}
    pe_files = [out_dir / "inkypaint.exe"]
    for p in out_dir.rglob("*.dll"):
        rel_parts = p.relative_to(out_dir).parts
        if rel_parts and rel_parts[0].lower() in skip_roots:
            continue
        pe_files.append(p)
    for extra in ("libssl-4-x64.dll", "libcrypto-4-x64.dll", "libssl-3-x64.dll", "libcrypto-3-x64.dll"):
        p = clang64 / "bin" / extra
        if p.is_file():
            copy_if_newer(p, out_dir / p.name)
            pe_files.append(out_dir / p.name)
    for dll in sorted(collect_mingw_dlls(pe_files, clang64 / "bin", objdump)):
        copy_if_newer(dll, out_dir / dll.name)

    # MSYS2 Qt6 defaults to share/qt6/{plugins,qml}; point Qt to the deployed bundle layout.
    (out_dir / "qt.conf").write_text(
        "[Paths]\nPrefix = .\nPlugins = .\nQmlImports = qml\nTranslations = translations\n",
        encoding="utf-8",
    )


def package_toolchain(out_dir: Path, clang64: Path, objdump: Path):
    tc = out_dir / "toolchain"
    tc_bin = tc / "bin"
    tc_bin.mkdir(parents=True, exist_ok=True)

    tool_exes = [
        "clang.exe", "clang++.exe", "clang-scan-deps.exe", "lld.exe", "ld.lld.exe", "lld-link.exe",
        "llvm-ar.exe", "llvm-ranlib.exe", "llvm-rc.exe", "llvm-objcopy.exe",
        "cmake.exe", "ninja.exe", "glslangValidator.exe", "zstd.exe", "python.exe", "python3.exe",
    ]
    copied_bins: list[Path] = []
    for name in tool_exes:
        src = clang64 / "bin" / name
        if src.is_file():
            dst = tc_bin / name
            copy_if_newer(src, dst)
            copied_bins.append(dst)

    # Extra runtime DLLs copied beside prepared inkypaint-aot-run.exe.
    extra_dll_patterns = ("libssl-*.dll", "libcrypto-*.dll", "glfw3.dll", "SDL3.dll", "libc++.dll", "libunwind.dll")
    for pat in extra_dll_patterns:
        for src in clang64.glob(f"bin/{pat}"):
            dst = tc_bin / src.name
            copy_if_newer(src, dst)
            copied_bins.append(dst)
    # The launcher and prepared runner load SDL at runtime, so it is absent from their PE imports.
    sdl3_src = clang64 / "bin" / "SDL3.dll"
    if not sdl3_src.is_file():
        raise RuntimeError(f"Missing SDL3.dll in {clang64 / 'bin'}")
    copy_if_newer(sdl3_src, out_dir / sdl3_src.name)

    # Transitive DLL closure for all toolchain binaries + Python extensions.
    py_dirs = sorted((clang64 / "lib").glob("python3.*"))
    if not py_dirs:
        raise RuntimeError(f"Python stdlib directory not found in {clang64 / 'lib'}")
    py_dir = py_dirs[-1]
    copy_tree_filtered(
        py_dir, tc / "lib" / py_dir.name,
        ignore_dirs={"__pycache__", "test", "tests", "idlelib", "tkinter", "turtledemo", "ensurepip", "venv"},
    )
    copied_bins.extend((tc / "lib" / py_dir.name).rglob("*.pyd"))

    for dll in sorted(collect_mingw_dlls(copied_bins, clang64 / "bin", objdump)):
        copy_if_newer(dll, tc_bin / dll.name)
    for dll in sorted(collect_mingw_dlls([sdl3_src], clang64 / "bin", objdump)):
        copy_if_newer(dll, out_dir / dll.name)

    # CMake modules
    if (clang64 / "share" / "cmake").is_dir():
        copy_tree_filtered(clang64 / "share" / "cmake", tc / "share" / "cmake", ignore_dirs={"Help"})

    # Clang builtin headers & resource dir
    if (clang64 / "lib" / "clang").is_dir():
        copy_tree_filtered(clang64 / "lib" / "clang", tc / "lib" / "clang")

    # Headers needed to build dm/pc (C++ stdlib, MinGW CRT, Vulkan, GLFW, OpenSSL)
    inc_src = clang64 / "include"
    inc_dst = tc / "include"
    inc_dst.mkdir(parents=True, exist_ok=True)
    # Top-level C/Win32 headers
    for f in inc_src.iterdir():
        if f.is_file():
            copy_if_newer(f, inc_dst / f.name)
    for sub in ("c++", "sys", "sec_api", "psdk_inc", "sdks", "ddk", "wrl", "GL", "KHR", "vk_video", "vulkan", "GLFW", "openssl"):
        s = inc_src / sub
        if s.is_dir():
            copy_tree_filtered(s, inc_dst / sub)

    # Import & static libs needed for C++/MinGW/Vulkan/GLFW/OpenSSL linking
    lib_src = clang64 / "lib"
    lib_dst = tc / "lib"
    lib_dst.mkdir(parents=True, exist_ok=True)
    for f in lib_src.iterdir():
        if f.is_file() and f.suffix.lower() in {".o", ".a"}:
            # Skip huge unrelated archives (LLVM/Clang/Qt/ICU) to keep the package fast and compact.
            n = f.name.lower()
            if n.startswith(("libllvm", "libclang", "liblld", "libqt6", "libicu", "libharfbuzz", "libglib")):
                continue
            copy_if_newer(f, lib_dst / f.name)
    for cmake_pkg in ("glfw3", "VulkanHeaders"):
        s = lib_src / "cmake" / cmake_pkg
        if s.is_dir():
            copy_tree_filtered(s, lib_dst / "cmake" / cmake_pkg)


def package_nxnative_sources(out_dir: Path):
    dst = out_dir / "nxnative"
    copy_tree_filtered(REPO_ROOT / "dm" / "pc", dst / "dm" / "pc", ignore_dirs={"__pycache__"})
    copy_tree_filtered(REPO_ROOT / "dm" / "gfx" / "nvn", dst / "dm" / "gfx" / "nvn", ignore_dirs={"__pycache__"})
    copy_tree_filtered(REPO_ROOT / "dm" / "gfx" / "tex", dst / "dm" / "gfx" / "tex", ignore_dirs={"__pycache__"})
    copy_tree_filtered(REPO_ROOT / "dm" / "gfx" / "tools", dst / "dm" / "gfx" / "tools",
                       ignore_dirs={"__pycache__", "dmsh_xlate", "dmsh_xlate_bin", "spirv_cross_bin", "ampere_orin"},
                       include_globs=("*.py",))
    copy_tree_filtered(REPO_ROOT / "dm" / "tools", dst / "dm" / "tools",
                       ignore_dirs={"__pycache__", "nx_extract", "nx_extract_bin", "fuzz", "ghidra", "tests"},
                       include_globs=("*.py",))
    copy_tree_filtered(REPO_ROOT / "dm" / "host", dst / "dm" / "host",
                       include_globs=("*.h", "*.inc"))
    for f in ("game.py", "profile_guess.py"):
        p = REPO_ROOT / "dm" / "games" / f
        if p.is_file():
            copy_if_newer(p, dst / "dm" / "games" / f)
    copy_if_newer(REPO_ROOT / "dm" / "games" / "0100C2500FC20000" / "game.tsv",
                  dst / "dm" / "games" / "0100C2500FC20000" / "game.tsv")
    for s in ("prepare_pc_title.py", "export_pc_shader_pack.py"):
        copy_if_newer(REPO_ROOT / "scripts" / s, dst / "scripts" / s)
    icon_packs_src = REPO_ROOT / "dist" / "launcher" / "icon-packs"
    if icon_packs_src.is_dir():
        copy_tree_filtered(icon_packs_src, out_dir / "icon-packs")


def package_notices(out_dir: Path, clang64: Path):
    for name in ("LICENSE", "LICENSE-INKYPAINT"):
        copy_if_newer(REPO_ROOT / name, out_dir / name)
    copy_if_newer(REPO_ROOT / "dist" / "launcher" / "ARTWORK.md", out_dir / "ARTWORK.md")
    licenses = clang64 / "share" / "licenses"
    if licenses.is_dir():
        copy_tree_filtered(licenses, out_dir / "licenses" / "msys2")


def package_font(out_dir: Path, archive: Path):
    member = "Project Paintball/Project Paintball Display/Project Paintball Display.ttf"
    with zipfile.ZipFile(archive) as font_zip:
        (out_dir / "project-paintball.ttf").write_bytes(font_zip.read(member))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--launcher-exe", type=Path, required=True, help="Path to built inkypaint.exe")
    parser.add_argument("--out-dir", type=Path, required=True, help="Output standalone package directory")
    parser.add_argument("--clang64", type=Path, default=Path(r"C:\msys64\clang64"), help="MSYS2 clang64 prefix")
    parser.add_argument("--dotnet", type=Path, default=None, help="Directory or executable for the Windows .NET runtime")
    parser.add_argument("--managed-dir", type=Path, default=REPO_ROOT.parent / "nxnative-scratch",
                        help="Directory containing framework-dependent nx-extract and dmsh-xlate publishes")
    parser.add_argument("--wine", type=Path, help="Wine executable for packaging on Linux")
    parser.add_argument("--objdump", type=Path, help="PE-capable objdump executable (host binary under Wine)")
    parser.add_argument("--paintball-zip", type=Path,
                        help="Bundle Project Paintball Display from the supplied font archive")
    args = parser.parse_args()

    out_dir = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    objdump = args.objdump
    if objdump is None:
        if args.wine:
            host_objdump = shutil.which("objdump") or shutil.which("llvm-objdump")
            if host_objdump is None:
                parser.error("--wine requires a host objdump or --objdump")
            objdump = Path(host_objdump)
        else:
            objdump = args.clang64 / "bin" / "llvm-objdump.exe"
    if not objdump.is_file():
        raise RuntimeError(f"objdump not found: {objdump}")

    print("[1/4] Deploying Qt 6 launcher & OpenSSL/MinGW DLLs...", flush=True)
    package_qt_app(args.launcher_exe.resolve(), out_dir, args.clang64, objdump, args.wine)

    print("[2/4] Bundling standalone nx_extract.exe and dmsh_xlate.exe...", flush=True)
    dotnet_root = find_dotnet_runtime(args.dotnet)
    package_managed_tools(out_dir, args.clang64, dotnet_root, args.managed_dir, args.wine)

    print("[3/4] Bundling portable Clang/CMake/Ninja/Python toolchain...", flush=True)
    package_toolchain(out_dir, args.clang64, objdump)

    print("[4/4] Bundling nxnative runtime sources & preparation scripts...", flush=True)
    package_nxnative_sources(out_dir)
    package_notices(out_dir, args.clang64)
    if args.paintball_zip:
        package_font(out_dir, args.paintball_zip)

    print(f"\nPackaged standalone Inkypaint launcher to: {out_dir}")


if __name__ == "__main__":
    main()
