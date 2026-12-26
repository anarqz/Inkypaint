"""scripts/prepare_pc_title.py with a damaged NSP: when nx_extract stops on files that fail the NCA's hash check, the script prints a "damaged" progress event with
the count and the files (the launcher asks whether to continue from it) and exits 3; --allow-damaged reaches nx_extract, and the files it wrote as read are listed in
extract/damaged-files.txt until a clean extraction removes the list. A truncated container (the same exit code, other text) is not offered as damage. nx_extract is
a stand-in script; no game files needed."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
SCRIPT = REPO / 'scripts/prepare_pc_title.py'

FAKE = r'''#!/usr/bin/env python3
import json, os, sys
with open(os.environ["FAKE_ARGV"], "a") as f: f.write(json.dumps(sys.argv[1:]) + "\n")
mode = os.environ["FAKE_MODE"]
if mode == "truncated":
    print("[RED] the NSP is damaged: truncated PFS0 header"); sys.exit(3)
if mode == "clean": sys.exit(0)
files = [f"/Model/Fld_{i:03}.bfres.zs" for i in range(250)]
for p in files: print(f"[RED] hash check failed: {p}")
if "--allow-damaged" in sys.argv:
    print(f"[RED] the NSP is damaged: {len(files)} files written as read (--allow-damaged)"); sys.exit(0)
print(f"[RED] the NSP is damaged: {len(files)} files fail the NCA's hash check (an incomplete copy or a broken download); copy or download it again, or pass --allow-damaged to write them as read")
sys.exit(3)
'''


@unittest.skipIf(sys.platform == 'win32' or not all(shutil.which(t) for t in ('clang++', 'cmake', 'ninja')), 'needs a toolchain on PATH (the script checks it first)')
class Damaged(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp)
        self.fake = self.tmp / 'nx_extract'
        self.fake.write_text(FAKE)
        self.fake.chmod(0o755)
        for n in ('base.nsp', 'update.nsp', 'prod.keys'):
            (self.tmp / n).write_bytes(b'x')
        self.argv = self.tmp / 'argv.jsonl'
        self.work = self.tmp / 'work'

    def run_prepare(self, mode, *extra):
        env = dict(os.environ, FAKE_MODE=mode, FAKE_ARGV=str(self.argv))
        r = subprocess.run([sys.executable, str(SCRIPT), '--work-dir', str(self.work), '--base', str(self.tmp / 'base.nsp'),
                            '--update', str(self.tmp / 'update.nsp'), '--keys', str(self.tmp / 'prod.keys'), '--nx-extract', str(self.fake),
                            '--progress', 'json', *extra], env=env, capture_output=True, text=True, timeout=120)
        events = [json.loads(l) for l in r.stdout.splitlines() if l.startswith('{')]
        return r.returncode, events

    def last_argv(self):
        return json.loads(self.argv.read_text().splitlines()[-1])

    def test_damaged_event_then_allow_then_clean(self):
        rc, events = self.run_prepare('damaged')
        self.assertEqual(rc, 3)
        dmg = [e for e in events if e['ev'] == 'damaged']
        self.assertEqual(len(dmg), 1)
        self.assertEqual(dmg[0]['count'], 250)
        self.assertEqual(len(dmg[0]['files']), 200)
        self.assertEqual(dmg[0]['files'][0], '/Model/Fld_000.bfres.zs')
        self.assertNotIn('--allow-damaged', self.last_argv())
        record = self.work / 'extract' / 'damaged-files.txt'
        self.assertFalse(record.exists())

        rc, events = self.run_prepare('damaged', '--allow-damaged')
        self.assertIn('--allow-damaged', self.last_argv())
        self.assertFalse([e for e in events if e['ev'] == 'damaged'])
        self.assertEqual(len(record.read_text().splitlines()), 250)   # the run stops later on the stand-in's missing ExeFS, after the list is written

        self.run_prepare('clean')
        self.assertFalse(record.exists())

    def test_truncated_container_is_not_offered(self):
        rc, events = self.run_prepare('truncated')
        self.assertNotEqual(rc, 0)
        self.assertFalse([e for e in events if e['ev'] == 'damaged'])
        self.assertTrue([e for e in events if e['ev'] == 'error'])


if __name__ == '__main__':
    unittest.main()
