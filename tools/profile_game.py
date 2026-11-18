#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Launch a game directory without the launcher and keep an offline profile.

  python3 tools/profile_game.py /path/to/recompiled/GAME
  python3 tools/profile_game.py GAME --cpu off --gpu-profile 0 --buffer-stats 0 --background-pipelines off --set pipeline_optimize=1
  python3 tools/profile_game.py /path/to/recompiled/GAME --renderdoc
  python3 tools/profile_game.py /path/to/recompiled/GAME --base-save /path/to/save.dat
  python3 tools/profile_game.py GAME --background-pipelines off --cache-from /path/to/previous/capture
  python3 tools/profile_game.py /path/to/extracted/game --seconds 120
  python3 tools/profile_game.py /path/to/recompiled/GAME --headless --seconds 60
  python3 tools/profile_game.py GAME --script '30000:1,40000:400' --gpu-profile 2
  python3 tools/profile_game.py --analyze /path/to/profile --start 30 --end 60
  python3 tools/profile_game.py --analyze /path/to/profile --thread GPU

The game opens a window by default. Play normally, then close the window to
finish and save the profile. There is no time limit unless --seconds or --timeout
is supplied. --headless keeps unattended runs (60 seconds by default).
With --renderdoc, Ctrl+Shift+F12 captures a GPU frame for inspecting broken
meshes or shadows; the runtime must be able to load RenderDoc's library.
Leave --renderdoc out of performance runs: its Vulkan layer adds overhead
throughout the run, even when no frame is captured.

The CLI is configured and built automatically from this checkout, with Clang,
in build/profile-cli (four build jobs). On NixOS, run this tool inside `nix develop`.
--build-dir and --build-jobs change the build location and concurrency. --runtime
uses an existing binary instead; its build identity and CMake source are checked.
--allow-stale-runtime permits an intentionally different build for comparison.

Accepts a recompiled directory (including a parent with exactly one game), or
an extracted directory with exefs/main (or ExeFS/main). It reuses a local compiled
game only when every supplied ExeFS file matches by SHA-256, otherwise the CLI
driver recompiles it. A partial extraction without main.npdm needs such a match.
The supplied RomFS is used when complete. Missing files from an interrupted
extraction can be supplied by the matched local game only after SHA-256 checks
of every finished input file; .partial files are ignored for this check.
Linux CPU sampling needs Clang; no perf
permissions or extra Python packages are needed. --cpu off uses only runtime
and OS counters. Output defaults to local/profiles/<timestamp>.

