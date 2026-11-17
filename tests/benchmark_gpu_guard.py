# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Exercise guard ownership and refusal using simulated NVIDIA process reports."""
import os, pathlib, subprocess, sys, tempfile, time, json
python = sys.executable
guard = pathlib.Path(__file__).resolve().parents[1] / 'tools/benchmark_gpu_guard.py'
import importlib.util
from types import SimpleNamespace
from unittest.mock import patch
spec = importlib.util.spec_from_file_location('benchmark_gpu_guard', guard)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
row = '# gpu pid type sm mem enc dec jpg ofa fb ccpm command\n0 4242 G 29 3 - - - - 92 0 private\n'
for name, exe, expected in [('.obs-wrapped', '/nix/store/example/.obs-wrapped', True),
                            ('.Hyprland-wrapp', '/nix/store/example/.Hyprland-wrapped', False)]:
    with patch('subprocess.run', return_value=SimpleNamespace(stdout=row)), \
         patch('pathlib.Path.read_text', return_value=name), patch('os.readlink', return_value=exe):
        assert bool(module.clients()) == expected
with patch('subprocess.run', return_value=SimpleNamespace(stdout=row)), \
     patch('pathlib.Path.read_text', return_value='runtime'), patch('os.readlink', return_value='/tmp/owned/runtime'):
    assert module.clients(pathlib.Path('/tmp/owned')) == []
    assert module.clients(pathlib.Path('/tmp/other'))

# The opt-in idle policy never exempts foreign games or active media engines.
idle = '# gpu pid type sm mem enc dec jpg ofa command\n0 4242 G - - - - - - private\n'
for name, exe, report, expected in [
    ('Telegram', '/usr/bin/Telegram', idle, False),
    ('0100C2500FC2000', '/tmp/0100C2500FC20000', idle, True),
    ('eurotrucks2', '/home/test/steamapps/common/ETS/bin/eurotrucks2', idle, True),
    ('game.exe', '/usr/bin/wine', idle, True),
    ('browser', '/usr/bin/browser', idle.replace('G - - - - - -', 'G - - - 2 - -'), True),
    ('browser', '/usr/bin/browser', idle.replace('G - - - - - -', 'G 1 - - - - -'), True),
]:
    with patch('subprocess.run', return_value=SimpleNamespace(stdout=report)), \
         patch('pathlib.Path.read_text', return_value=name), patch('os.readlink', return_value=exe), \
         patch.object(module, 'process_identity', return_value=(1, 42)):
        assert bool(module.clients(idle_clients={4242: ((1, 42), exe, name)})) == expected
        assert module.clients(), 'strict policy must continue to block idle apps'

# A reused PID or a new process with the same executable is not the selected client.
with patch('subprocess.run', return_value=SimpleNamespace(stdout=idle)), \
     patch('pathlib.Path.read_text', return_value='browser'), patch('os.readlink', return_value='/usr/bin/browser'), \
     patch.object(module, 'process_identity', return_value=(1, 43)):
    assert module.clients(idle_clients={4242: ((1, 42), '/usr/bin/browser', 'browser')})
    assert module.clients(idle_clients={4243: ((1, 43), '/usr/bin/browser', 'browser')})

