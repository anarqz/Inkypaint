#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Check profile isolation, offline time windows, and symbols across map changes."""
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import profile_game as profile


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def test_runtime_identity_comes_from_binary_and_build_cache(self):
        source = self.root / 'old-build/scarletnx'
        source.parent.mkdir()
        (source.parent / 'CMakeCache.txt').write_text('CMAKE_HOME_DIRECTORY:INTERNAL=/other/checkout\n')
        snapshot = self.root / 'runtime'
        build = 'ScarletNX mega-optimization e47cfbf-dirty, committed 2026-11-13 (clang 21.1.8, Linux x86_64)'
        snapshot.write_bytes(b'\x7fELF\x00' + build.encode() + b'\x00')
        info = profile.runtime_metadata(source, snapshot)
        self.assertEqual(info['source'], str(source))
        self.assertEqual(info['build'], build)
        self.assertEqual(info['cmake_source_directory'], '/other/checkout')
        self.assertEqual(info['sha256'], profile.sha256_file(snapshot))

    def test_preflight_rejects_old_or_foreign_builds(self):
        info = {'cmake_source_directory': str(profile.ROOT),
                'build': 'ScarletNX branch e47cfbf-dirty, committed 2026-11-13 (clang, Linux)'}
        with self.assertRaisesRegex(ValueError, 'binary build is e47cfbf'):
            profile.validate_runtime(info, '2f1e4741042a50f1f4093a67e1da2c40c29e065d')
        info['build'] = None
        info['cmake_source_directory'] = '/another/checkout'
        with self.assertRaisesRegex(ValueError, 'CMake source is'):
            profile.validate_runtime(info, '2f1e4741')
        profile.validate_runtime(info, '2f1e4741', allow_stale=True)

    def test_automatic_build_selects_clang_and_cli_without_deploy(self):
        build, out = self.root / 'build', self.root / 'capture'
        out.mkdir()
        commands = []
        def run(command, **kwargs):
            commands.append(command)
            if '--build' in command:
                build.mkdir()
                (build / 'scarletnx').write_bytes(b'compiled')
            return type('Result', (), {'returncode': 0})()
        with patch.object(profile.shutil, 'which', side_effect=lambda name: '/tools/' + name), \
                patch.object(profile.subprocess, 'run', side_effect=run):
            self.assertEqual(profile.build_runtime(build, out, 3), build / 'scarletnx')
        self.assertIn('-DCMAKE_C_COMPILER=/tools/clang', commands[0])
        self.assertIn('-DCMAKE_CXX_COMPILER=/tools/clang++', commands[0])
        self.assertIn('-DSNX_BUILD_GUI=OFF', commands[0])
        self.assertIn('-DSNX_DEPLOY=OFF', commands[0])
        self.assertIn('-DSNX_GLSLANG=/tools/glslangValidator', commands[0])
        self.assertEqual(commands[1][-3:], ['scarletnx', '-j', '3'])

    def test_automatic_build_rejects_foreign_cache_before_configure(self):
        build = self.root / 'build'
        build.mkdir()
        (build / 'CMakeCache.txt').write_text('CMAKE_HOME_DIRECTORY:INTERNAL=/another/checkout\n')
        with patch.object(profile.subprocess, 'run') as run:
            with self.assertRaisesRegex(ValueError, 'choose a new --build-dir'):
                profile.build_runtime(build, self.root, 4)
            run.assert_not_called()

    def test_automatic_build_failure_reports_log_and_stops(self):
        def fail(command, stdout, **kwargs):
            stdout.write('a missing dependency\n')
            return type('Result', (), {'returncode': 1})()
        with patch.object(profile.shutil, 'which', side_effect=lambda name: '/tools/' + name), \
                patch.object(profile.subprocess, 'run', side_effect=fail) as run:
            with self.assertRaisesRegex(ValueError, 'missing dependency'):
                profile.build_runtime(self.root / 'build', self.root, 4)
            self.assertEqual(run.call_count, 1)

    def test_default_launch_builds_and_records_the_runtime_snapshot(self):
        game, build, out = self.root / 'game', self.root / 'build', self.root / 'capture'
        game.mkdir()
        build.mkdir()
        (game / 'game_code.so').write_bytes(b'fixture')
        runtime = build / 'scarletnx'
        runtime.write_text(f'#!{sys.executable}\nprint("frames=1 hash=abcd", flush=True)\n')
        runtime.chmod(0o755)
        original = runtime.read_bytes()
        def prepare(*args):
            # A driver invoked during preparation can deploy a different runtime. The selected snapshot must survive.
            runtime.write_text(f'#!{sys.executable}\nraise SystemExit(1)\n')
            return game / 'game_code.so', None
        with patch.object(profile, 'build_runtime', return_value=runtime) as make, \
                patch.object(profile, 'resolve_game', side_effect=prepare):
            self.assertEqual(profile.main([str(game), '--build-dir', str(build), '--build-jobs', '2',
                '--cpu', 'off', '--seconds', '1', '--cache-dir', str(self.root / 'cache'), '--out', str(out)]), 0)
        make.assert_called_once_with(build, out, 2)
        preflight = json.loads((out / 'preflight.json').read_text())
        manifest = json.loads((out / 'manifest.json').read_text())
        self.assertTrue(preflight['automatic_build'])
        self.assertEqual(manifest['runtime']['source'], str(runtime))
        self.assertEqual(manifest['runtime_sha256'], profile.sha256_file(out / 'runtime'))
        self.assertEqual(manifest['command'][0], str(out / 'runtime'))
        self.assertEqual((out / 'runtime').read_bytes(), original)

    def test_stage_does_not_write_original_save_or_settings(self):
        source = self.root / 'original'
        source.mkdir()
        module = source / 'game_code.so'
        module.write_bytes(b'game code')
        ini = source / 'game.ini'
        ini.write_text('[Game]\nsource=example\n')
        save = source / 'game_data/save'
        save.mkdir(parents=True)
        (save / 'save.dat').write_bytes(b'original')
        exefs = source / 'game_data/exefs'
        exefs.mkdir()
        (exefs / 'main').write_bytes(b'program')
        staged, name = profile.stage_game(module, self.root / 'capture')
        self.assertEqual(name, 'game')
        self.assertEqual((staged / module.name).read_bytes(), b'game code')
        (staged / 'game_data/save/save.dat').write_bytes(b'changed')
        (staged / 'game.ini').write_text('changed')
        self.assertEqual((save / 'save.dat').read_bytes(), b'original')
        self.assertEqual(ini.read_text(), '[Game]\nsource=example\n')
        self.assertFalse((staged / 'game_data/exefs').exists())

    def test_offline_window_uses_monotonic_origin_and_sample_weights(self):
        out = self.root
        profile.write_json(out / 'clock.json', {'start_ns': 1_000_000_000})
        profile.write_json(out / 'capture.json', {'exit_code': 0})
        (out / 'samples.bin').write_bytes(b''.join(profile.RECORD.pack(ns, pc, 7, weight) for ns, pc, weight in [
            (2_000_000_000, 0x100, 1), (3_000_000_000, 0x200, 3), (4_000_000_000, 0x300, 2)]))
        profile.write_json(out / 'symbols.json', {'map_times': [1_000_000_000], 'locations': {
            '0:200': {'module': '/missing/binary', 'function': 'hot', 'source': 'render.c:42', 'address': '0x200'}}})
        (out / 'sched.jsonl').write_text('\n'.join(json.dumps([ns, [[7, 'GPU', cpu, 0, 1]]]) for ns, cpu in [
            (2_000_000_000, 10), (3_000_000_000, 100), (4_000_000_000, 300)]))
        (out / 'console.log').write_text('frames=42 hash=abc\n')
        report = profile.analyze(out, 2, 3)
        self.assertEqual(report['sample_weight'], 3)
        self.assertEqual(report['hot_functions'][0]['function'], 'hot')
        self.assertEqual(report['frames'], ['42'])
        self.assertIn('render.c:42', (out / 'report.txt').read_text())
        self.assertEqual(profile.analyze(out, 2, 3, thread='GPU')['sample_weight'], 3)
        self.assertEqual(profile.analyze(out, 2, 3, thread='other')['sample_weight'], 0)

    def test_symbol_cache_handles_same_pc_in_multiple_snapshots(self):
        out = self.root
        binary = out / 'binary'
        binary.write_bytes(b'placeholder')
        maps = f'1000-2000 r-xp 00000000 00:00 1 {binary}\n'
        (out / 'maps.jsonl').write_text(json.dumps([100, maps]) + '\n' + json.dumps([300, maps]) + '\n')
        profile.write_json(out / 'clock.json', {'start_ns': 0})
        (out / 'samples.bin').write_bytes(profile.RECORD.pack(200, 0x1100, 7, 1) + profile.RECORD.pack(400, 0x1100, 7, 1))
        result = type('Result', (), {'returncode': 0, 'stdout': 'function\nfile.c:5\n'})()
        with patch.object(profile, 'elf_address', return_value=0x100), \
                patch.object(profile, 'tool', return_value='addr2line'), \
                patch.object(profile.subprocess, 'run', return_value=result):
            profile.symbolize(out, out)
        locations = json.loads((out / 'symbols.json').read_text())['locations']
        self.assertEqual(locations['0:1100']['function'], 'function')
        self.assertEqual(locations['1:1100']['function'], 'function')

    def test_elf_exec_and_pie_offsets(self):
        binary = self.root / 'elf'
        header = bytearray(64)
        header[:6] = b'\x7fELF\x02\x01'
        struct.pack_into('<Q', header, 32, 64)
        struct.pack_into('<HH', header, 54, 56, 1)
        binary.write_bytes(header + struct.pack('<IIQQQQQQ', 1, 5, 0x1000, 0x401000, 0, 0x100, 0x100, 0x1000))
        self.assertEqual(profile.elf_address(str(binary), 0x1042), 0x401042)
        with self.assertRaises(ValueError):
            profile.elf_address(str(binary), 0x2000)

    def test_partial_extraction_reuses_only_byte_identical_code(self):
        raw = self.root / 'raw/ExeFS'
        raw.mkdir(parents=True)
        (raw / 'main').write_bytes(b'main program')
        (raw / 'sdk').write_bytes(b'sdk program')
        root = self.root / 'recompiled'
        cached = root / 'game'
        original = cached / 'game_data/exefs'
        original.mkdir(parents=True)
        (original / 'main').write_bytes(b'main program')
        (original / 'sdk').write_bytes(b'sdk program')
        (original / 'main.npdm').write_bytes(b'metadata')
        (original / 'rtld').write_bytes(b'loader')
        module = cached / 'game_code.so'
        module.write_bytes(b'compiled')
        (cached / 'game.abi').write_text('17\n')
        out = self.root / 'capture'
        out.mkdir()
        with patch.object(profile, 'compiled_roots', return_value=[root]):
            self.assertEqual(profile.resolve_game(raw.parent, self.root / 'runtime', out), (module, raw.parent))
            (raw / 'sdk').write_bytes(b'wrong bytes')  # same size is not enough
            with self.assertRaisesRegex(ValueError, 'no main.npdm'):
                profile.resolve_game(raw.parent, self.root / 'runtime', out)

    def test_raw_preparation_uses_selected_runtime_and_exposes_errors(self):
        raw = self.root / 'raw/exefs'
        raw.mkdir(parents=True)
        (raw / 'main').write_bytes(b'program')
        (raw / 'main.npdm').write_bytes(b'metadata')
        out = self.root / 'capture'
        out.mkdir()
        runtime = self.root / 'runtime'
        def fail(command, stdout, stderr):
            self.assertIn('--runtime', command)
            self.assertEqual(command[command.index('--runtime') + 1], str(runtime))
            self.assertIn('--tmpfs', command)
            stdout.write('specific loader failure\n')
            return type('Result', (), {'returncode': 1})()
        with patch.object(profile, 'compiled_roots', return_value=[]), \
                patch.object(profile.subprocess, 'run', side_effect=fail):
            with self.assertRaisesRegex(ValueError, 'specific loader failure'):
                profile.resolve_game(raw.parent, runtime, out)

    def test_incomplete_romfs_recovery_checks_finished_files(self):
        raw = self.root / 'raw/romfs'
        raw.mkdir(parents=True)
        (raw / 'asset').write_bytes(b'original')
        (raw / 'unfinished.partial').write_bytes(b'interrupted')
        cached = self.root / 'compiled/game_data/romfs'
        cached.mkdir(parents=True)
        (cached / 'asset').write_bytes(b'original')
        (cached / 'missing').write_bytes(b'recovered')
        module = cached.parent.parent / 'game_code.so'
        result = profile.raw_asset_source(raw.parent, module)
        self.assertEqual(result, str(cached.parent) + '/.')
        self.assertEqual((raw / 'unfinished.partial').read_bytes(), b'interrupted')
        (raw / 'asset').write_bytes(b'modified')
        with self.assertRaisesRegex(ValueError, 'differs.*asset'):
            profile.raw_asset_source(raw.parent, module)

    def test_cli_capture_and_timeout_preserve_diagnostics(self):
        game = self.root / 'game'
        game.mkdir()
        (game / 'game_code.so').write_bytes(b'fixture')
        runtime = self.root / 'fake-runtime'
        runtime.write_text(f'#!{sys.executable}\nprint("frames=12 hash=abcd", flush=True)\n')
        runtime.chmod(0o755)
        out = self.root / 'capture'
        options = [str(game), '--runtime', str(runtime), '--cpu', 'off', '--gpu-profile', '0',
                   '--buffer-stats', '0', '--seconds', '1', '--cache-dir', str(self.root / 'cache'), '--out', str(out)]
        self.assertEqual(profile.main(options), 0)
        self.assertEqual(json.loads((out / 'report.json').read_text())['frames'], ['12'])
        manifest = json.loads((out / 'manifest.json').read_text())
        self.assertNotIn('--headless', manifest['command'])
        self.assertFalse(manifest['headless'])
        self.assertEqual(manifest['settings']['save_layout'], 'game')
        runtime.write_text(f'#!{sys.executable}\nimport time\ntime.sleep(10)\n')
        out = self.root / 'timeout'
        options[-1] = str(out)
        self.assertEqual(profile.main(options + ['--timeout', '.1']), 1)
        self.assertTrue(json.loads((out / 'capture.json').read_text())['timeout'])
        self.assertTrue((out / 'report.txt').exists())

    def test_windowed_unlimited_and_headless_timed_defaults(self):
        game = self.root / 'game'
        game.mkdir()
        (game / 'game_code.so').write_bytes(b'fixture')
        runtime = self.root / 'fake-runtime'
        runtime.write_text(f'#!{sys.executable}\nprint("frames=1 hash=abcd", flush=True)\n')
        runtime.chmod(0o755)
        base = [str(game), '--runtime', str(runtime), '--cpu', 'off', '--cache-dir', str(self.root / 'cache')]
        for mode, extra, seconds, timeout in [('windowed', ['--renderdoc'], '0', None),
                                              ('headless', ['--headless'], '60', 210)]:
            out = self.root / mode
            with patch.object(profile, 'ensure_renderdoc'), \
                    patch.object(profile, 'run_capture', wraps=profile.run_capture) as capture:
                self.assertEqual(profile.main(base + extra + ['--out', str(out)]), 0)
                self.assertEqual(capture.call_args.args[3], timeout)
            manifest = json.loads((out / 'manifest.json').read_text())
            self.assertEqual(manifest['settings']['seconds'], seconds)
            self.assertEqual('--headless' in manifest['command'], mode == 'headless')
            self.assertNotIn('--seconds=0', manifest['command'])
            self.assertEqual(any(s.startswith('--seconds=') for s in manifest['command']), mode == 'headless')
            if mode == 'windowed':
                self.assertEqual(manifest['settings']['renderdoc'], str(out / 'renderdoc/frame'))
                self.assertEqual(manifest['environment']['ENABLE_VULKAN_RENDERDOC_CAPTURE'], '1')
                self.assertEqual(manifest['environment']['RENDERDOC_DEBUG_LOG_FILE'],
                                 str(out / 'renderdoc/renderdoc.log'))

    def test_vram_budget_and_ram_limit_reach_the_runtime(self):
        game = self.root / 'game'
        game.mkdir()
        (game / 'game_code.so').write_bytes(b'fixture')
        runtime = self.root / 'fake-runtime'
        runtime.write_text(f'#!{sys.executable}\nprint("frames=1 hash=abcd", flush=True)\n')
        runtime.chmod(0o755)
        # a stand-in for systemd-run --scope: it execs the command after --, as the real one does after the scope
        tools = self.root / 'bin'
        tools.mkdir()
        (tools / 'systemd-run').write_text(f'#!{sys.executable}\nimport os, sys\n'
                                           'a = sys.argv[sys.argv.index("--") + 1:]\nos.execvp(a[0], a)\n')
        (tools / 'systemd-run').chmod(0o755)
        out = self.root / 'limited'
        options = [str(game), '--runtime', str(runtime), '--cpu', 'off', '--headless', '--seconds', '1',
                   '--cache-dir', str(self.root / 'cache'), '--out', str(out), '--vram-budget', '6144',
                   '--ram-limit', '24000']
        with patch.dict(os.environ, {'PATH': f'{tools}{os.pathsep}{os.environ["PATH"]}'}):
            self.assertEqual(profile.main(options), 0)
        manifest = json.loads((out / 'manifest.json').read_text())
        self.assertEqual(manifest['settings']['vk_budget_mb'], '6144')
        self.assertIn('--vk_budget_mb=6144', manifest['command'])
        self.assertEqual(manifest['command'][:4], ['systemd-run', '--user', '--scope', '--quiet'])
        self.assertIn(f'MemoryMax={24000 * 1024 * 1024}', manifest['command'])
        self.assertEqual(manifest['constraints'], {'vram_budget_mb': 6144, 'ram_limit_mb': 24000})
        self.assertIn('memory_max', json.loads((out / 'capture.json').read_text()))
        for bad in (['--vram-budget', '0'], ['--ram-limit', '-1']):
            with self.assertRaises(SystemExit):
                profile.main(options[:-4] + bad)

    def test_renderdoc_missing_dependency_is_actionable(self):
        failed = type('Result', (), {'returncode': 1, 'stderr': 'OSError: librenderdoc.so: missing'})()
        with patch.object(profile.subprocess, 'run', return_value=failed):
            with self.assertRaisesRegex(ValueError, 'librenderdoc.so.*cannot be loaded') as raised:
                profile.ensure_renderdoc()
        self.assertIn('nix develop', str(raised.exception))
        self.assertIn('LD_LIBRARY_PATH', str(raised.exception))

    def test_cache_reuse_and_explicit_cold_run(self):
        game = self.root / 'game'
        game.mkdir()
        module = game / 'game_code.so'
        module.write_bytes(b'cache fixture')
        runtime = self.root / 'fake-runtime'
        runtime.write_text(f'#!{sys.executable}\n' + '''import pathlib, sys
game = pathlib.Path(next(x[7:] for x in sys.argv if x.startswith('--game=')))
cache = game / 'shader_cache'
print('warm=' + str((cache / 'native.bin').exists()), flush=True)
cache.mkdir(exist_ok=True)
(cache / 'native.bin').write_bytes(b'pipeline cache')
print('frames=1 hash=abcd', flush=True)
''')
        runtime.chmod(0o755)
        args = [str(game), '--runtime', str(runtime), '--cpu', 'off', '--headless', '--seconds', '1',
                '--cache-dir', str(self.root / 'persistent'), '--background-pipelines', 'off']
        reports = []
        for name, extra in [('first', []), ('second', []), ('cold', ['--cold-cache']),
                            ('imported', ['--cache-from', str(self.root / 'first')])]:
            out = self.root / name
            registry = self.root / 'persistent' / profile.sha256_file(module) / 'latest.json'
            before_cold = registry.read_bytes() if name == 'cold' else None
            self.assertEqual(profile.main(args + extra + ['--out', str(out)]), 0)
            if name == 'cold':
                self.assertEqual(registry.read_bytes(), before_cold)
            reports.append(json.loads((out / 'manifest.json').read_text()))
        first, second, cold, imported = reports
        self.assertIn('warm=False', (self.root / 'first/console.log').read_text())
        self.assertIn('warm=True', (self.root / 'second/console.log').read_text())
        self.assertIn('warm=False', (self.root / 'cold/console.log').read_text())
        self.assertEqual(first['cache']['driver_cache'], second['cache']['driver_cache'])
        self.assertNotEqual(first['cache']['driver_cache'], cold['cache']['driver_cache'])
        self.assertEqual(second['cache']['seed'], str(self.root / 'first/game/game/shader_cache'))
        self.assertEqual(second['settings']['pipeline_warm'], '0')
        self.assertEqual(second['settings']['pipeline_optimize'], '0')
        self.assertEqual(imported['cache']['seed'], str(self.root / 'first/game/game/shader_cache'))
        self.assertEqual((self.root / 'first/game/game/shader_cache/native.bin').read_bytes(), b'pipeline cache')
        registry = Path(imported['cache']['shared']) / 'latest.json'
        before = registry.read_bytes()
        runtime.write_text(f'#!{sys.executable}\nraise SystemExit(3)\n')
        self.assertEqual(profile.main(args + ['--out', str(self.root / 'failed')]), 1)
        self.assertEqual(registry.read_bytes(), before)

    def test_old_completed_capture_bootstraps_cache_but_failed_one_does_not(self):
        module = self.root / 'game_code.so'
        module.write_bytes(b'code')
        profiles = self.root / 'profiles'
        capture = profiles / 'old'
        cache = capture / 'game/game/shader_cache'
        cache.mkdir(parents=True)
        (cache / 'native.bin').write_bytes(b'cache')
        profile.write_json(capture / 'manifest.json', {'game_module': str(module)})
        profile.write_json(capture / 'capture.json', {'exit_code': 0})
        key = profile.sha256_file(module)
        self.assertEqual(profile.reusable_cache(module, key, self.root / 'shared', profiles), cache)
        profile.write_json(capture / 'capture.json', {'exit_code': 1})
        self.assertIsNone(profile.reusable_cache(module, key, self.root / 'shared', profiles))
        profile.publish_cache(self.root / 'shared', key, cache.parent)
        index = json.loads((self.root / 'shared/latest.json').read_text())
        index['game_module_sha256'] = 'different'
        profile.write_json(self.root / 'shared/latest.json', index)
        self.assertIsNone(profile.reusable_cache(module, key, self.root / 'shared', profiles))

    def test_base_save_replaces_existing_save_and_keeps_original(self):
        source = self.root / 'original'
        source.mkdir()
        module = source / 'game_code.so'
        module.write_bytes(b'code')
        previous = source / 'game_data/save/user.old'
        previous.mkdir(parents=True)
        (previous / 'old.dat').write_bytes(b'old')
        base = self.root / 'base.dat'
        base.write_bytes(b'base save')
        game, _ = profile.stage_game(module, self.root / 'capture', base)
        saves = game / 'game_data/save'
        self.assertFalse((saves / 'user.old').exists())
        self.assertEqual((saves / 'user/save.dat').read_bytes(), b'base save')
        (saves / 'user/save.dat').write_bytes(b'game progress')
        self.assertEqual(base.read_bytes(), b'base save')
        self.assertEqual((previous / 'old.dat').read_bytes(), b'old')

    def test_base_save_account_directory_and_full_tree(self):
        account = self.root / 'account'
        account.mkdir()
        (account / 'progress').write_bytes(b'progress')
        profile.copy_base_save(account, self.root / 'leaf-import')
        self.assertEqual((self.root / 'leaf-import/user/progress').read_bytes(), b'progress')
        tree = self.root / 'save'
        user = tree / ('user.' + 'a' * 32)
        user.mkdir(parents=True)
        (user / 'save.dat').write_bytes(b'full tree')
        profile.copy_base_save(tree, self.root / 'tree-import')
        self.assertEqual((self.root / 'tree-import' / user.name / 'save.dat').read_bytes(), b'full tree')


if __name__ == '__main__':
    unittest.main()