The run gets copies of settings, caches and local saves; game data and code are
read in place. An existing global save is not imported. No files are uploaded.
Completed shader/pipeline caches are reused automatically for the same game code.
GPU driver disk caches persist in local/profile-cache/. --cache-from imports an
earlier capture, --cold-cache starts empty for a comparison. Each run writes its
own application cache; a completed run updates a small index for the next run.
--background-pipelines off avoids speculative warming and background optimized
links. Required pipelines still compile; this option does not skip draws. GPU execution
can be slower without optimized links; compare the same scene with warm caches.
For steady-state FPS tests, keep optimized links enabled while disabling warming:
--background-pipelines off --set pipeline_optimize=1. Allow optimization to finish
before measuring; cold compilation and steady-state rendering are separate tests.
--base-save replaces the session's initial saves with a copy of the given file
(named save.dat in game, or --save-name), account save directory, or full save/
tree containing user.<uid>/, device/, etc. The base is never written back.
CPU samples are flat PCs, not stacks; timer overruns and drops are reported.
GPU mode 1 times passes; mode 2 splits passes to time draws and changes cost.
All profiling adds overhead: use --cpu off --gpu-profile 0 --buffer-stats 0
for a comparison run. --start/--end are seconds since process launch, not since
gameplay begins. Cached symbols let --analyze work after the binaries move.
"""

import argparse
from bisect import bisect_right
from collections import Counter, defaultdict
import datetime
from functools import lru_cache
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
RECORD = struct.Struct('<QQII')


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2) + '\n')


def ensure_renderdoc():
    # Probe in a separate process: loading the capture library can install hooks,
    # which belong in the game process rather than in this profiling controller.
    result = subprocess.run([sys.executable, '-c', 'import ctypes; ctypes.CDLL("librenderdoc.so")'],
                            capture_output=True, text=True)
    if result.returncode:
        detail = result.stderr.strip().splitlines()[-1:] or ['library probe failed']
        raise ValueError('RenderDoc was requested but librenderdoc.so cannot be loaded: ' + detail[0] +
                         '\nRun inside the updated nix develop shell (omit --offline once if its new dependency '
                         'is not cached), or expose RenderDoc in LD_LIBRARY_PATH. Omit --renderdoc for CPU/GPU '
                         'timing logs without frame captures.')


def tool(name, build):
    found = shutil.which(name)
    if found:
        return found
    # A configured Nix build records its compiler even outside the dev shell.
    cache = build / 'CMakeCache.txt'
    if cache.exists():
        compiler = re.search(r'^CMAKE_C_COMPILER:[^=]+=(.+)$', cache.read_text(), re.M)
        if compiler:
            candidate = Path(compiler[1]).parent / name
            if candidate.is_file():
                return str(candidate)
    return None


def module_in(folder):
    modules = sorted(folder.glob('*_code.so')) + sorted(folder.glob('*_code.dylib'))
    if len(modules) > 1:
        raise ValueError(f'{folder} has several game modules; select one game directory')
    return modules[0] if modules else None


def extracted_exefs(folder):
    for name in ('exefs', 'ExeFS'):
        path = folder / name
        if (path / 'main').is_file():
            return path
    return None


def sha256_file(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def runtime_metadata(source, snapshot):
    """Identify the actual binary separately from the checkout whose diff we save."""
    data = snapshot.read_bytes()
    build = re.search(rb'ScarletNX [^\x00\n]{1,100} [0-9a-f]{7,40}(?:-dirty)?, committed '
                      rb'[0-9-]{10} \([^\x00\n)]{1,160}\)', data)
    cache = source.parent / 'CMakeCache.txt'
    home = re.search(r'^CMAKE_HOME_DIRECTORY:[^=]+=(.+)$', cache.read_text(), re.M) if cache.is_file() else None
    return {'source': str(source), 'sha256': hashlib.sha256(data).hexdigest(),
            'build': build[0].decode('utf-8', errors='replace') if build else None,
            'cmake_source_directory': home[1] if home else None}


def validate_runtime(info, revision, allow_stale=False):
    problems = []
    home = info['cmake_source_directory']
    if home and Path(home).resolve() != ROOT:
        problems.append('its CMake source is ' + home + ', not ' + str(ROOT))
    commit = re.search(r' ([0-9a-f]{7,40})(?:-dirty)?, committed ', info['build'] or '')
    if commit and revision and not revision.startswith(commit[1]):
        problems.append('its binary build is ' + commit[1] + ', but this checkout is ' + revision[:8])
    if problems and not allow_stale:
        raise ValueError('Runtime preflight failed: ' + '; '.join(problems) +
                         '. Omit --runtime to build this checkout automatically, or use '
                         '--allow-stale-runtime for an intentional prebuilt comparison.')
    for problem in problems:
        print('Warning: allowing prebuilt runtime: ' + problem, flush=True)


def build_runtime(build, out, jobs):
    cache = build / 'CMakeCache.txt'
    if cache.is_file():
        home = re.search(r'^CMAKE_HOME_DIRECTORY:[^=]+=(.+)$', cache.read_text(), re.M)
        if home and Path(home[1]).resolve() != ROOT:
            raise ValueError(f'{build} was configured from {home[1]}; choose a new --build-dir for {ROOT}')
    cmake, clang, clangxx = (shutil.which(name) for name in ('cmake', 'clang', 'clang++'))
    if not all((cmake, clang, clangxx)):
        raise ValueError('Automatic CLI builds need cmake, clang and clang++ on PATH. '
                         'On NixOS run: nix develop -c python3 tools/profile_game.py GAME')
    commands = [([cmake, '-S', str(ROOT), '-B', str(build),
                  '-DCMAKE_C_COMPILER=' + clang, '-DCMAKE_CXX_COMPILER=' + clangxx,
                  '-DCMAKE_BUILD_TYPE=RelWithDebInfo', '-DSNX_BUILD_GUI=OFF', '-DSNX_DEPLOY=OFF',
                  '-DSNX_BUILD_TESTING=OFF'], out / 'runtime-configure.log'),
                ([cmake, '--build', str(build), '--target', 'scarletnx', '-j', str(jobs)], out / 'runtime-build.log')]
    # The pinned release executable needs a conventional ELF loader. Nix supplies a native glslang instead.
    glslang = shutil.which('glslangValidator') or shutil.which('glslang')
    if glslang:
        commands[0][0].append('-DSNX_GLSLANG=' + glslang)
    if not cache.exists() and shutil.which('ninja'):
        commands[0][0].extend(['-G', 'Ninja'])
    for command, logfile in commands:
        print('Building CLI: ' + ' '.join(command) + '\nLog: ' + str(logfile), flush=True)
        with logfile.open('w') as log:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
        if result.returncode:
            tail = '\n'.join(logfile.read_text(errors='replace').splitlines()[-20:])
            raise ValueError(f'CLI build failed; see {logfile}\n{tail}')
    runtime = build / 'scarletnx'
    if not runtime.is_file():
        raise ValueError(f'CLI build completed without producing {runtime}; see {out / "runtime-build.log"}')
    return runtime


def compiled_roots(folder):
    from run_game import data_folder
    roots = [Path(data_folder()) / 'recompiled', folder.parent / 'recompiled',
             ROOT / 'local/profile-games']
    roots += list(folder.parent.glob('*/data/recompiled'))
    roots += list((ROOT / 'local/profiles').glob('*/prepared'))
    return list(dict.fromkeys(roots))


def matching_compiled(exefs, roots):
    # Check every supplied ExeFS file, not a folder name or title guess. A partial
    # extraction can then use the missing loader/NPDM from that exact compiled game.
    files = sorted(p for p in exefs.rglob('*') if p.is_file())
    hashes = {}
    for root in roots:
        for module in sorted(root.glob('*/*_code.so')):
            name = module.name.removesuffix('_code.so')
            if not (module.parent / (name + '.abi')).is_file():
                continue
            original = module.parent / (name + '_data/exefs')
            if not (exefs / 'main.npdm').is_file() and (
                    not (original / 'main.npdm').is_file() or not (original / 'rtld').is_file()):
                continue  # another partial extraction cannot supply the missing loader and title metadata
            for path in files:
                other = original / path.relative_to(exefs)
                if not other.is_file() or other.stat().st_size != path.stat().st_size:
                    break
                if path not in hashes:
                    hashes[path] = sha256_file(path)
                if hashes[path] != sha256_file(other):
                    break
            else:
                return module
    return None


def resolve_game(folder, runtime, out):
    if not folder.is_dir():
        raise ValueError(f'not a game directory: {folder}')
    module = module_in(folder)
    if not module:
        candidates = [p for p in folder.glob('*/*_code.so')]
        if len(candidates) == 1:
            module = candidates[0]
        elif len(candidates) > 1:
            raise ValueError('several games found; select the game subdirectory')
    exefs = extracted_exefs(folder) if not module else None
    if exefs:
        module = matching_compiled(exefs, compiled_roots(folder))
        if module:
            print(f'Reusing compiled code after SHA-256 verification: {module}', flush=True)
            return module, folder
        if not (exefs / 'main.npdm').is_file():
            raise ValueError(f'{exefs} has no main.npdm, so the title cannot be identified. No local compiled game '
                             'matches every supplied ExeFS file. Re-extract the complete ExeFS (including main.npdm '
                             'and rtld), or supply its recompiled game directory.')
        prepared = out / 'prepared'
        prepare_log = out / 'prepare.log'
        with prepare_log.open('w') as log:
            command = [str(runtime), '-r', str(folder), '--outdir', str(prepared),
                       '--runtime', str(runtime), '--tmpfs', '--jobs', '4']
            print('Recompiling the extracted game; see ' + str(prepare_log), flush=True)
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
        if result.returncode:
            tail = '\n'.join(prepare_log.read_text(errors='replace').splitlines()[-20:])
            raise ValueError(f'game preparation failed (exit {result.returncode}); {prepare_log}\n{tail}')
        modules = list(prepared.glob('*/*_code.so'))
        if len(modules) != 1:
            raise ValueError('recompilation did not produce one game; inspect prepare.log')
        module = modules[0]
    if not module:
        raise ValueError('need a recompiled game directory or an extracted directory with exefs/main')
    return module, folder if exefs else None


def raw_asset_source(folder, module):
    """Recover an interrupted extraction only from a byte-matching complete local tree."""
    name = module.name.removesuffix('_code.so')
    cached = module.parent / (name + '_data')
    original = next((folder / n for n in ('romfs', 'RomFS') if (folder / n).is_dir()), None)
    complete = cached / 'romfs'
    if not original or not complete.is_dir():
        return str(folder)
    files = {p.relative_to(original): p for p in original.rglob('*') if p.is_file()}
    partial = sum(p.name.endswith('.partial') for p in files.values())
    files = {rel: path for rel, path in files.items() if not path.name.endswith('.partial')}
    available = {p.relative_to(complete) for p in complete.rglob('*') if p.is_file()}
    missing = available - files.keys()
    if not missing:
        return str(folder)
    print(f'Raw RomFS has {partial} partial files and lacks {len(missing)} files from the matched local game. '
          f'Verifying {len(files)} finished files before using that complete source...', flush=True)
    for rel, path in sorted(files.items()):
        other = complete / rel
        if not other.is_file() or other.stat().st_size != path.stat().st_size or sha256_file(path) != sha256_file(other):
            raise ValueError(f'raw RomFS is incomplete and differs from the matched game at {rel}; '
                             'finish or repeat extraction before profiling this raw directory')
    print(f'Using the verified complete RomFS: {complete} (input files are unchanged)', flush=True)
    return str(cached) + '/.'


def game_folders(module):
    name = module.name.split('_code.')[0]
    folders = dict.fromkeys(('config', 'state', 'cache'), module.parent)
    record = module.parent / (name + '.folders')
    if record.is_file():
        for line in record.read_text().splitlines():
            key, _, value = line.partition('=')
            path = Path(value.strip())
            if key.strip() in folders and path.is_absolute() and path.is_dir():
                folders[key.strip()] = path
    return folders


def copy_base_save(source, target, save_name='save.dat'):
    """Import into a fresh session tree, never merge with the game's existing saves."""
    if source.is_file():
        account = target / 'user'
        account.mkdir(parents=True)
        shutil.copy2(source, account / save_name)
    else:
        kinds = {'user', 'system', 'bcat', 'device', 'temp', 'cache', 'sysbcat'}
        is_tree = any(p.is_dir() and (p.name in kinds or re.fullmatch(r'user\.[0-9a-fA-F]{32}', p.name))
                      for p in source.iterdir())
        shutil.copytree(source, target if is_tree else target / 'user', symlinks=False)


