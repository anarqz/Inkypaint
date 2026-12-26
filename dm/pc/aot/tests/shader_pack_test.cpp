// shaders.pack: write/read round trip, absent c1/res, refresh with new loose keys,
// corrupt header and stamp mismatch fall back to "no pack".
#include "shader_pack.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using namespace nvk;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK(" #c ") failed\n"; \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static void write_file(const fs::path &p, const std::string &bytes) {
    std::ofstream(p, std::ios::binary) << bytes;
}

static std::string spv_bytes(uint32_t tag) {
    const uint32_t w[6] = {0x07230203u, 0x00010000u, tag, 8u, 0u, tag ^ 0xffu};
    return std::string(reinterpret_cast<const char *>(w), sizeof w);
}

int main() {
    const fs::path dir = fs::temp_directory_path() / ("shader_pack_test_" + std::to_string(std::rand()) + "_" +
                                                      std::to_string(reinterpret_cast<uintptr_t>(&failures)));
    fs::remove_all(dir);
    fs::create_directories(dir);
    write_file(dir / ".spv-version", "2\n");
    const char *k1 = "00000000000000a1", *k2 = "ffffffff00000002", *k3 = "1234567890abcdef";
    write_file(dir / (std::string(k1) + ".spv"), spv_bytes(1));
    write_file(dir / (std::string(k1) + ".res.json"), "{\"a\":1}");
    write_file(dir / (std::string(k1) + ".c1"), std::string("\x01\x02\x03", 3));
    write_file(dir / (std::string(k2) + ".spv"), spv_bytes(2)); // no res, no c1
    write_file(dir / "not-a-key.spv", spv_bytes(9));

    ShaderPack pack;
    std::string why;
    CHECK(!pack.open(dir / kShaderPackName, "2", &why) && why.empty()); // absent

    auto r = build_shader_pack(dir);
    CHECK(r.error.empty() && r.written && r.entries == 2 && r.added_loose == 2);
    CHECK(!fs::exists(dir / "shaders.pack.tmp"));
    CHECK(pack.open(dir / kShaderPackName, shader_pack_dir_stamp(dir), &why));
    CHECK(pack.size() == 2);
    uint64_t key = 0;
    std::vector<uint32_t> spv;
    std::string res;
    std::vector<uint8_t> c1;
    CHECK(shader_pack_parse_key(k1, key));
    const auto *e = pack.find(key);
    CHECK(e && pack.read(*e, spv, res, c1));
    CHECK(spv.size() == 6 && spv[2] == 1 && res == "{\"a\":1}" && c1.size() == 3 && c1[2] == 3);
    CHECK(shader_pack_parse_key(k2, key));
    e = pack.find(key);
    CHECK(e && pack.read(*e, spv, res, c1) && spv[2] == 2 && res.empty() && c1.empty());
    CHECK(shader_pack_parse_key(k3, key) && !pack.find(key));
    CHECK(!shader_pack_parse_key("ABCDEF0123456789", key));

    // Nothing new: no rewrite.
    r = build_shader_pack(dir);
    CHECK(r.error.empty() && !r.written && r.entries == 2);
    // A shader translated after the pack: refresh merges it, keeping the old entries.
    write_file(dir / (std::string(k3) + ".spv"), spv_bytes(3));
    r = build_shader_pack(dir);
    CHECK(r.error.empty() && r.written && r.entries == 3 && r.added_loose == 1);
    pack.close();
    CHECK(pack.open(dir / kShaderPackName, "2", &why) && pack.size() == 3);
    CHECK(shader_pack_parse_key(k3, key) && (e = pack.find(key)) && pack.read(*e, spv, res, c1) && spv[2] == 3);
    // Old entries survive even when their loose files are gone.
    fs::remove(dir / (std::string(k1) + ".spv"));
    CHECK(shader_pack_parse_key(k1, key) && pack.find(key));
    pack.close();

    // Stamp mismatch (library re-exported with another version): ignored.
    CHECK(!pack.open(dir / kShaderPackName, "3", &why) && !why.empty());
    write_file(dir / ".spv-version", "3\n");
    r = build_shader_pack(dir); // rebuilt from loose files only
    CHECK(r.written && r.entries == 2);
    CHECK(pack.open(dir / kShaderPackName, "3", &why));
    pack.close();

    // Corrupt header, corrupt index: ignored with a reason.
    {
        std::fstream f(dir / kShaderPackName, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(0);
        f.write("XXXX", 4);
    }
    CHECK(!pack.open(dir / kShaderPackName, "3", &why) && why == "bad magic");
    r = build_shader_pack(dir); // a corrupt pack is replaced
    CHECK(r.written && r.entries == 2);
    {
        const auto size = fs::file_size(dir / kShaderPackName);
        std::fstream f(dir / kShaderPackName, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(static_cast<std::streamoff>(size - 20));
        f.write("\x7f", 1);
    }
    CHECK(!pack.open(dir / kShaderPackName, "3", &why) && why == "index checksum");
    // Truncated file.
    fs::resize_file(dir / kShaderPackName, 30);
    CHECK(!pack.open(dir / kShaderPackName, "3", &why) && !why.empty());

    fs::remove_all(dir);
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "shader pack: ok\n";
    return 0;
}
