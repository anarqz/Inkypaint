#!/usr/bin/env python3
# scripts/export_pc_shader_pack.py write_shader_pack: the shaders.pack layout the PC runtime reads
# (dm/pc/vulkan/shader_pack.h); the C++ side is tested by dm/pc/aot/tests/shader_pack_test.cpp.
import importlib.util, struct, tempfile, unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
spec = importlib.util.spec_from_file_location('export_pc_shader_pack', REPO / 'scripts/export_pc_shader_pack.py')
assert spec is not None and spec.loader is not None
ex = importlib.util.module_from_spec(spec); spec.loader.exec_module(ex)


def spv(tag):
    return struct.pack('<6I', 0x07230203, 0x00010000, tag, 8, 0, tag ^ 0xff)


def read_pack(path):
    data = path.read_bytes()
    magic, (ver, count, index_off, index_sum, stamp_len) = data[:8], struct.unpack_from('<IIQQI', data, 8)
    stamp = data[36:36 + stamp_len]
    index = data[index_off:]
    assert len(index) == count * 32 and ex._fnv1a64(index) == index_sum
    out = {}
    for i in range(count):
        key, off, sl, rl, cl, _ = struct.unpack_from('<QQIIII', index, i * 32)
        out['%016x' % key] = (data[off:off + sl], data[off + sl:off + sl + rl], data[off + sl + rl:off + sl + rl + cl])
    return magic, ver, stamp, out


class ShaderPackTest(unittest.TestCase):
    def test_round_trip(self):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            (d / '.spv-version').write_text('2\n')
            (d / 'ffff000000000002.spv').write_bytes(spv(2))            # no res.json, no c1
            (d / '00000000000000a1.spv').write_bytes(spv(1))
            (d / '00000000000000a1.res.json').write_bytes(b'{"a":1}')
            (d / '00000000000000a1.c1').write_bytes(b'\x01\x02\x03')
            (d / 'NOTAKEY0000000001.spv').write_bytes(spv(9))
            (d / '00000000000000b1.spv').write_bytes(b'\x03\x02')       # damaged: skipped
            self.assertEqual(ex.write_shader_pack(d), 2)
            self.assertFalse((d / 'shaders.pack.tmp').exists())
            magic, ver, stamp, entries = read_pack(d / 'shaders.pack')
            self.assertEqual((magic, ver, stamp), (b'DMSPVPK1', 1, b'2'))
            self.assertEqual(list(entries), ['00000000000000a1', 'ffff000000000002'])   # sorted by key
            self.assertEqual(entries['00000000000000a1'], (spv(1), b'{"a":1}', b'\x01\x02\x03'))
            self.assertEqual(entries['ffff000000000002'], (spv(2), b'', b''))

    def test_no_version_file(self):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            (d / '0123456789abcdef.spv').write_bytes(spv(3))
            ex.write_shader_pack(d)
            self.assertEqual(read_pack(d / 'shaders.pack')[2], b'')


if __name__ == '__main__':
    unittest.main()