def cache_directory(path):
    """Accept a shader_cache directory or a previous capture directory."""
    path = path.expanduser().resolve()
    if path.name == 'shader_cache' and path.is_dir():
        return path
    candidates = [p for p in path.glob('game/*/shader_cache') if p.is_dir()]
    if len(candidates) == 1:
        return candidates[0]
    raise ValueError(f'{path} must be a shader_cache directory or a capture containing one game cache')


def reusable_cache(module, key, shared, profiles):
    """Use a completed snapshot; the running process always writes its own copy."""
    registry = shared / 'latest.json'
    if registry.is_file():
        try:
            row = json.loads(registry.read_text())
            cache = Path(row['shader_cache'])
            if row['game_module_sha256'] == key and cache.is_dir():
                return cache
        except (OSError, ValueError, KeyError, TypeError):
            pass
    # Bootstrap older captures made before the persistent index existed.
    candidates = sorted(profiles.glob('*/manifest.json'), key=lambda p: p.stat().st_mtime, reverse=True)
    for manifest in candidates:
        try:
            row = json.loads(manifest.read_text())
            if 'game_module_sha256' in row:
                matches = row['game_module_sha256'] == key
            else:
                matches = (Path(row['game_module']).resolve() == module.resolve() and
                           module.stat().st_mtime <= manifest.stat().st_mtime)
            status = json.loads((manifest.parent / 'capture.json').read_text())
            if matches and status['exit_code'] == 0 and not status.get('timeout') and not status.get('interrupted'):
                return cache_directory(manifest.parent)
        except (OSError, ValueError, KeyError, TypeError):
            continue
    return None


def publish_cache(shared, key, game):
    cache = game / 'shader_cache'
    if not cache.is_dir() or not any(cache.iterdir()):
        return
    shared.mkdir(parents=True, exist_ok=True)
    # Rename one small index atomically; simultaneous sessions never copy over each other's live cache files.
    with tempfile.NamedTemporaryFile(mode='w', dir=shared, prefix='.latest-', delete=False) as stream:
        json.dump({'game_module_sha256': key, 'shader_cache': str(cache.resolve())}, stream)
        temporary = Path(stream.name)
    temporary.replace(shared / 'latest.json')


def stage_game(module, out, base_save=None, save_name='save.dat', shader_cache=None, cold_cache=False):
    """Keep runtime writes in the capture, including saves within the data folder."""
    name = module.name.split('_code.')[0]
    source = module.parent
    folders = game_folders(module)
    game = out / 'game' / name
    game.mkdir(parents=True)
    (game / module.name).symlink_to(module)
    for suffix in ('.ini', '.hints', '.jitcache', '.abi'):
        origin = folders['config'] if suffix == '.ini' else folders['cache'] if suffix == '.jitcache' else source
        src = origin / (name + suffix)
        if src.is_file():
            shutil.copy2(src, game / src.name)
    data = game / (name + '_data')
    data.mkdir()
    original = source / data.name
    if original.is_dir():
        for item in original.iterdir():
            if item.name == 'save':
                if base_save is None:
                    shutil.copytree(item, data / item.name, symlinks=False)
            elif item.name in ('exefs', 'romfs'):
                continue  # --source reads these trees in place; the VFS refuses symlinks in data.
            elif item.is_dir():
                shutil.copytree(item, data / item.name, symlinks=False)
            else:
                shutil.copy2(item, data / item.name)
    if base_save is not None:
        copy_base_save(base_save, data / 'save', save_name)
    cache = shader_cache or folders['cache'] / 'shader_cache'
    if not cold_cache and cache.is_dir():
        shutil.copytree(cache, game / 'shader_cache', symlinks=False)
    (game / (name + '.folders')).write_text(''.join(f'{key}={game}\n' for key in ('config', 'state', 'cache')))
    return game, name


