#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Read actual native ELF counter objects from a directly launched child under ASLR."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('branch_counts', root / 'tools/branch_counts.py')
branch_counts = importlib.util.module_from_spec(spec)
spec.loader.exec_module(branch_counts)
with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    source = work / 'fixture.c'
    library = work / 'fixture.so'
    source.write_text('''
#include <stdint.h>
__attribute__((used,visibility("hidden"))) uint64_t snx_bp_v1_1000_b4000000[2];
__attribute__((used,visibility("hidden"))) uint64_t snx_bp_v1_2000_54000000[2];
const char snx_branch_profile_identity[] = "123456789abcdef0-17-7-1-0123456789abcdef-21.1.8";
void probe(int taken) {
    __atomic_fetch_add(&snx_bp_v1_1000_b4000000[taken ? 0 : 1], 1, __ATOMIC_RELAXED);
}
''')
    subprocess.run([sys.argv[1], '-O2', '-shared', '-fPIC', str(source), '-o', str(library)], check=True)
    child_code = '''
import ctypes, sys
library = ctypes.CDLL(sys.argv[1])
print('ready', flush=True)
for line in sys.stdin:
    taken, fall = map(int, line.split())
    for _ in range(taken): library.probe(1)
    for _ in range(fall): library.probe(0)
    print('done', flush=True)
'''
    process = subprocess.Popen([sys.executable, '-c', child_code, str(library)],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    try:
        assert process.stdout.readline().strip() == 'ready'
        output = work / 'profile.txt'
        capture = branch_counts.Capture(library, output, start_seconds=1, module_sha256='fixture')
        capture.poll(process.pid, 0)
        assert capture.first is None
        capture.poll(process.pid, 1)
        assert capture.first == [(0, 0), (0, 0)], (capture.first, capture.sites, capture.last_error)
        process.stdin.write('3 2\n'); process.stdin.flush()
        assert process.stdout.readline().strip() == 'done'
        capture.poll(process.pid, 6)
        capture.finish()
        assert '1000 b4000000 3 2\n' in output.read_text()
        assert '2000 54000000' not in output.read_text()
        process.stdin.write('7 0\n'); process.stdin.flush()
        assert process.stdout.readline().strip() == 'done'
        capture.poll(process.pid, 11)
        assert '1000 b4000000 10 2\n' in output.read_text()
        assert capture.samples == 2 and capture.reached == 1
    finally:
        process.stdin.close()
        assert process.wait(timeout=10) == 0
    bad = work / 'bad.so'
    bad.write_bytes(b'not an ELF module' + bytes(100))
    try:
        branch_counts.symbols(bad)
    except ValueError:
        pass
    else:
        raise AssertionError('bad ELF was accepted')
    # Exercise the public profiling CLI too: it must wire collection into its direct child's lifetime,
    # keep the profile and mark the resulting timing report as instrumented.
    import json
    import shutil
    game = work / 'game'
    game.mkdir()
    shutil.copy2(library, game / 'game_code.so')
    runtime = work / 'fixture-runtime'
    runtime.write_text('#!' + sys.executable + '\n' + '''
import ctypes, pathlib, sys, time
folder = pathlib.Path(next(arg.split('=', 1)[1] for arg in sys.argv if arg.startswith('--game=')))
library = ctypes.CDLL(str(folder / (folder.name + '_code.so')))
start = time.monotonic()
while time.monotonic() - start < 6.5:
    library.probe(1)
    library.probe(0)
    time.sleep(.01)
print('frames=12 hash=abcd', flush=True)
''')
    runtime.chmod(0o755)
    capture_out = work / 'cli-capture'
    subprocess.run([sys.executable, str(root / 'tools/profile_game.py'), str(game),
                    '--runtime', str(runtime), '--headless', '--cpu', 'off', '--gpu-profile', '0',
                    '--buffer-stats', '0', '--seconds', '7', '--timeout', '15',
                    '--branch-counts', '--branch-counts-start', '.1',
                    '--cache-dir', str(work / 'cache'), '--out', str(capture_out)],
                   check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    metadata = json.loads((capture_out / 'branch-profile.json').read_text())
    assert metadata['reached_sites'] == 1 and metadata['branch_executions'] > 0
    identity = '123456789abcdef0-17-7-1-0123456789abcdef-21.1.8'
    assert metadata['identity'] == identity
    merged = work / 'branch-profiles' / f'{identity}.txt'
    subprocess.run([sys.executable, str(root / 'tools/merge_branch_profiles.py'),
                    '--data-dir', str(work), str(output), str(capture_out / 'branch-profile.txt')],
                   check=True, stdout=subprocess.PIPE)
    assert merged.read_text().startswith(f'# snx-branch-profile-v1 {identity}\n1000 b4000000 ')
    assert json.loads((capture_out / 'manifest.json').read_text())['branch_counts']['enabled']
    assert any('branch counters' in message for message in
               json.loads((capture_out / 'report.json').read_text())['quality'])
print('native ELF ASLR counter collection passed')