with tempfile.TemporaryDirectory(prefix='inkypaint-guard-test-') as td:
    d = pathlib.Path(td)
    other = subprocess.Popen([python, '-c', 'import time;time.sleep(60)'])
    try:
        fake = d / 'nvidia-smi'
        fake.write_text('#!' + python + '\n' + "import os,pathlib\np=pathlib.Path(os.environ['GUARD_COUNTER']);n=int(p.read_text())+1;p.write_text(str(n))\nif os.environ.get('GUARD_UNSUPPORTED')=='1':print('unsupported');raise SystemExit(0)\nprint('# gpu pid type sm mem enc dec jpg ofa fb ccpm command')\nown=os.environ.get('GUARD_OWN_FILE')\nif own and pathlib.Path(own).exists():print('0',pathlib.Path(own).read_text(),('G - - - - - - 92 0 private' if os.environ.get('GUARD_IDLE') else 'G 29 3 - - - - 92 0 private'))\nelif n>1 or os.environ.get('GUARD_BLOCK')=='1':print('0',os.environ['GUARD_OTHER_PID'],('G - - - - - - 92 0 private' if os.environ.get('GUARD_IDLE') else 'G 29 3 - - - - 92 0 private'))\n")
        fake.chmod(493)
        counter = d / 'counter'
        counter.write_text('0')
        pidfile = d / 'child-pid'
        evidence = d / 'evidence.json'
        env = dict(os.environ, PATH=str(d) + ':' + os.environ['PATH'], GUARD_COUNTER=str(counter), GUARD_OTHER_PID=str(other.pid))
        code = 'import subprocess,sys,pathlib,time;p=subprocess.Popen([sys.executable,"-c","import signal,time;signal.signal(signal.SIGTERM,signal.SIG_IGN);time.sleep(60)"]);pathlib.Path(sys.argv[1]).write_text(str(p.pid));time.sleep(60)'
        result = subprocess.run([python, str(guard), '--evidence', str(evidence), '--', python, '-c', code, str(pidfile)], env=env, capture_output=True, text=True, timeout=25)
        assert result.returncode == 75, (result.returncode, result.stdout, result.stderr)
        assert other.poll() is None, 'guard killed unrelated simulated GPU client'
        child = int(pidfile.read_text())
        stat = pathlib.Path(f'/proc/{child}/stat')
        assert not stat.exists() or stat.read_text().rsplit(')', 1)[1].split()[0] == 'Z', 'owned descendant survived'
        assert json.loads(evidence.read_text())['phase'] == 'running'
        env['GUARD_BLOCK'] = '1'
        marker = d / 'must-not-exist'
        result = subprocess.run([python, str(guard), '--evidence', str(evidence), '--', python, '-c', 'import pathlib,sys;pathlib.Path(sys.argv[1]).touch()', str(marker)], env=env, capture_output=True, text=True, timeout=10)
        assert result.returncode == 75 and (not marker.exists())
        assert json.loads(evidence.read_text())['phase'] == 'preflight'
        env['GUARD_UNSUPPORTED'] = '1'
        result = subprocess.run([python, str(guard), '--evidence', str(evidence), '--', python, '-c', 'import pathlib,sys;pathlib.Path(sys.argv[1]).touch()', str(marker)], env=env, capture_output=True, text=True, timeout=10)
        assert result.returncode == 76 and (not marker.exists())
        env.pop('GUARD_UNSUPPORTED', None)
        env.pop('GUARD_BLOCK', None)
        counter.write_text('0')
        own_pid = d / 'own-client-pid'
        env['GUARD_OWN_FILE'] = str(own_pid)
        own_code = 'import subprocess,sys,pathlib;p=subprocess.Popen([sys.executable,"-c","import time;time.sleep(4)"]);pathlib.Path(sys.argv[1]).write_text(str(p.pid));p.wait()'
        result = subprocess.run([python, str(guard), '--evidence', str(evidence), '--', python, '-c', own_code, str(own_pid)], env=env, capture_output=True, text=True, timeout=15)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert json.loads(evidence.read_text())['accepted']
        env.pop('GUARD_OWN_FILE', None)
        env.update(GUARD_IDLE='1', GUARD_BLOCK='1')
        result = subprocess.run([python, str(guard), '--allow-idle-pid', str(other.pid), '--evidence', str(evidence), '--', python, '-c', 'pass'], env=env, capture_output=True, text=True, timeout=10)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert json.loads(evidence.read_text())['allowed_idle_pids'] == [other.pid]
        result = subprocess.run([python, str(guard), '--evidence', str(evidence), '--', python, '-c', 'pass'], env=env, capture_output=True, text=True, timeout=10)
        assert result.returncode == 75
        print('GPU guard lifecycle checks passed: busy preflight refuses launch; mid-run client stops owned descendants; foreign client stays alive.')
    finally:
        other.terminate()
        other.wait()