def proc_snapshot(pid):
    tasks = []
    for path in Path(f'/proc/{pid}/task').glob('*'):
        try:
            cpu, wait, slices = map(int, (path / 'schedstat').read_text().split())
            tasks.append([int(path.name), (path / 'comm').read_text().strip(), cpu, wait, slices])
        except (OSError, ValueError):
            pass
    return tasks


def cgroup_memory_max(pid):
    """memory.max of the cgroup v2 that pid is in ('max' or a byte count), or None while it cannot be read."""
    try:
        path = next(line[3:] for line in Path(f'/proc/{pid}/cgroup').read_text().splitlines() if line.startswith('0::'))
        return (Path('/sys/fs/cgroup' + path) / 'memory.max').read_text().strip()
    except (OSError, StopIteration):
        return None


def run_capture(command, out, environment, timeout, memory_limit=None, branches=None):
    start = time.monotonic_ns()
    write_json(out / 'clock.json', {'start_ns': start})
    telemetry = None
    if shutil.which('nvidia-smi'):
        telemetry = subprocess.Popen(['nvidia-smi', '--query-gpu=timestamp,index,name,utilization.gpu,'
            'utilization.memory,memory.used,memory.total,temperature.gpu,power.draw',
            '--format=csv', '-l', '1'], stdout=(out / 'nvidia.csv').open('w'), stderr=subprocess.DEVNULL)
    expired, interrupted = False, False
    try:
        with (out / 'console.log').open('w') as log, (out / 'sched.jsonl').open('w') as sched, \
                (out / 'maps.jsonl').open('w') as maps, (out / 'memory.jsonl').open('w') as memory:
            process = subprocess.Popen(command, cwd=out, env=environment, stdout=log,
                                       stderr=subprocess.STDOUT, start_new_session=True)
            last_maps = None
            memory_max = None
            try:
                while process.poll() is None:
                    now = time.monotonic_ns()
                    if branches is not None:
                        branches.poll(process.pid, (now - start) / 1e9)
                    # systemd-run moves itself into its scope before it execs the game: read until the limit shows
                    if memory_limit is not None and memory_max != str(memory_limit):
                        memory_max = cgroup_memory_max(process.pid) or memory_max
                    sched.write(json.dumps([now, proc_snapshot(process.pid)]) + '\n')
                    try:
                        raw_maps = Path(f'/proc/{process.pid}/maps').read_text()
                        # Guest data mappings change constantly. Only executable mappings can contain sample PCs.
                        current = '\n'.join(line for line in raw_maps.splitlines() if 'x' in line.split()[1])
                        if current != last_maps:
                            maps.write(json.dumps([now, current]) + '\n')
                            last_maps = current
                        status = Path(f'/proc/{process.pid}/status').read_text()
                        memory.write(json.dumps([now, {key: int(value) for key, value in
                            re.findall(r'^(VmRSS|VmHWM|RssAnon|RssFile|VmSwap):\s+(\d+) kB', status, re.M)}]) + '\n')
                    except OSError:
                        pass
                    if timeout is not None and (now - start) / 1e9 > timeout:
                        expired = True
                        break
                    time.sleep(.2)
            except KeyboardInterrupt:
                interrupted = True
            finally:
                if process.poll() is None:
                    os.killpg(process.pid, signal.SIGTERM)
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        os.killpg(process.pid, signal.SIGKILL)
                        process.wait()
        status = {'exit_code': process.returncode, 'timeout': expired, 'interrupted': interrupted,
                  'wall_seconds': (time.monotonic_ns() - start) / 1e9}
        if memory_limit is not None:
            status['memory_max'] = memory_max
        return status
    finally:
        if telemetry:
            telemetry.terminate()
            try:
                telemetry.wait(timeout=3)
            except subprocess.TimeoutExpired:
                telemetry.kill()
                telemetry.wait()


def map_entries(text):
    result = []
    for line in text.splitlines():
        parts = line.split(None, 5)
        if len(parts) < 6 or 'x' not in parts[1]:
            continue
        lo, hi = (int(x, 16) for x in parts[0].split('-'))
        result.append((lo, hi, int(parts[2], 16), parts[5]))
    return result


@lru_cache(maxsize=256)
def elf_segments(path):
    """Executable ELF64 segments, cached once per binary for offline lookup."""
    segments = []
    with open(path, 'rb') as stream:
        header = stream.read(64)
        if header[:4] != b'\x7fELF' or header[4] != 2:
            raise ValueError('symbol lookup requires ELF64')
        endian = '<' if header[5] == 1 else '>'
        phoff = struct.unpack_from(endian + 'Q', header, 32)[0]
        size, count = struct.unpack_from(endian + 'HH', header, 54)
        stream.seek(phoff)
        for _ in range(count):
            entry = stream.read(size)
            kind, flags, offset, address, _, filesz, _, _ = struct.unpack_from(endian + 'IIQQQQQQ', entry)
            if kind == 1 and flags & 1:
                segments.append((offset, address, filesz))
    return segments


def elf_address(path, file_offset):
    for offset, address, filesz in elf_segments(path):
        if offset <= file_offset < offset + filesz:
            return address + file_offset - offset
    raise ValueError('no executable ELF segment for PC')


def samples(out, start=0, end=math.inf):
    path = out / 'samples.bin'
    if not path.exists():
        return
    origin = json.loads((out / 'clock.json').read_text())['start_ns']
    with path.open('rb') as stream:
        while record := stream.read(RECORD.size):
            if len(record) != RECORD.size:
                break
            ns, pc, tid, weight = RECORD.unpack(record)
            if start <= (ns - origin) / 1e9 < end:
                yield ns, pc, tid, weight


