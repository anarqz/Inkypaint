#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Packages the Windows runtime and the launcher app for game libraries, as recomplauncher.json starts them.

    package_windows_cli.py --version 0.4.1-infinity.2 --launcher-exe <build>/inkypaint.exe --out-dir <folder> --zip <file.zip>

A game library unpacks it, runs `recomplauncher.json`'s setup on the player's own copy, and starts the game or the
launcher app. Needs what package_windows_launcher.py needs. No file of the game goes in, and the script fails when one is
found.
"""

import argparse
from pathlib import Path
import shutil
import zipfile

import package_windows_launcher as full

REPO_ROOT = full.REPO_ROOT
# Endings a dump, its unpacked files, its keys or a build of it have. None may be in the package.
GAME_FILES = {".nsp", ".nsz", ".xci", ".xcz", ".nca", ".nro", ".nso", ".keys", ".img", ".spv", ".cache", ".bfres", ".zs", ".tik"}


def check(out_dir: Path) -> None:
    for path in out_dir.rglob("*"):
        if path.is_file() and (path.suffix.lower() in GAME_FILES or path.name == "inkypaint-aot-run.exe"):
            raise RuntimeError(f"{path} looks like a file of a game or of a build of one")


def pack(out_dir: Path, target: Path, top: str) -> None:
    """The same files make the same zip."""
    target.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path in sorted(p for p in out_dir.rglob("*") if p.is_file()):
            info = zipfile.ZipInfo(f"{top}/{path.relative_to(out_dir).as_posix()}", (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            with path.open("rb") as src, z.open(info, "w") as dst:
                shutil.copyfileobj(src, dst, 1 << 20)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--version", required=True)
    parser.add_argument("--launcher-exe", type=Path, required=True, help="inkypaint.exe, built from src/launcher-qt")
    parser.add_argument("--out-dir", type=Path, required=True, help="a new or empty folder for the package")
    parser.add_argument("--zip", type=Path, required=True)
    parser.add_argument("--clang64", type=Path, default=Path(r"C:\msys64\clang64"), help="MSYS2 clang64 prefix")
    parser.add_argument("--dotnet", type=Path, default=None, help="folder of the Windows .NET 10 runtime")
    parser.add_argument("--managed-dir", type=Path, default=REPO_ROOT.parent / "nxnative-scratch",
                        help="folder with framework-dependent nx-extract and dmsh-xlate publishes")
    args = parser.parse_args()

    out_dir = args.out_dir.resolve()
    if out_dir.exists() and any(out_dir.iterdir()):
        parser.error(f"{out_dir} is not empty")
    out_dir.mkdir(parents=True, exist_ok=True)
    objdump = args.clang64 / "bin" / "llvm-objdump.exe"

    print("[1/4] nx_extract and dmsh_xlate with their .NET runtime", flush=True)
    full.package_managed_tools(out_dir, args.clang64, full.find_dotnet_runtime(args.dotnet), args.managed_dir, None)
    print("[2/4] launcher app", flush=True)
    full.package_qt_app(args.launcher_exe, out_dir, args.clang64, objdump, None)
    print("[3/4] compiler toolchain", flush=True)
    full.package_toolchain(out_dir, args.clang64, objdump)
    print("[4/4] sources, scripts and notices", flush=True)
    full.package_nxnative_sources(out_dir)
    full.package_notices(out_dir, args.clang64)
    full.copy_if_newer(REPO_ROOT / "scripts" / "launcher_cli.py", out_dir / "nxnative" / "scripts" / "launcher_cli.py")
    full.copy_if_newer(REPO_ROOT / "recomplauncher.json", out_dir / "recomplauncher.json")
    (out_dir / "VERSION").write_text(args.version + "\n", encoding="utf-8")

    check(out_dir)
    pack(out_dir, args.zip.resolve(), "Inkypaint")
    print(f"{args.zip}: {args.zip.stat().st_size >> 20} MB")


if __name__ == "__main__":
    main()
