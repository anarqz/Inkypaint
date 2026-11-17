# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Require an exclusive NVIDIA rig before and during a benchmark.

Other applications with a graphics or compute context block the workload, even
when a utilization sample is idle. --allow-idle-pid permits explicitly selected idle background
processes. New clients, recognized games and activity on any engine still block. Display infrastructure and the exact supplied
capture/runtime executable are allowed. GPU clients created by the guarded
command are allowed too, so its correctness tests can use the GPU. On
interference only descendants of the
command this wrapper created are stopped. No process arguments are inspected.

The command must stay in the foreground until its workload exits.

Example:
  python3 tools/benchmark_gpu_guard.py --allow-run /path/to/capture
    --evidence /path/to/guard.json -- python3 tools/profile_game.py ...
"""
import argparse
import json
import os
import pathlib
import select
import re
import signal
import subprocess
import sys
import time
INFRASTRUCTURE = {'Hyprland', 'hyprpaper', 'Xwayland', 'Xorg', 'kwin_wayland', 'kwin_x11', 'gnome-shell'}

def clients(allowed_run=None, owned_root=None, idle_clients=None):
    """Return GPU clients other than display infrastructure and this capture."""
    result = subprocess.run(['nvidia-smi', 'pmon', '-c', '1', '-s', 'um'], capture_output=True, text=True, check=True)
    if not any((line.lstrip().startswith('#') and 'pid' in line.lower() and ('type' in line.lower()) for line in result.stdout.splitlines())):
        raise ValueError('GPU process monitoring did not return a supported table')
    owned = descendants(owned_root) if owned_root is not None else {}
    blocked = []
    for line in result.stdout.splitlines():
        cols = line.split()
        if not cols or cols[0] == '#' or len(cols) < 5 or (not cols[1].isdigit()):
            continue
        pid = int(cols[1])
        p = pathlib.Path('/proc') / str(pid)
        try:
            name = (p / 'comm').read_text().strip()
            exe = os.readlink(p / 'exe')
        except FileNotFoundError:
            continue
        except PermissionError:
            name = '[unreadable]'
            exe = ''
        if pid in owned and process_identity(pid) == owned[pid]:
            continue
        infrastructure_name = pathlib.Path(exe).name.lstrip('.').removesuffix('-wrapped')
        if infrastructure_name in INFRASTRUCTURE:
            continue
        if allowed_run and exe == str(allowed_run / 'runtime'):
            continue
        # A foreign game always blocks, including when paused. Background apps
        # may remain open only under the explicit policy, with every engine idle.
        game = (bool(re.fullmatch(r'[0-9a-fA-F]{15,16}', name)) or
                bool(re.fullmatch(r'[0-9a-fA-F]{15,16}', pathlib.Path(exe).name)) or
                '/steamapps/common/' in exe or name.lower().endswith('.exe'))
        idle_match = idle_clients and idle_clients.get(pid) == (process_identity(pid), exe, name)
        if idle_match and not game:
            if len(cols) < 9:
                raise ValueError('GPU activity table lacks engine utilization columns')
            activity = cols[3:9]  # SM, memory bandwidth, encoder, decoder, JPEG, OFA
            if any(v != '-' and not v.isdigit() for v in activity):
                raise ValueError('GPU activity table has an unknown utilization value')
            if all(v == '-' or int(v) == 0 for v in activity):
                continue
        blocked.append({'pid': pid, 'name': name, 'type': cols[2], 'sm_percent': cols[3], 'memory_percent': cols[4],
                        'engine_percent': dict(zip(('sm', 'memory_bandwidth', 'encoder', 'decoder', 'jpeg', 'ofa'), cols[3:9]))})
    return blocked

def process_identity(pid):
    try:
        data = (pathlib.Path('/proc') / str(pid) / 'stat').read_text().rsplit(')', 1)[1].split()
        return (int(data[1]), int(data[19]))
    except (OSError, ValueError, IndexError):
        return None

def descendants(parent):
    entries = {}
    for p in pathlib.Path('/proc').iterdir():
        if p.name.isdigit():
            identity = process_identity(int(p.name))
            if identity:
                entries[int(p.name)] = identity
    found = {parent}
    while True:
        more = {pid for pid, (owner, start) in entries.items() if owner in found} - found
        if not more:
            return {pid: entries[pid] for pid in found if pid in entries}
        found |= more

def stop_owned(process):
    """Stop only captured descendants, using pidfds to prevent PID reuse races."""
    handles = []
    try:
        for pid, identity in descendants(process.pid).items():
            try:
                fd = os.pidfd_open(pid)
                if process_identity(pid) != identity:
                    os.close(fd)
                    continue
                handles.append(fd)
            except ProcessLookupError:
                pass
        for fd in handles:
            try:
                signal.pidfd_send_signal(fd, signal.SIGTERM)
            except ProcessLookupError:
                pass
        deadline = time.monotonic() + 10
        pending = set(handles)
        while pending and time.monotonic() < deadline:
            poller = select.poll()
            for fd in pending:
                poller.register(fd, select.POLLIN)
            pending.difference_update((fd for fd, event in poller.poll(100)))
        for fd in pending:
            try:
                signal.pidfd_send_signal(fd, signal.SIGKILL)
            except ProcessLookupError:
                pass
        process.wait()
    finally:
        for fd in handles:
            os.close(fd)

def main(argv=None):
    p = argparse.ArgumentParser()
    p.add_argument('--allow-run', type=pathlib.Path)
    p.add_argument('--allow-idle-pid', action='append', type=int, default=[],
                   help='Allow this exact background process only while all GPU engines are idle')
    p.add_argument('--evidence', type=pathlib.Path, required=True)
    p.add_argument('command', nargs=argparse.REMAINDER)
    a = p.parse_args(argv)
    if not hasattr(os, 'pidfd_open') or not hasattr(signal, 'pidfd_send_signal'):
        p.error('GPU monitoring requires Linux pidfd support to stop only owned processes')
    command = a.command[1:] if a.command[:1] == ['--'] else a.command
    run = a.allow_run.resolve() if a.allow_run else None
    started = time.monotonic()
    observations = 0
    process = None
    try:
        idle_clients = {}
        for pid in a.allow_idle_pid:
            identity = process_identity(pid)
            if identity is None:
                raise ValueError('An allowed idle process no longer exists')
            proc = pathlib.Path('/proc') / str(pid)
            idle_clients[pid] = (identity, os.readlink(proc / 'exe'), (proc / 'comm').read_text().strip())
        blocked = clients(run, idle_clients=idle_clients)
        observations += 1
        if blocked:
            a.evidence.write_text(json.dumps({'allowed_idle_pids': a.allow_idle_pid, 'accepted': False, 'phase': 'preflight', 'other_clients': blocked}) + '\n')
            print('GPU guard: refused work because another application has a GPU context.', flush=True)
            sys.exit(75)
        if not command:
            a.evidence.write_text(json.dumps({'allowed_idle_pids': a.allow_idle_pid, 'accepted': True, 'observations': observations}) + '\n')
            sys.exit(0)
        process = subprocess.Popen(command, start_new_session=True)
        while process.poll() is None:
            time.sleep(3)
            blocked = clients(run, process.pid, idle_clients)
            observations += 1
            if blocked:
                stop_owned(process)
                a.evidence.write_text(json.dumps({'allowed_idle_pids': a.allow_idle_pid, 'accepted': False, 'phase': 'running', 'other_clients': blocked, 'observations': observations}) + '\n')
                print('GPU guard: stopped owned workload because another GPU application appeared.', flush=True)
                sys.exit(75)
        a.evidence.write_text(json.dumps({'allowed_idle_pids': a.allow_idle_pid, 'accepted': process.returncode == 0, 'exit_code': process.returncode, 'observations': observations, 'wall_seconds': time.monotonic() - started}) + '\n')
        sys.exit(process.returncode)
    except KeyboardInterrupt:
        if process is not None and process.poll() is None:
            stop_owned(process)
        a.evidence.write_text(json.dumps({'allowed_idle_pids': a.allow_idle_pid, 'accepted': False, 'phase': 'interrupted'}) + '\n')
        sys.exit(130)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        if process is not None and process.poll() is None:
            stop_owned(process)
        a.evidence.write_text(json.dumps({'allowed_idle_pids': a.allow_idle_pid, 'accepted': False, 'phase': 'guard_error', 'error': str(error)}) + '\n')
        print('GPU guard: GPU availability could not be verified; refused work.', flush=True)
        sys.exit(76)
if __name__ == '__main__':
    main()