def symbolize(out, build):
    snapshots = [json.loads(line) for line in (out / 'maps.jsonl').read_text().splitlines()]
    times = [row[0] for row in snapshots]
    mappings = [map_entries(row[1]) for row in snapshots]
    # Bind PCs to their mapping at sample time, including libraries loaded mid-run.
    locations = {}
    groups = defaultdict(dict)
    for ns, pc, _, _ in samples(out):
        index = bisect_right(times, ns) - 1
        key = f'{index}:{pc:x}'
        if key in locations:
            continue
        entry = next((m for m in mappings[index] if m[0] <= pc < m[1]), None) if index >= 0 else None
        path = entry[3] if entry else '[unmapped or JIT]'
        address = pc
        if entry and Path(path).is_file():
            try:
                address = elf_address(path, pc - entry[0] + entry[2])
                groups[path].setdefault(address, []).append(key)
            except (OSError, ValueError, struct.error):
                pass
        locations[key] = {'module': path, 'address': hex(address), 'function': '??', 'source': '??:0'}
    addr2line = tool('llvm-addr2line', build) or tool('addr2line', build)
    if addr2line:
        for path, addresses in groups.items():
            rows = list(addresses)
            result = subprocess.run([addr2line, '-f', '-C', '-e', path],
                input=''.join(f'{pc:x}\n' for pc in rows), capture_output=True, text=True)
            lines = result.stdout.splitlines()
            if result.returncode == 0 and len(lines) == len(rows) * 2:
                for i, pc in enumerate(rows):
                    for key in addresses[pc]:
                        locations[key].update(function=lines[i * 2], source=lines[i * 2 + 1])
    write_json(out / 'symbols.json', {'map_times': times, 'locations': locations,
                                    'symbolizer': addr2line})


