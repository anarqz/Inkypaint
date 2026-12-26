// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "game_status.h"
#include "png_writer.h"
#include "touch_input.h"

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
}

int main() {
    using namespace pc_aot;

    // 1. Pointer scaling onto the 1280x720 touch screen, clamped.
    int32_t x = -1, y = -1;
    pointer_to_touch(0.0f, 0.0f, x, y);
    assert(x == 0 && y == 0);
    pointer_to_touch(0.5f, 0.5f, x, y);
    assert(x == 640 && y == 360);
    pointer_to_touch(1.0f, 1.0f, x, y);
    assert(x == 1279 && y == 719);
    pointer_to_touch(-3.0f, 7.0f, x, y);
    assert(x == 0 && y == 719);

    // 2. One mouse finger: Start, held, End at the last place, then nothing.
    MouseTouch t;
    TouchSnapshot h[MouseTouch::kHistory];
    t.step(100, false, 0, 0.5f, 0.5f);
    assert(t.history(h, 16) == 1 && h[0].count == 0 && h[0].sampling == 100);
    t.step(101, true, 1, 0.25f, 0.5f);
    t.step(101, true, 1, 0.9f, 0.9f); // same sample: no change, Start stays
    assert(t.history(h, 1) == 1 && h[0].count == 1 && h[0].touch.attributes == kTouchStart);
    assert(h[0].touch.x == 320 && h[0].touch.y == 360 && h[0].touch.diameter_x == kTouchDiameter);
    t.step(102, true, 1, 0.75f, 0.25f);
    assert(t.history(h, 16) == 3 && h[0].touch.attributes == 0 && h[0].touch.x == 960 && h[0].touch.y == 180);
    assert(h[1].sampling == 101 && h[1].touch.attributes == kTouchStart && h[2].count == 0);
    t.step(103, false, 1, 0.1f, 0.1f);
    t.history(h, 1);
    assert(h[0].count == 1 && h[0].touch.attributes == kTouchEnd && h[0].touch.x == 960);
    t.step(104, false, 1, 0.1f, 0.1f);
    t.history(h, 1);
    assert(h[0].count == 0);
    // a release and a new press between two samples is a new finger (Start again)
    t.step(105, true, 2, 0.5f, 0.5f);
    t.step(106, true, 3, 0.5f, 0.5f);
    t.history(h, 1);
    assert(h[0].count == 1 && h[0].touch.attributes == kTouchStart);
    for (int64_t s = 107; s < 140; ++s) t.step(s, true, 3, 0.5f, 0.5f);
    assert(t.history(h, 64) == MouseTouch::kHistory && h[0].sampling == 139 && h[15].sampling == 124);

    // 3. Presence JSON, as presencescene.cpp parseStatus reads it.
    GamePresence p;
    p.scene = "Vss_\"Hi\\a\x01gari";
    p.content = 0;
    p.rule = 2;
    p.mode = 1;
    p.stage_id = 14;
    const std::string json = game_presence_json(0x0100C2500FC20000ull, 4242, 1700000000123ull, p);
    assert(json == "{\"version\":1,\"title\":\"0100C2500FC20000\",\"pid\":4242,\"updated_ms\":1700000000123,"
                   "\"scene\":\"Vss_\\\"Hi\\\\agari\",\"content\":0,\"rule\":2,\"mode\":1,\"stage_id\":14}\n");
    GamePresence unknown;
    assert(game_presence_json(1, 1, 1, unknown).find("\"scene\":\"\",\"content\":-1,\"rule\":-1,\"mode\":-1,\"stage_id\":-1}") !=
           std::string::npos);

    // 4. Team colour bytes.
    const float rgba[4] = {1.0f, 0.5f, -1.0f, 1.0f};
    assert(team_rgb(rgba) == 0xff8000u);

    // 5. PNG: signature, IHDR, CRC of IEND, stored-deflate IDAT holding the filtered rows.
    std::vector<uint8_t> img(3 * 2 * 4);
    for (size_t i = 0; i < img.size(); ++i) img[i] = uint8_t(i * 7);
    const auto png = encode_png_rgba(img.data(), 3, 2);
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    assert(png.size() > 57 && std::memcmp(png.data(), sig, 8) == 0);
    assert(be32(&png[8]) == 13 && std::memcmp(&png[12], "IHDR", 4) == 0);
    assert(be32(&png[16]) == 3 && be32(&png[20]) == 2 && png[24] == 8 && png[25] == 6);
    assert(be32(&png[29]) == png_crc32(&png[12], 17));
    assert(be32(&png[png.size() - 4]) == 0xae426082u); // IEND's well-known CRC
    const uint8_t *idat = &png[33];
    const uint32_t idat_len = be32(idat);
    assert(std::memcmp(idat + 4, "IDAT", 4) == 0);
    const uint8_t *z = idat + 8;
    assert(z[0] == 0x78 && z[1] == 0x01 && z[2] == 1); // final stored block
    const uint16_t len = uint16_t(z[3] | z[4] << 8);
    assert(len == 2 * (3 * 4 + 1) && uint16_t(z[5] | z[6] << 8) == uint16_t(~len));
    const uint8_t *raw = z + 7;
    assert(raw[0] == 0 && raw[13] == 0);                         // filter bytes
    assert(raw[1] == img[0] && raw[2] == img[1] && raw[4] == 0xff); // alpha forced opaque
    assert(raw[14] == img[12] && raw[16] == img[14] && raw[17] == 0xff);
    assert(idat_len == 2 + 5 + len + 4);
    // a larger image spans several stored blocks
    std::vector<uint8_t> big(200 * 120 * 4, 0x40);
    const auto png2 = encode_png_rgba(big.data(), 200, 120);
    assert(png2.size() > big.size() && be32(&png2[33]) == 2 + 2 * 5 + (200 * 4 + 1) * 120 + 4);
    assert(encode_png_rgba(img.data(), 0, 2).empty());

    // 6. The quit request goes beside the presence file, only with the launcher's variables.
    const auto dir = std::filesystem::temp_directory_path() / "inkypaint-game-status-test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
#ifdef _WIN32
    _putenv_s("DM_WORK_DIR", "");
#else
    unsetenv("DM_WORK_DIR");
#endif
    assert(!request_launcher_quit());
#ifdef _WIN32
    _putenv_s("DM_WORK_DIR", dir.string().c_str());
    _putenv_s("DM_TITLE_ID", "0100C2500FC20000");
#else
    setenv("DM_WORK_DIR", dir.string().c_str(), 1);
    setenv("DM_TITLE_ID", "0100C2500FC20000", 1);
#endif
    assert(request_launcher_quit());
    assert(std::filesystem::exists(dir / "0100C2500FC20000.quit-request"));
    assert(request_launcher_quit()); // still pending
    std::filesystem::remove_all(dir);

    std::cout << "game status tests passed\n";
    return 0;
}
