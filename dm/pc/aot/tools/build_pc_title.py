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
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


TOOLS_DIR = Path(__file__).resolve().parent
PC_DIR = TOOLS_DIR.parents[1]


def run(cmd: list[str], cwd: Path | None = None):
    print("+", " ".join(cmd), flush=True)
    res = subprocess.run(cmd, cwd=cwd)
    if res.returncode != 0:
        sys.exit(res.returncode)


def _hash_file_meta(h: "hashlib._Hash", label: str, path: Path):
    st = path.stat()
    h.update(f"{label}|{st.st_size}|{st.st_mtime_ns}\n".encode("utf-8"))


def _hash_file_content(h: "hashlib._Hash", label: str, path: Path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    h.update(f"{label}|{digest.hexdigest()}\n".encode("utf-8"))


def compute_lift_fingerprint(
    exefs: Path,
    grid0_mods: Path | None,
    modules: list[str],
    chunk: int,
    only_file: Path | None,
    mods_dir: Path | None = None,
    mods_off: str = "",
) -> str:
    h = hashlib.sha256()
    h.update(f"regcache={os.getenv('LIFT_REGCACHE', '1')}|vregcache={os.getenv('LIFT_VREGCACHE', '0')}\n".encode())
    h.update(f"modules={','.join(modules)}|chunk={chunk}\n".encode("utf-8"))
    if exefs.is_dir():
        for p in sorted(exefs.iterdir(), key=lambda x: x.name.lower()):
            if p.is_file():
                _hash_file_meta(h, f"exefs/{p.name}", p)
    eff_mods = mods_dir if (mods_dir is not None and mods_dir.is_dir()) else grid0_mods
    if eff_mods is not None and eff_mods.is_dir():
        tools_dir = PC_DIR.parent / "tools"
        if str(tools_dir) not in sys.path:
            sys.path.insert(0, str(tools_dir))
        import grid0_ips
        stamp = grid0_ips.mods_exefs_stamp(eff_mods, mods_off if mods_dir is not None else "")
        h.update(f"mods_stamp={stamp}\n".encode("utf-8"))
    else:
        h.update(b"mods_stamp=none\n")
    if only_file is not None and only_file.is_file():
        _hash_file_content(h, "only_file", only_file)
    for p in sorted(TOOLS_DIR.glob("*.py"), key=lambda x: x.name.lower()):
        if p.name in {"build_pc_title.py", "link_images.py"}:
            continue
        _hash_file_content(h, f"tool/{p.name}", p)
    _hash_file_content(h, "grid0_ips.py", PC_DIR.parent / "tools" / "grid0_ips.py")
    return h.hexdigest()


def module_lift_key(images, module, chunk, selection):
    """Key the lifter on the patched image and the metadata it actually reads."""
    h = hashlib.sha256()
    h.update(f"{module}|{chunk}|{os.getenv('LIFT_REGCACHE', '1')}|{os.getenv('LIFT_VREGCACHE', '0')}".encode())
    for script in sorted(TOOLS_DIR.glob("*.py")):
        if script.name not in {"build_pc_title.py", "nso.py", "link_images.py"}:
            _hash_file_content(h, script.name, script)
    img_path = images / f"{module}.img"
    if img_path.is_file():
        _hash_file_content(h, "img", img_path)
    json_path = images / f"{module}.json"
    if json_path.is_file():
        # Lifted C++ is base-independent (uses runtime MB + offset), so ignore load_base shifts.
        try:
            info = json.loads(json_path.read_text(encoding="utf-8"))
            info.pop("load_base", None)
            h.update(b"json|")
            h.update(json.dumps(info, sort_keys=True, separators=(",", ":")).encode("utf-8"))
            h.update(b"\n")
        except (OSError, ValueError):
            _hash_file_content(h, "json", json_path)
    hints_path = images / f"{module}.functions.json"
    if hints_path.is_file():
        _hash_file_content(h, "functions.json", hints_path)
    if selection:
        _hash_file_content(h, "only_file", selection)
    return h.hexdigest()


def generated_outputs(gen, module):
    return {p.name: p.stat().st_size for p in gen.glob(f"{module}_*.cpp")}


def compute_link_fingerprint(images: Path, *, allow_unresolved: bool = False) -> str:
    h = hashlib.sha256()
    h.update(f"allow_unresolved={int(allow_unresolved)}\n".encode("utf-8"))
    if images.is_dir():
        layout_path = images / "layout.json"
        active_names: set[str] | None = None
        if layout_path.is_file():
            try:
                active_names = {row["name"] for row in json.loads(layout_path.read_text(encoding="utf-8"))}
            except (OSError, ValueError, KeyError, TypeError):
                active_names = None
        for p in sorted(images.iterdir(), key=lambda x: x.name.lower()):
            if not p.is_file() or p.name.endswith(".funcs.json"):
                continue
            if p.name in {"layout.json", "grid0-patches.stamp", "mods.stamp"}:
                _hash_file_meta(h, f"img/{p.name}", p)
            elif p.suffix in {".img", ".json"}:
                if active_names is None or p.stem in active_names:
                    _hash_file_meta(h, f"img/{p.name}", p)
    for name in ("link_images.py", "bootstrap_overrides.py"):
        p = TOOLS_DIR / name
        if p.is_file():
            _hash_file_content(h, f"tool/{name}", p)
    return h.hexdigest()


def compute_runtime_fingerprints() -> dict[str, str]:
    # ZIP extraction and AppImage mounts can give changed sources older mtimes
    # than the previous build's objects. Key the host compile commands on bytes.
    dm = PC_DIR.parent
    roots = (PC_DIR, dm / "gfx" / "nvn", dm / "gfx" / "tex", dm / "host")
    extensions = {".c", ".cc", ".cpp", ".mm", ".h", ".hpp", ".inc", ".inl", ".cmake"}
    digests = {key: hashlib.sha256() for key in ("all", "vulkan", "engine", "runtime", "runner")}
    for root in roots:
        for source in sorted(root.rglob("*")):
            if (source.suffix not in extensions and source.name != "CMakeLists.txt") or not source.is_file():
                continue
            if root == PC_DIR and "tests" in source.relative_to(PC_DIR).parts:
                continue
            if root == dm / "host" and source.suffix not in {".h", ".inc"}:
                continue
            record = source.relative_to(dm).as_posix().encode() + b"\0" + hashlib.sha256(source.read_bytes()).digest()
            groups = digests
            # Host headers and included implementation files can affect multiple
            # targets. Standalone translation units need only rebuild their library.
            if source.suffix in {".cpp", ".mm", ".c"} and source.parent == PC_DIR / "vulkan":
                group = "engine" if source.name in {"engine.cpp", "perf_overlay.cpp", "mac_window.mm"} else "vulkan"
                groups = ("all", group)
            elif source.suffix == ".cpp" and source.parent == PC_DIR / "aot" / "runtime":
                groups = ("all", "runner" if source.name == "run_module.cpp" else "runtime")
            for key in groups:
                digests[key].update(record)
    return {key: digest.hexdigest() for key, digest in digests.items()}


def detect_bundled_linux_toolchain(explicit: Path | None = None) -> Path | None:
    if not sys.platform.startswith("linux"):
        return None
    candidates: list[Path] = []
    if explicit is not None:
        candidates.append(explicit)
        if explicit.name == "bin":
            candidates.append(explicit.parent)
    # Bundled AppImage layout: <app>/nxnative/dm/pc -> <app>/toolchain
    if len(PC_DIR.parents) >= 3:
        candidates.append(PC_DIR.parents[2] / "toolchain")
    if len(PC_DIR.parents) >= 2:
        candidates.append(PC_DIR.parents[1] / "toolchain")
    clang_cxx = shutil.which("clang++")
    if clang_cxx:
        candidates.append(Path(clang_cxx).resolve().parent.parent)
    for cand in candidates:
        try:
            resolved = cand.resolve()
        except OSError:
            continue
        if resolved in (Path("/usr"), Path("/usr/local"), Path("/")):
            continue
        if (resolved / "bin" / "clang++").is_file() and (
            (resolved / "zig" / "zig").is_file() or (resolved / "lib" / "libvulkan.so").is_file()
        ):
            return resolved
    return None


def bundled_linux_cmake_args(tc_root: Path, py_exe: str) -> list[str]:
    tc_bin = tc_root / "bin"
    args = [
        f"-DCMAKE_C_COMPILER={tc_bin / 'clang'}",
        f"-DCMAKE_CXX_COMPILER={tc_bin / 'clang++'}",
        f"-DCMAKE_PREFIX_PATH={tc_root}",
        "-DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH=OFF",
        "-DCMAKE_IGNORE_PREFIX_PATH=/usr;/usr/local",
        f"-DPython3_EXECUTABLE={py_exe}",
        "-DCMAKE_LINK_DEPENDS_USE_LINKER=FALSE",
        "-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON",
        "-DINKYPAINT_PORTABLE_TOOLCHAIN=ON",
    ]
    ninja_bin = tc_bin / "ninja"
    if ninja_bin.is_file():
        args.append(f"-DCMAKE_MAKE_PROGRAM={ninja_bin}")
    ar_bin = tc_bin / "ar"
    ranlib_bin = tc_bin / "ranlib"
    if ar_bin.is_file():
        args.append(f"-DCMAKE_AR={ar_bin}")
    if ranlib_bin.is_file():
        args.append(f"-DCMAKE_RANLIB={ranlib_bin}")
    if (tc_root / "lib" / "libssl.a").is_file():
        args += [
            f"-DOPENSSL_ROOT_DIR:PATH={tc_root}",
            f"-DOPENSSL_INCLUDE_DIR:PATH={tc_root / 'include'}",
            f"-DOPENSSL_SSL_LIBRARY:FILEPATH={tc_root / 'lib' / 'libssl.a'}",
            f"-DOPENSSL_CRYPTO_LIBRARY:FILEPATH={tc_root / 'lib' / 'libcrypto.a'}",
            "-DOPENSSL_USE_STATIC_LIBS:BOOL=ON",
        ]
    if (tc_root / "lib" / "libvulkan.so").is_file():
        args += [
            f"-DVulkan_INCLUDE_DIR:PATH={tc_root / 'include'}",
            f"-DVulkan_LIBRARY:FILEPATH={tc_root / 'lib' / 'libvulkan.so'}",
        ]
    if (tc_root / "lib" / "cmake" / "glfw3").is_dir():
        args.append(f"-Dglfw3_DIR:PATH={tc_root / 'lib' / 'cmake' / 'glfw3'}")
    if (tc_root / "lib" / "libjpeg.a").is_file():
        args += [
            f"-DJPEG_INCLUDE_DIR:PATH={tc_root / 'include'}",
            f"-DJPEG_LIBRARY:FILEPATH={tc_root / 'lib' / 'libjpeg.a'}",
        ]
    return args


def lifted_outputs_ready(images: Path, gen: Path, modules: list[str]) -> bool:
    for mod in modules:
        manifest = gen / f"{mod}.lift-cache.json"
        if manifest.exists():
            try:
                saved = json.loads(manifest.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                return False
            if not isinstance(saved, dict) or saved.get("outputs") != generated_outputs(gen, mod):
                return False
        if not (images / f"{mod}.img").is_file():
            return False
        if not (images / f"{mod}.json").is_file():
            return False
        if not (gen / f"{mod}_table.cpp").is_file():
            return False
    return True


def _toolchain_cache_root() -> Path:
    base = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    return Path(base) / "inkypaint-linux-portable"


def toolchain_digest(tc_root: Path) -> str:
    """Fingerprint a toolchain by its contents, never by its timestamps.

    The packager rewrites the clang wrapper script in the toolchain on every AppImage build, so a
    timestamp key changed for every new AppImage and the mirror moved with it - which invalidated
    every dependency spelling once more, i.e. the very rebuild the mirror exists to prevent.
    """
    h = hashlib.sha256()
    for rel in ("bin/clang", "bin/clang++", "bin/ar", "bin/ranlib",
                "zig/lib/libcxx/include/__config"):
        h.update(f"{rel}|".encode("utf-8"))
        try:
            h.update((tc_root / rel).read_bytes())
        except OSError:
            h.update(b"missing")
        h.update(b"\n")
    for rel in ("zig/zig", "bin/cmake", "bin/ninja"):
        try:
            h.update(f"{rel}|{ (tc_root / rel).stat().st_size }\n".encode("utf-8"))
        except OSError:
            h.update(f"{rel}|missing\n".encode("utf-8"))
    return h.hexdigest()


def stable_toolchain_root(tc_root: Path, keep: Path | None = None) -> Path:
    """Return a toolchain at a path a build can keep depending on.

    Compilers record every header they open, including the toolchain's own C++ library, in their
    depfiles. An AppImage mounts at a fresh /tmp/.mount_* path on every launch, so those
    dependencies came back missing and ninja rebuilt all 542 lifted game chunks on every
    Recompile; the same restart also made CMake rewrite its rules with the new mount path. The
    bundled toolchain is therefore mirrored once into the user cache, keyed by its contents, and
    the build points at the mirror. A toolchain that already lives at a stable path (a source
    checkout, a package) is used as it is.

    `keep` is the symlink the build used last time. When its target still holds the same toolchain
    it is kept, because pointing the build at a different directory would invalidate every object
    file again.
    """
    try:
        resolved = tc_root.resolve()
    except OSError:
        return tc_root
    if not str(resolved).startswith(("/tmp/", "/var/tmp/")):
        return tc_root
    digest = toolchain_digest(resolved)
    cache = _toolchain_cache_root()
    if keep is not None:
        try:
            current = keep.resolve()
        except OSError:
            current = None
        if (current is not None and current.is_dir()
                and not str(current).startswith(("/tmp/", "/var/tmp/"))
                and toolchain_digest(current) == digest):
            return current
    dest = cache / f"toolchain-{digest[:16]}"
    if (dest / ".stable-toolchain").is_file():
        return dest
    # An older mirror may already hold this exact toolchain (the key changed once when it was keyed
    # by timestamps); reuse it rather than copying half a gigabyte again.
    if cache.is_dir():
        for cand in sorted(cache.glob("toolchain-*")):
            if cand.is_dir() and (cand / "bin" / "clang").is_file() and toolchain_digest(cand) == digest:
                return cand
    tmp = dest.with_name(dest.name + f".tmp{os.getpid()}")
    shutil.rmtree(tmp, ignore_errors=True)
    dest.parent.mkdir(parents=True, exist_ok=True)
    print(f"Mirroring the bundled toolchain to {dest} once (headers then stay at a stable path)", flush=True)
    shutil.copytree(resolved, tmp, symlinks=True)
    (tmp / ".stable-toolchain").write_text(digest + "\n", encoding="utf-8")
    shutil.rmtree(dest, ignore_errors=True)
    os.replace(tmp, dest)
    # A mirror another work folder still builds against must not disappear: deleting one is what
    # turned a mirror move into a full rebuild. Keep the newest few and, among those, only drop
    # directories that have been idle for a week.
    now = time.time()
    others = sorted((p for p in dest.parent.glob("toolchain-*") if p.is_dir() and p != dest
                     and not p.is_symlink()),
                    key=lambda p: p.stat().st_mtime, reverse=True)
    for stale in others[3:]:
        try:
            if now - stale.stat().st_mtime > 7 * 24 * 3600:
                shutil.rmtree(stale, ignore_errors=True)
        except OSError:
            pass
    return dest


def _update_symlink(link: Path, target: Path) -> Path:
    target_str = str(target.resolve())
    try:
        if link.is_symlink() and os.readlink(link) == target_str:
            return link
        if link.exists() or link.is_symlink():
            if link.is_dir() and not link.is_symlink():
                shutil.rmtree(link)
            else:
                link.unlink()
        link.symlink_to(target_str)
        return link
    except OSError:
        return target.resolve()


def _norm_cmake_path(path: Path | str) -> str:
    return Path(os.path.normpath(str(path))).as_posix().lower()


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
    parser.add_argument("--force-lift", action="store_true", help="force re-extracting and re-lifting even if inputs are unchanged")
    parser.add_argument("--skip-build", action="store_true", help="only extract, link, and lift without running CMake")
    parser.add_argument("--grid0-mods", type=Path, default=None, help="optional Grid0+ mods directory containing IPS patches")
    parser.add_argument("--mods-dir", type=Path, default=None, help="optional mods directory containing ExeFS modules and IPS/pchtxt patches")
    parser.add_argument("--mods-off", default="", help="slash-separated disabled mod names")
    parser.add_argument("--toolchain-dir", type=Path, default=None, help="optional bundled portable compiler toolchain root")
    args = parser.parse_args()

    py = sys.executable
    work = args.work_dir.resolve()
    images = work / "images"
    linked = work / "linked"
    gen = work / "generated"
    build = work / "build"
    for d in (images, gen):
        d.mkdir(parents=True, exist_ok=True)

    exefs_dir = args.exefs.resolve()
    grid0_mods_dir = args.grid0_mods.resolve() if args.grid0_mods is not None else None
    mods_dir = args.mods_dir.resolve() if args.mods_dir is not None else None
    only_file_path = args.only_file.resolve() if args.only_file is not None else None

    modules = [m.strip() for m in args.modules.split(",") if m.strip()]
    if not modules:
        parser.exit(2, "Specify at least one module in --modules\n")
    # Automatically include mod-provided subsdk* modules (e.g. Flexlion's subsdk0..subsdk9) in module order.
    has_code_mod = False
    if mods_dir is not None and mods_dir.is_dir():
        tools_dir = PC_DIR.parent / "tools"
        if str(tools_dir) not in sys.path:
            sys.path.insert(0, str(tools_dir))
        import grid0_ips
        for mod in grid0_ips.collect_enabled_mods(mods_dir, args.mods_off):
            ex = mod / "exefs"
            if not ex.is_symlink() and ex.is_dir():
                for entry in ex.iterdir():
                    if entry.is_file() and grid0_ips.is_exefs_module_file(entry.name) and entry.name != "main.npdm":
                        has_code_mod = True
    if args.modules == "rtld,main,sdk":
        extra_subs: set[str] = set()
        for idx in range(10):
            sub = f"subsdk{idx}"
            if (exefs_dir / sub).is_file():
                extra_subs.add(sub)
        if mods_dir is not None and mods_dir.is_dir():
            tools_dir = PC_DIR.parent / "tools"
            if str(tools_dir) not in sys.path:
                sys.path.insert(0, str(tools_dir))
            import grid0_ips
            for mod in grid0_ips.collect_enabled_mods(mods_dir, args.mods_off):
                ex = mod / "exefs"
                if not ex.is_symlink() and ex.is_dir():
                    for idx in range(10):
                        sub = f"subsdk{idx}"
                        if (ex / sub).is_file():
                            extra_subs.add(sub)
        if extra_subs:
            modules = ["rtld", "main", *sorted(extra_subs, key=lambda s: int(s[6:])), "sdk"]
    allow_unresolved = has_code_mod or any(m.startswith("subsdk") for m in modules)

    lift_stamp = images / "lift-inputs.stamp"
    want_lift_fp = compute_lift_fingerprint(
        exefs_dir, grid0_mods_dir, modules, args.chunk, only_file_path, mods_dir, args.mods_off
    )
    have_lift_fp = lift_stamp.read_text(encoding="utf-8", errors="replace").strip() if lift_stamp.is_file() else ""
    can_reuse_lift = (
        not args.force_lift
        and lifted_outputs_ready(images, gen, modules)
        and (args.skip_lift or have_lift_fp == want_lift_fp)
    )

    did_lift = False
    if can_reuse_lift:
        print("Reusing up-to-date lifted AOT sources (runtime/incremental rebuild)", flush=True)
        if not lift_stamp.is_file():
            lift_stamp.write_text(want_lift_fp + "\n", encoding="utf-8")
    else:
        did_lift = True
        images.mkdir(parents=True, exist_ok=True)
        lift_stamp.write_text("in-progress\n", encoding="utf-8")
        nso_cmd = [py, str(TOOLS_DIR / "nso.py"), str(exefs_dir), str(images), "--no-elf"]
        if mods_dir is not None:
            nso_cmd += ["--mods-dir", str(mods_dir)]
            if args.mods_off:
                nso_cmd += ["--mods-off", args.mods_off]
        elif grid0_mods_dir is not None:
            nso_cmd += ["--grid0-mods", str(grid0_mods_dir)]
        run(nso_cmd)

    link_stamp = linked / "link-inputs.stamp"
    want_link_fp = compute_link_fingerprint(images, allow_unresolved=allow_unresolved)
    have_link_fp = link_stamp.read_text(encoding="utf-8", errors="replace").strip() if link_stamp.is_file() else ""
    if not did_lift and (linked / "startup.tsv").is_file() and have_link_fp == want_link_fp:
        print("Reusing up-to-date prelinked images", flush=True)
        for stamp_name in ("grid0-patches.stamp", "mods.stamp"):
            stamp = images / stamp_name
            dst = linked / stamp_name
            if stamp.exists() and not dst.exists():
                shutil.copy2(stamp, dst)
    else:
        # Stage prelinked output beside linked/ and swap atomically so a failed link
        # never destroys an existing working linked/ directory.
        linked_stage = work / f".linked-stage-{os.getpid()}"
        if linked_stage.exists():
            shutil.rmtree(linked_stage)
        link_cmd = [py, str(TOOLS_DIR / "link_images.py"), str(images), str(linked_stage)]
        if allow_unresolved:
            link_cmd.append("--allow-unresolved")
        run(link_cmd)
        for stamp_name in ("grid0-patches.stamp", "mods.stamp"):
            stamp = images / stamp_name
            if stamp.exists():
                shutil.copy2(stamp, linked_stage / stamp_name)
        (linked_stage / "link-inputs.stamp").write_text(want_link_fp + "\n", encoding="utf-8")
        linked_old = work / f".linked-old-{os.getpid()}"
        if linked_old.exists():
            shutil.rmtree(linked_old)
        if linked.exists():
            linked.rename(linked_old)
        linked_stage.rename(linked)
        if linked_old.exists():
            shutil.rmtree(linked_old)

    any_lifted = False
    if did_lift:
        gen.mkdir(parents=True, exist_ok=True)
        for mod in modules:
            key = module_lift_key(images, mod, args.chunk, only_file_path)
            manifest = gen / f"{mod}.lift-cache.json"
            try:
                saved = json.loads(manifest.read_text(encoding="utf-8"))
            except (FileNotFoundError, ValueError):
                saved = {}
            if (not args.force_lift and isinstance(saved, dict) and saved.get("key") == key
                    and (gen / f"{mod}_table.cpp").is_file()
                    and saved.get("outputs") == generated_outputs(gen, mod)):
                print(f"Reusing generated {mod} module", flush=True)
                continue
            manifest.unlink(missing_ok=True)
            before_outputs = generated_outputs(gen, mod)
            run([py, str(TOOLS_DIR / "funcs.py"), str(images), mod])
            lift_cmd = [
                py, str(TOOLS_DIR / "lift.py"), str(images), mod, str(gen),
                "--chunk", str(args.chunk), "--include-leaf-returns",
                "--jobs", str(max(1, args.jobs)),
            ]
            if only_file_path:
                lift_cmd += ["--only-file", str(only_file_path)]
            run(lift_cmd)
            after_outputs = generated_outputs(gen, mod)
            if after_outputs != before_outputs:
                any_lifted = True
            manifest.write_text(json.dumps({"key": key, "outputs": after_outputs}), encoding="utf-8")
        lift_stamp.write_text(want_lift_fp + "\n", encoding="utf-8")

    if args.skip_build:
        print(f"Generated PC AOT sources in {gen} and linked images in {linked}")
        return

    want_force_inline = "OFF" if args.no_force_inline else "ON"
    want_window = "ON" if args.window else "OFF"
    want_modules_str = ";".join(modules)
    want_o0_str = ";".join(f.strip() for f in args.o0_files.split(",") if f.strip()) if args.o0_files else ""
    fingerprints = compute_runtime_fingerprints()
    runtime_fingerprint = fingerprints["all"]

    bundled_linux_tc = detect_bundled_linux_toolchain(args.toolchain_dir)
    cmake_src_dir = PC_DIR
    cmake_tc_root = bundled_linux_tc
    cmake_py_exe = py
    if bundled_linux_tc is not None and sys.platform.startswith("linux"):
        # AppImages mount at a fresh random /tmp/.mount_* path on every launch.
        # Anchor CMake's source and toolchain paths through stable symlinks inside
        # work/ so CMakeCache.txt and the 500+ lifted game .o files survive across
        # AppImage restarts and updates instead of forcing a full cold rebuild.
        nx_root = PC_DIR.parents[1].resolve()
        stable_nx = _update_symlink(work / ".nx", nx_root)
        stable_tc = _update_symlink(work / ".tc", stable_toolchain_root(bundled_linux_tc, work / ".tc"))
        if stable_nx.is_symlink() and (stable_nx / "dm" / "pc" / "CMakeLists.txt").is_file():
            cmake_src_dir = stable_nx / "dm" / "pc"
        if stable_tc.is_symlink() and (stable_tc / "bin" / "clang++").is_file():
            cmake_tc_root = stable_tc
            if (stable_tc / "bin" / "python").is_file():
                cmake_py_exe = str(stable_tc / "bin" / "python")
    cmake_exe = str(cmake_tc_root / "bin" / "cmake") if (cmake_tc_root and (cmake_tc_root / "bin" / "cmake").is_file()) else "cmake"
    cmake_cmd = [
        cmake_exe, "-S", str(cmake_src_dir), "-B", str(build),
        "-DCMAKE_BUILD_TYPE=Release",
        "-DINKYPAINT_PC_AOT=ON",
        f"-DINKYPAINT_AOT_FORCE_INLINE={want_force_inline}",
        f"-DINKYPAINT_PC_WINDOW={want_window}",
        f"-DINKYPAINT_AOT_RUN_MODULE={want_modules_str}",
        f"-DINKYPAINT_AOT_RUN_SOURCES={gen}",
        f"-DINKYPAINT_PC_RUNTIME_FINGERPRINT:STRING={runtime_fingerprint}",
    ]
    for group in ("vulkan", "engine", "runtime", "runner"):
        cmake_cmd.append(f"-DINKYPAINT_{group.upper()}_FINGERPRINT:STRING={fingerprints[group]}")
    use_ninja = bool(
        (cmake_tc_root and (cmake_tc_root / "bin" / "ninja").is_file())
        or shutil.which("ninja")
    )
    if use_ninja:
        cmake_cmd += ["-G", "Ninja"]
    clang_cxx = None
    if cmake_tc_root is not None:
        print(f"Using bundled portable Linux toolchain: {cmake_tc_root}", flush=True)
        clang_cxx = str(cmake_tc_root / "bin" / "clang++")
        cmake_cmd += bundled_linux_cmake_args(cmake_tc_root, cmake_py_exe)
    elif sys.platform.startswith("linux") or sys.platform == "win32":
        clang_c = shutil.which("clang")
        clang_cxx = shutil.which("clang++")
        if clang_c and clang_cxx:
            cmake_cmd += [f"-DCMAKE_C_COMPILER={clang_c}", f"-DCMAKE_CXX_COMPILER={clang_cxx}"]
        if sys.platform.startswith("linux") and shutil.which("ld.lld"):
            try:
                probe = subprocess.run(["ld.lld", "--version"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if probe.returncode == 0:
                    cmake_cmd += ["-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld"]
            except OSError:
                pass

    # If an existing CMakeCache points at a different source tree, compiler, or system libs
    # (e.g., dev checkout vs bundled portable launcher), clear the stale cache so CMake
    # reconfigures cleanly instead of aborting or leaking host packages.
    cache_file = build / "CMakeCache.txt"
    need_configure = True
    if cache_file.is_file():
        cache_text = cache_file.read_text(encoding="utf-8", errors="replace")
        want_src = _norm_cmake_path(cmake_src_dir)
        want_cxx = _norm_cmake_path(clang_cxx) if clang_cxx else ""
        want_gen = _norm_cmake_path(gen)
        stale = False
        opts_match = True
        cache_vals: dict[str, str] = {}
        cache_by_name: dict[str, str] = {}
        for line in cache_text.splitlines():
            if "=" not in line or line.startswith(("//", "#")):
                continue
            k, v = line.split("=", 1)
            cache_vals[k] = v
            kname = k.split(":", 1)[0]
            cache_by_name[kname] = v
            if kname == "CMAKE_HOME_DIRECTORY":
                if _norm_cmake_path(v) != want_src:
                    stale = True
            elif want_cxx and kname == "CMAKE_CXX_COMPILER":
                if _norm_cmake_path(v) != want_cxx:
                    stale = True
        if "CMAKE_HOME_DIRECTORY" not in cache_by_name:
            stale = True
        if cmake_tc_root is not None and not stale:
            tc_prefix = _norm_cmake_path(cmake_tc_root) + "/"
            if (
                cache_by_name.get("CMAKE_FIND_USE_CMAKE_SYSTEM_PATH") != "OFF"
                or cache_by_name.get("CMAKE_DISABLE_FIND_PACKAGE_PkgConfig") != "ON"
                or cache_by_name.get("OPENSSL_USE_STATIC_LIBS") != "ON"
                or not _norm_cmake_path(cache_by_name.get("OPENSSL_INCLUDE_DIR", "")).startswith(tc_prefix)
                or not _norm_cmake_path(cache_by_name.get("OPENSSL_CRYPTO_LIBRARY", "")).startswith(tc_prefix)
            ):
                stale = True
        if stale:
            print(f"Clearing stale CMake cache in {build}", flush=True)
            for fname in ("CMakeCache.txt", "build.ninja", "rules.ninja", ".ninja_deps", ".ninja_log"):
                (build / fname).unlink(missing_ok=True)
            cmake_files = build / "CMakeFiles"
            if cmake_files.is_dir():
                shutil.rmtree(cmake_files)
        else:
            have_gen = Path(cache_vals.get("INKYPAINT_AOT_RUN_SOURCES:PATH", "")).resolve().as_posix().lower() if cache_vals.get("INKYPAINT_AOT_RUN_SOURCES:PATH") else ""
            if (
                cache_vals.get("INKYPAINT_AOT_FORCE_INLINE:BOOL") != want_force_inline
                or cache_vals.get("INKYPAINT_PC_WINDOW:BOOL") != want_window
                or cache_vals.get("INKYPAINT_AOT_RUN_MODULE:STRING") != want_modules_str
                or have_gen != want_gen
                or cache_vals.get("INKYPAINT_AOT_O0_FILES:STRING", "") != want_o0_str
                or cache_vals.get("INKYPAINT_PC_RUNTIME_FINGERPRINT:STRING") != runtime_fingerprint
            ):
                opts_match = False
            build_ninja = build / "build.ninja"
            cmake_lists_fresh = (
                build_ninja.is_file()
                and build_ninja.stat().st_mtime_ns >= (PC_DIR / "CMakeLists.txt").stat().st_mtime_ns
                and build_ninja.stat().st_mtime_ns >= (PC_DIR / "aot" / "CMakeLists.txt").stat().st_mtime_ns
            )
            if not any_lifted and opts_match and use_ninja and cmake_lists_fresh:
                need_configure = False
    if want_o0_str:
        cmake_cmd.append(f"-DINKYPAINT_AOT_O0_FILES={want_o0_str}")
    if args.arch:
        cmake_cmd.append(f"-DCMAKE_OSX_ARCHITECTURES={args.arch}")
    if need_configure:
        run(cmake_cmd)
    else:
        print("Reusing existing CMake/Ninja configuration (incremental build)", flush=True)
    run([cmake_exe, "--build", str(build), "--config", "Release", "--target", "inkypaint-aot-run",
         "--parallel", str(max(1, args.jobs))])

    print(f"\nBuilt inkypaint-aot-run in {build}")
    print("Run with:")
    print(f"  DM_ROMFS=/path/to/RomFS.img DM_PC_SHADER_DIR=/path/to/spv "
          f"DM_PC_PIPELINE_CACHE={work}/vk-pipeline.cache DM_PC_WINDOW={'1' if args.window else '0'} DM_PC_FPS=60 \\")
    print(f"    {build}/aot/inkypaint-aot-run {linked} --boot /path/to/game.tsv")


if __name__ == "__main__":
    main()