def analyze(out, start=0, end=math.inf, thread=None):
    counts, source_counts, by_thread, modules = Counter(), Counter(), Counter(), Counter()
    cached = json.loads((out / 'symbols.json').read_text()) if (out / 'symbols.json').exists() else {}
    times, locations = cached.get('map_times', []), cached.get('locations', {})
    names, previous, cpu = {}, {}, Counter()
    origin = json.loads((out / 'clock.json').read_text())['start_ns']
    for line in (out / 'sched.jsonl').read_text().splitlines():
        ns, tasks = json.loads(line)
        for tid, name, used, wait, slices in tasks:
            names[tid] = name
            if tid in previous and start <= (previous[tid][0] - origin) / 1e9 and (ns - origin) / 1e9 < end:
                cpu[tid] += max(0, used - previous[tid][1])
            previous[tid] = ns, used
    def selected(tid):
        return thread is None or str(tid) == thread or thread.lower() in names.get(tid, '').lower()
    total = 0
    for ns, pc, tid, weight in samples(out, start, end):
        if not selected(tid):
            continue
        key = f'{bisect_right(times, ns) - 1}:{pc:x}'
        location = locations.get(key, {'module': '[unknown]', 'address': hex(pc), 'function': '??', 'source': '??:0'})
        function = location['function'] if location['function'] != '??' else location['address']
        counts[(location['module'], function)] += weight
        source_counts[(location['module'], function, location['source'])] += weight
        modules[location['module']] += weight
        by_thread[tid] += weight
        total += weight
    sources = defaultdict(Counter)
    for (module, function, source), count in source_counts.items():
        sources[module, function][source] += count
    hot = [{'module': p, 'function': f, 'source': sources[p, f].most_common(1)[0][0],
            'weight': n, 'percent': 100 * n / total} for (p, f), n in counts.most_common(100)]
    hot_sources = [{'module': p, 'function': f, 'source': s, 'weight': n, 'percent': 100 * n / total}
                   for (p, f, s), n in source_counts.most_common(100)]
    threads = [{'tid': tid, 'name': names.get(tid, '?'), 'sample_weight': by_thread[tid],
                'cpu_seconds': cpu[tid] / 1e9} for tid in sorted(set(cpu) | set(by_thread),
                                                              key=lambda t: cpu[t], reverse=True) if selected(tid)]
    report = {'start': start, 'end': end if math.isfinite(end) else None, 'sample_weight': total,
              'hot_functions': hot, 'hot_sources': hot_sources, 'threads': threads, 'thread_filter': thread,
              'modules': [{'path': p, 'weight': n} for p, n in modules.most_common()]}
    runlog = out / 'game.log'
    text = runlog.read_text(errors='replace') if runlog.exists() else (out / 'console.log').read_text(errors='replace')
    # Preserve complete counter/timestamp reports for offline analysis, without pretending to infer causality.
    lines = text.splitlines()
    gpu = [line for line in lines if re.search(r'vulkan:|gpu profile:|gpu-profile:|perf:|frames=|shutdown:.*(GPU|NVN)', line)]
    (out / 'gpu-report.txt').write_text('\n'.join(gpu) + '\n')
    issues = [line for line in lines if re.search(r'FATAL|device.lost|\*\*\* Crash|svcBreak|unknown option|not a setting', line, re.I)]
    console = (out / 'console.log').read_text(errors='replace')
    issues += [line for line in console.splitlines()
               if re.search(r'FATAL|device.lost|\*\*\* Crash|svcBreak|unknown option|not a setting', line, re.I)]
    report['issues'] = list(dict.fromkeys(issues))[-50:]
    report['frames'] = re.findall(r'frames=(\d+)', console)[-1:]
    report['perf'] = [line for line in lines if 'perf:' in line][-20:]
    report['capture'] = json.loads((out / 'capture.json').read_text())
    if (out / 'manifest.json').is_file():
        manifest = json.loads((out / 'manifest.json').read_text())
        report['cache'] = manifest.get('cache')
        report['pipeline_background'] = {key: manifest.get('settings', {}).get(key)
                                         for key in ('pipeline_warm', 'pipeline_optimize')}
    report['gpu_windows'] = [{'frames': int(frames), 'passes_ms_per_frame': float(ms), 'untimed_passes': int(lost)}
        for frames, ms, lost in re.findall(r'GPU over (\d+) frames: ([0-9.]+) ms a frame in passes,.*?(\d+) passes untimed', text)]
    quality = []
    if (out / 'manifest.json').is_file() and manifest.get('branch_counts', {}).get('enabled'):
        quality.append('Guest branch counters are enabled; this capture does not qualify steady-state FPS.')
    if any(row['untimed_passes'] for row in report['gpu_windows']):
        quality.append('GPU reports contain untimed passes; their time totals are partial.')
    sampler = report['capture'].get('sampler', {})
    if sampler:
        quality.append(f"CPU sampler: valid={sampler.get('valid')}, dropped={sampler.get('dropped', '?')}, "
                       f"timer overruns={sampler.get('timer_overruns', '?')}; sample weights include overruns.")
    report['quality'] = quality
    write_json(out / 'report.json', report)
    summary = [f'Profile: {out}', f'Window: {start:g} .. {end:g} seconds since process launch',
               f'Thread filter: {thread or "all"}', f'Sample weight: {total}',
               'CPU cost is flat self time; profiler overhead is included.', *quality, '',
               'Threads (sampled OS CPU seconds):']
    summary += [f"  {t['cpu_seconds']:9.3f}s  {t['name']} (tid {t['tid']})" for t in threads[:25]]
    summary += ['', 'Hot functions:']
    summary += [f"  {r['percent']:6.2f}%  {r['function']}  {r['source']} [{Path(r['module']).name}]" for r in hot[:40]]
    summary += ['', 'Frame reports:'] + report['perf'] + ['', 'Issues:'] + report['issues']
    summary += ['', 'See gpu-report.txt, report.json, capture.json, samples.bin, sched.jsonl and symbols.json.',
                'GPU/runtime reports cover the whole run; only CPU samples and thread deltas use the selected window.']
    (out / 'report.txt').write_text('\n'.join(summary) + '\n')
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                     allow_abbrev=False)
    parser.add_argument('game', nargs='?', type=Path)
    parser.add_argument('--analyze', type=Path, help='regenerate reports without launching a game')
    parser.add_argument('--runtime', type=Path, help='use a prebuilt runtime instead of automatically building the CLI')
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build/profile-cli', help='automatic CLI build directory')
    parser.add_argument('--build-jobs', type=int, default=4, help='automatic CLI build jobs (default: 4)')
    parser.add_argument('--allow-stale-runtime', action='store_true', help='allow --runtime from another checkout or commit')
    parser.add_argument('--out', type=Path)
    parser.add_argument('--headless', action='store_true', help='run without a game window (default: windowed)')
    parser.add_argument('--seconds', type=int, help='game time limit; 0 = unlimited (default: unlimited windowed, 60 headless)')
    parser.add_argument('--timeout', type=float, help='wall deadline including preparation (default: unlimited, or 2*seconds+90 for timed runs)')
    parser.add_argument('--renderdoc', action='store_true', help='enable GPU frame captures with Ctrl+Shift+F12')
    parser.add_argument('--cache-dir', type=Path, default=ROOT / 'local/profile-cache', help='persistent cache index and GPU driver caches')
    parser.add_argument('--cache-from', type=Path, help='seed shader/pipeline caches from an earlier capture or shader_cache directory')
    parser.add_argument('--cold-cache', action='store_true', help='start with empty application and GPU driver caches')
    parser.add_argument('--background-pipelines', choices=('on', 'off'),
                        help='off disables speculative warming and background pipeline optimization; required pipelines still compile')
    parser.add_argument('--script', default='', help='timestamped button inputs; default: boot/attract scene')
    parser.add_argument('--state', help='load an existing save-state slot')
    parser.add_argument('--base-save', type=Path, help='copy this save file, account directory, or full save/ tree into the session')
    parser.add_argument('--save-name', default='save.dat', help='in-game filename for a --base-save file (default: save.dat)')
    parser.add_argument('--cpu', choices=('sample', 'off'), default='sample')
    parser.add_argument('--interval-ms', type=float, default=1)
    parser.add_argument('--gpu-profile', type=int, choices=(0, 1, 2), default=1)
    parser.add_argument('--buffer-stats', type=int, choices=(0, 1), default=1)
    parser.add_argument('--vram-budget', type=int, metavar='MB',
                        help="keep the renderer's caches within MB of GPU memory (vk_budget_mb), as on a smaller GPU")
    parser.add_argument('--ram-limit', type=int, metavar='MB',
                        help="cap the game's memory at MB in a systemd user scope (MemoryMax), as on a machine with less "
                             'RAM; past it the kernel swaps or kills the game')
    parser.add_argument('--set', action='append', default=[], metavar='KEY=VALUE')
    parser.add_argument('--branch-counts', action='store_true',
                        help='collect an ir_branch_counts module for --ir_branch_profile; adds profiling overhead')
    parser.add_argument('--branch-counts-start', type=float, default=30,
                        help='start collecting branch count deltas this many seconds after launch (default: 30)')
    parser.add_argument('--start', type=float, default=0)
    parser.add_argument('--end', type=float, default=math.inf)
    parser.add_argument('--thread', help='CPU thread name substring or numeric TID for the report')
    args = parser.parse_args(argv)
    if args.seconds is None:
        args.seconds = 60 if args.headless else 0
    if not math.isfinite(args.start) or args.start < 0 or math.isnan(args.end) or args.end <= args.start:
        parser.error('invalid analysis time window')
    if not math.isfinite(args.branch_counts_start) or args.branch_counts_start < 0:
        parser.error('--branch-counts-start must be nonnegative and finite')
    if args.branch_counts and args.ram_limit is not None:
        parser.error('--branch-counts needs a directly launched child, without --ram-limit')
    if args.analyze:
        analyze(args.analyze.resolve(), args.start, args.end, args.thread)
        print(args.analyze.resolve() / 'report.txt')
        return 0
    if not args.game or args.seconds < 0 or not math.isfinite(args.interval_ms) or not .1 <= args.interval_ms <= 1000:
        parser.error('supply a game directory, nonnegative seconds, and sampling interval from .1 to 1000 ms')
    if args.timeout is not None and (not math.isfinite(args.timeout) or args.timeout <= 0):
        parser.error('timeout must be positive and finite')
    if platform.system() != 'Linux':
        parser.error('this profiling runner currently supports Linux')
    if args.base_save is not None:
        args.base_save = args.base_save.expanduser().resolve()
        if not args.base_save.is_file() and not args.base_save.is_dir():
            parser.error(f'base save does not exist: {args.base_save}')
    if args.save_name in ('', '.', '..') or '/' in args.save_name or '\\' in args.save_name:
        parser.error('--save-name must be a filename without path separators')
    if args.build_jobs < 1:
        parser.error('--build-jobs must be positive')
    if args.allow_stale_runtime and args.runtime is None:
        parser.error('--allow-stale-runtime requires --runtime')
    if args.vram_budget is not None and args.vram_budget < 1:
        parser.error('--vram-budget must be positive')
    if args.ram_limit is not None:
        if args.ram_limit < 1:
            parser.error('--ram-limit must be positive')
        if not shutil.which('systemd-run'):
            parser.error('--ram-limit needs systemd-run and a systemd user manager')
    game_folder = args.game.expanduser().resolve()
    if not game_folder.is_dir():
        parser.error(f'game directory does not exist: {game_folder}')
    if args.renderdoc:
        ensure_renderdoc()
    if args.cold_cache and args.cache_from:
        parser.error('--cold-cache cannot be combined with --cache-from')
    out = (args.out or ROOT / 'local/profiles' / datetime.datetime.now().strftime('%Y%m%d-%H%M%S-%f')).resolve()
    out.mkdir(parents=True, exist_ok=False)
    if args.runtime is None:
        runtime = build_runtime(args.build_dir.expanduser().resolve(), out, args.build_jobs)
    else:
        runtime = args.runtime.expanduser().resolve()
    if not runtime.is_file() or not os.access(runtime, os.X_OK):
        raise ValueError(f'the selected runtime is missing or not executable: {runtime}')
    # Freeze the selected build before game preparation can invoke the driver or deploy any binaries.
    saved_runtime = out / 'runtime'
    shutil.copy2(runtime, saved_runtime)
    runtime_info = runtime_metadata(runtime, saved_runtime)
    revision = subprocess.run(['git', '-C', str(ROOT), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
    write_json(out / 'preflight.json', {'runtime': runtime_info, 'revision': revision,
                                     'automatic_build': args.runtime is None})
    print('Runtime: ' + str(runtime), flush=True)
    if runtime_info['build']:
        print('Binary build: ' + runtime_info['build'], flush=True)
    if runtime_info['cmake_source_directory']:
        print('CMake source: ' + runtime_info['cmake_source_directory'], flush=True)
    validate_runtime(runtime_info, revision, args.allow_stale_runtime)
    build = runtime.parent
    library = None
    if args.cpu == 'sample':
        clang = tool('clang', build)
        if not clang:
            raise ValueError('Clang is needed for CPU sampling; use nix develop or --cpu off')
        library = out / 'cpu_sample.so'
        with (out / 'sampler-build.log').open('w') as log:
            subprocess.run([clang, '-std=c99', '-O2', '-shared', '-fPIC', str(ROOT / 'tools/cpu_sample.c'),
                            '-pthread', '-ldl', '-lrt', '-o', str(library)], check=True, stdout=log, stderr=subprocess.STDOUT)
    module, raw_source = resolve_game(game_folder, runtime, out)
    asset_source = raw_asset_source(raw_source, module) if raw_source else None
    module_key = sha256_file(module)
    shared_cache = args.cache_dir.expanduser().resolve() / module_key
    seed = None
    if not args.cold_cache:
        seed = cache_directory(args.cache_from) if args.cache_from else reusable_cache(
            module, module_key, shared_cache, ROOT / 'local/profiles')
    if seed:
        print('Reusing shader/pipeline cache: ' + str(seed), flush=True)
    game, name = stage_game(module, out, args.base_save, args.save_name, seed, args.cold_cache)
    if raw_source:
        # Keep the supplied assets. Copy the matched loader/metadata into the writable
        # staging tree, then lay all supplied ExeFS files over them. RomFS stays read-only.
        exefs = game / (name + '_data/exefs')
        original = module.parent / (name + '_data/exefs')
        if original.is_dir():
            shutil.copytree(original, exefs)
        shutil.copytree(extracted_exefs(raw_source), exefs, dirs_exist_ok=True)
    if args.state:
        if Path(args.state).name != args.state:
            raise ValueError('--state must be a slot name without path separators')
        source = module.parent / 'states' / f'{name}.{args.state}.snxstate'
        if not source.is_file():
            raise ValueError(f'the selected save state is missing: {source}')
        (game / 'states').mkdir()
        shutil.copy2(source, game / 'states' / source.name)
    # The original game module stays in place; the runtime snapshot was made at preflight.
    shutil.copy2(__file__, out / 'profile_game.py')
    settings = {'seconds': str(args.seconds), 'log': '2', 'vk_gpu_profile': str(args.gpu_profile),
                'vk_buffer_stats': str(args.buffer_stats), 'save_layout': 'game', 'shot': str(out / 'frame')}
    if args.renderdoc:
        (out / 'renderdoc').mkdir()
        settings['renderdoc'] = str(out / 'renderdoc/frame')
    if args.background_pipelines is not None:
        settings['pipeline_warm'] = settings['pipeline_optimize'] = '1' if args.background_pipelines == 'on' else '0'
    original_data = module.parent / (name + '_data')
    if (original_data / 'exefs').is_dir():
        # The CLI classifier treats a bare *_data beside an ABI stamp as a recompiled game.
        # Here it is explicitly a read-only extraction source, rather than a game to launch.
        settings['source'] = str(original_data) + '/.'
    if raw_source:
        settings['source'] = asset_source
    if args.script:
        settings['script'] = args.script
    if args.state:
        settings['state_load'] = '0:' + args.state
    if args.vram_budget is not None:
        settings['vk_budget_mb'] = str(args.vram_budget)
    for value in args.set:
        key, separator, val = value.partition('=')
        if not separator or not re.fullmatch(r'[a-z][a-z0-9_]*', key) or not val or key in ('game', 'headless', 'seconds', 'save_layout'):
            raise ValueError(f'invalid or reserved setting: {value}')
        settings[key] = val
    command = [str(saved_runtime)] + (['--headless'] if args.headless else []) + ['--game=' + str(game)]
    # The CLI parser requires a positive --seconds; omitting it uses the runtime's unlimited default.
    command += [f'--{key}={value}' for key, value in settings.items() if key != 'seconds' or args.seconds > 0]
    environment = dict(os.environ)
    if args.renderdoc:
        environment['ENABLE_VULKAN_RENDERDOC_CAPTURE'] = '1'
        environment['RENDERDOC_DEBUG_LOG_FILE'] = str(out / 'renderdoc/renderdoc.log')
    for kind in ('DATA', 'CONFIG', 'CACHE', 'STATE'):
        environment[f'XDG_{kind}_HOME'] = str(out / ('user-' + kind.lower()))
    driver_cache = (out / 'user-cache') if args.cold_cache else shared_cache / 'driver-cache'
    driver_cache.mkdir(parents=True, exist_ok=True)
    environment['XDG_CACHE_HOME'] = str(driver_cache)
    # NVIDIA otherwise sees each isolated capture's XDG directory as a fresh disk cache.
    environment['__GL_SHADER_DISK_CACHE_PATH'] = str(driver_cache / 'nvidia')
    (driver_cache / 'nvidia').mkdir(exist_ok=True)
    if library:
        environment['LD_PRELOAD'] = str(library) + (':' + environment['LD_PRELOAD'] if environment.get('LD_PRELOAD') else '')
        environment.update(SNX_SAMPLE_PARENT_PID=str(os.getpid()), SNX_SAMPLE_PATH=str(out / 'samples.bin'),
            SNX_SAMPLE_CAPACITY='4096', SNX_SAMPLE_POLL_NS='2000000',
            SNX_SAMPLE_INTERVAL_NS=str(round(args.interval_ms * 1e6)))
    memory_limit = args.ram_limit * 1024 * 1024 if args.ram_limit is not None else None
    if memory_limit is not None:
        # systemd-run --scope moves itself into the new scope and then execs the command, so the game keeps the PID
        # that the sampling loop reads. The CPU sampler goes into the game through env, not into systemd-run.
        preload = environment.pop('LD_PRELOAD', None)
        command = (['systemd-run', '--user', '--scope', '--quiet', '--collect', '-p', f'MemoryMax={memory_limit}', '--'] +
                   (['env', 'LD_PRELOAD=' + preload] if preload else []) + command)
    with (out / 'source.patch').open('w') as patch:
        subprocess.run(['git', '-C', str(ROOT), 'diff', 'HEAD', '--', 'src', 'tools', 'CMakeLists.txt'], stdout=patch, check=True)
    write_json(out / 'manifest.json', {'command': command, 'settings': settings, 'game_module': str(module),
        'raw_source': str(raw_source) if raw_source else None,
        'game_module_sha256': module_key,
        'cache': {'cold': args.cold_cache, 'seed': str(seed) if seed else None,
                  'shared': str(shared_cache), 'driver_cache': str(driver_cache)},
        'asset_source': asset_source,
        'headless': args.headless,
        'branch_counts': {'enabled': args.branch_counts, 'start_seconds': args.branch_counts_start},
        'constraints': {'vram_budget_mb': args.vram_budget, 'ram_limit_mb': args.ram_limit},
        'base_save': str(args.base_save) if args.base_save else None,
        'save_name': args.save_name if args.base_save and args.base_save.is_file() else None,
        'runtime_sha256': runtime_info['sha256'], 'runtime': runtime_info, 'revision': revision,
        'automatic_build': args.runtime is None,
        'platform': platform.platform(), 'python': sys.version, 'sampling': args.cpu,
        'interval_ms': args.interval_ms, 'ring_capacity': 4096,
        'environment': {key: environment[key] for key in ('LD_LIBRARY_PATH', 'VK_ICD_FILENAMES', 'VK_DRIVER_FILES',
            'VK_ADD_IMPLICIT_LAYER_PATH', 'VK_IMPLICIT_LAYER_PATH', 'VK_LAYER_PATH', 'VK_INSTANCE_LAYERS',
            'ENABLE_VULKAN_RENDERDOC_CAPTURE', 'RENDERDOC_DEBUG_LOG_FILE', 'XDG_DATA_DIRS',
                       '__GL_SHADER_DISK_CACHE',
                       '__GL_SHADER_DISK_CACHE_PATH', 'XDG_CACHE_HOME') if key in environment},
        'limits': 'Flat CPU samples; no call stacks. Instrumentation changes timings. Global saves are not imported.'})
    duration = f'{args.seconds}s' if args.seconds else 'until the game exits'
    print(f'Capturing {duration}; output: {out}', flush=True)
    if not args.headless:
        print('Play normally; close the game window to finish and save the profile.', flush=True)
    if args.renderdoc:
        print('Ctrl+Shift+F12 captures a GPU frame into ' + str(out / 'renderdoc'), flush=True)
    timeout = args.timeout if args.timeout is not None else 2 * args.seconds + 90 if args.seconds else None
    branches = None
    if args.branch_counts:
        from branch_counts import Capture
        branches = Capture(module, out / 'branch-profile.txt', args.branch_counts_start, module_key)
    status = run_capture(command, out, environment, timeout, memory_limit, branches)
    if branches is not None:
        branches.finish()
    write_json(out / 'capture.json', status)
    if memory_limit is not None and status['memory_max'] != str(memory_limit):
        print(f"the RAM limit did not take effect: the game's cgroup had memory.max {status['memory_max']}, not "
              f'{memory_limit}; the user manager may not have the memory controller delegated', file=sys.stderr)
    if library:
        from profile_cpu import recover
        try:
            status['sampler'] = recover(out / 'samples.bin')
        except (OSError, ValueError, struct.error) as error:
            status['sampler'] = {'valid': False, 'error': str(error)}
        write_json(out / 'capture.json', status)
    log = game / (name + '.log')
    if log.exists():
        shutil.copy2(log, out / 'game.log')
    if (game / (name + '.ini')).exists():
        shutil.copy2(game / (name + '.ini'), out / 'settings.ini')
    symbolize(out, build)
    report = analyze(out, args.start, args.end, args.thread)
    if (not args.cold_cache and not status['exit_code'] and not status['timeout'] and
            not status['interrupted'] and not report['issues']):
        publish_cache(shared_cache, module_key, game)
    print(out / 'report.txt')
    if status['exit_code'] or status['timeout'] or status['interrupted'] or report['issues']:
        return 1
    if library and not status['sampler']['valid']:
        print('CPU sample accounting is incomplete; inspect capture.json', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f'profile_game: {error}', file=sys.stderr)
        raise SystemExit(1)
