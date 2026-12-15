// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_icons.h"

#include "guest_runtime.h"
#include "horizon_boot.h"
#include "nvn_guest.h"

extern "C" {
#include "nvn_deswizzle.h"
}

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <vector>

namespace pc_aot {
namespace {

constexpr uint32_t kBpp = 4;
constexpr uint32_t kArt = 100;
constexpr uint32_t kKeyW = 100;
constexpr uint32_t kKeyH = 90;
constexpr uint32_t kKeyFmt = 0x87;
constexpr size_t kKeyMax = 256;
constexpr int kPackGlyphs = 32;
constexpr int kPackWidgets = 16;
constexpr int kPackLabels = 32;
constexpr int kPackKeys = 16;
constexpr int kPackArts = 160;
constexpr size_t kWidgetMaxBytes = 1u << 18;
constexpr size_t kMaxOrigWidgetBytes = 8u * 1024u * 1024u;

#include "inkypaint_keycap.inc"

enum ShapeKind {
    SHAPE_LETTER = 0,
    SHAPE_CIRCLE = 1,
    SHAPE_CROSS = 2,
    SHAPE_SQUARE = 3,
    SHAPE_TRIANGLE = 4,
};

struct IconGlyph {
    uint16_t glyph;
    const char *label;
    int binding; // KbmControl index, or -1
};

// Splatoon 3 GambitPic.bffnt: 1024x1024, 100x100 cells, 10 columns, 2 layers (buttons on layer 0).
constexpr IconGlyph kSplatoon3Glyphs[] = {
    {4, "L", KBM_L},      {5, "B", KBM_B},      {6, "X", KBM_X},       {7, "A", KBM_A},
    {8, "+", KBM_PLUS},   {9, "R", KBM_R},      {90, "L", KBM_L},      {91, "B", KBM_B},
    {92, "X", KBM_X},     {93, "A", KBM_A},     {94, "D", KBM_UP},     {96, "+", KBM_PLUS},
    {97, "-", KBM_MINUS}, {99, "R", KBM_R},
};

constexpr const char *kControlNames[10] = {
    "A", "B", "X", "Y", "L", "R", "ZL", "ZR", "PLUS", "MINUS",
};

// 5x5 glyph font for built-in procedural icons (matching upstream inkypaint_icons.c).
constexpr char kFontChars[] = "ABXYLRZD+- 0123456789";
constexpr uint8_t kFontRows[][5] = {
    {0x0e, 0x11, 0x11, 0x1f, 0x11}, // A
    {0x1e, 0x11, 0x1e, 0x11, 0x1e}, // B
    {0x1f, 0x04, 0x04, 0x04, 0x1f}, // X
    {0x11, 0x0a, 0x04, 0x0a, 0x0a}, // Y
    {0x10, 0x10, 0x10, 0x10, 0x1f}, // L
    {0x1b, 0x15, 0x15, 0x15, 0x1e}, // R
    {0x1f, 0x02, 0x04, 0x08, 0x1f}, // Z
    {0x0e, 0x11, 0x1f, 0x11, 0x0e}, // D
    {0x04, 0x04, 0x1f, 0x04, 0x04}, // +
    {0x00, 0x00, 0x1f, 0x00, 0x00}, // -
    {0x00, 0x00, 0x00, 0x00, 0x00}, // space
    {0x0e, 0x11, 0x13, 0x15, 0x0e}, // 0
    {0x04, 0x0c, 0x04, 0x04, 0x0e}, // 1
    {0x0e, 0x11, 0x06, 0x10, 0x1f}, // 2
    {0x1e, 0x01, 0x06, 0x01, 0x1e}, // 3
    {0x11, 0x11, 0x1f, 0x01, 0x01}, // 4
    {0x1f, 0x10, 0x1e, 0x01, 0x1e}, // 5
    {0x06, 0x10, 0x1e, 0x11, 0x0e}, // 6
    {0x1f, 0x01, 0x02, 0x04, 0x04}, // 7
    {0x0e, 0x11, 0x0e, 0x11, 0x0e}, // 8
    {0x0e, 0x11, 0x0f, 0x01, 0x0e}, // 9
};

size_t widget_bytes(int w, int h) {
    return static_cast<size_t>((static_cast<unsigned>(w) + 3u) / 4u) *
           static_cast<size_t>((static_cast<unsigned>(h) + 3u) / 4u) * 16u;
}

uint64_t monotonic_ns() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

struct SavedLabel {
    uint64_t pane = 0;
    int control = -1;
    char pane_name[25]{};
    uint16_t orig_u16[24]{};
    uint16_t orig_len = 0;
};

struct PackGlyph {
    std::string name;
    std::vector<uint8_t> art; // 100x100x4 RGBA
};

struct PackWidget {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> blocks; // ASTC blocks (no 16-byte header)
};

struct PackLabel {
    std::string control;
    std::string text;
};

struct PackKey {
    int control = -1;
    std::vector<uint8_t> blocks;
};

struct PackArt {
    std::string name;
    int w = static_cast<int>(kKeyW);
    std::vector<uint8_t> blocks;
};

struct TrackedWidget {
    uint64_t guest_addr = 0;
    NvnTexture tex{};
    int w = 0;
    int h = 0;
    std::vector<uint8_t> orig_blocks;
    std::atomic<uint32_t> id{0};
};

struct IconsState {
    std::mutex mutex;
    std::atomic_bool ready{false};
    std::atomic_int pack{ICON_SWITCH};
    std::atomic_bool custom{false};
    std::atomic_bool pack_bindings{false};
    std::atomic_bool pack_buttons_pad{false};
    std::atomic_bool follow_enabled{true};
    std::atomic_int prompt_control{-1};

    std::filesystem::path work_dir;
    std::string title_id;
    int follow_style = -1;
    int manual_style = -1;
    bool last_menu_layer = false;

    // Captured 1024x1024x2 RGBA8 font sheet
    uint64_t font_guest_addr = 0;
    NvnTexture font_tex{};
    bool font_captured = false;
    bool need_initial = false;
    std::vector<uint8_t> font_orig_layer0; // 1024*1024*4 linear RGBA8

    // Tracked ASTC 4x4 sRGB (0x87) widget textures
    std::array<TrackedWidget, kKeyMax> widgets{};
    std::atomic_int nwidgets{0};
    size_t orig_widget_bytes = 0;
    std::atomic_bool widgets_pending{false};

    // Ring of descriptor IDs registered for 100x90 ASTC 0x87 textures
    std::array<std::atomic<uint32_t>, 1024> prompt_ids{};
    std::atomic_uint nprompt_ids{0};

    // Per-control slot mapping (indices into widgets)
    std::array<int, kPackKeys> slot_tex{};
    std::atomic_int nslot{0};

    // Active custom pack contents
    std::vector<PackGlyph> pack_glyphs;
    std::vector<PackWidget> pack_widgets;
    std::vector<PackLabel> pack_labels;
    std::vector<PackKey> pack_keys;
    std::vector<PackArt> pack_arts;

    // Label restore table (draw thread)
    SavedLabel saved[64]{};
    int nsaved = 0;
    char label_buf[24]{};
};

IconsState g_icons;

// ---------- Procedural 100x100 glyph drawing ----------

int font_letter(char c) {
    for (unsigned i = 0; kFontChars[i]; ++i) {
        if (kFontChars[i] == c) return static_cast<int>(i);
    }
    return -1;
}

void draw_px(uint8_t *art, int x, int y, uint32_t color) {
    if (x < 0 || y < 0 || x >= static_cast<int>(kArt) || y >= static_cast<int>(kArt)) return;
    uint8_t *p = art + (y * static_cast<int>(kArt) + x) * 4;
    const uint32_t a = color >> 24;
    if (!a) return;
    if (a == 255) {
        p[0] = static_cast<uint8_t>(color);
        p[1] = static_cast<uint8_t>(color >> 8);
        p[2] = static_cast<uint8_t>(color >> 16);
        p[3] = 255;
        return;
    }
    for (int k = 0; k < 3; ++k) {
        p[k] = static_cast<uint8_t>((static_cast<unsigned>(p[k]) * (255u - a) +
                                     ((color >> (8 * k)) & 255u) * a) /
                                    255u);
    }
    if (p[3] < a) p[3] = static_cast<uint8_t>(a);
}

void draw_disc(uint8_t *art, int cx, int cy, int r, uint32_t color) {
    for (int y = cy - r; y <= cy + r; ++y) {
        for (int x = cx - r; x <= cx + r; ++x) {
            if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r) draw_px(art, x, y, color);
        }
    }
}

void draw_box(uint8_t *art, int x0, int y0, int x1, int y1, uint32_t color) {
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) draw_px(art, x, y, color);
    }
}

void draw_shape(uint8_t *art, ShapeKind kind, uint32_t color) {
    constexpr int cx = static_cast<int>(kArt) / 2;
    constexpr int cy = static_cast<int>(kArt) / 2;
    if (kind == SHAPE_CIRCLE) {
        draw_disc(art, cx, cy, 32, color);
    } else if (kind == SHAPE_SQUARE) {
        draw_box(art, cx - 29, cy - 29, cx + 29, cy + 29, color);
    } else if (kind == SHAPE_CROSS) {
        for (int y = cy - 31; y <= cy + 31; ++y) {
            for (int x = cx - 31; x <= cx + 31; ++x) {
                if (std::abs(x - cx) <= 10 || std::abs(y - cy) <= 10 ||
                    std::abs(x - cx) + std::abs(y - cy) <= 34) {
                    draw_px(art, x, y, color);
                }
            }
        }
    } else if (kind == SHAPE_TRIANGLE) {
        for (int y = cy - 30; y <= cy + 30; ++y) {
            const int half = (cy + 30 - y) * 29 / 60;
            draw_box(art, cx - half, y, cx + half, y, color);
        }
    }
}

void draw_text(uint8_t *art, const char *s, int scale, uint32_t color) {
    uint8_t codes[8]{};
    int n = 0;
    while (s[n] && n < 8) {
        const int c = font_letter(s[n]);
        codes[n++] = static_cast<uint8_t>(c < 0 ? 10 : c);
    }
    if (!n) return;
    const int count = (n * 6 - 1) * scale;
    for (int i = 0; i < n; ++i) {
        const uint8_t *rows = kFontRows[codes[i]];
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 5; ++x) {
                if (rows[y] & (1u << (4 - x))) {
                    draw_box(art, (static_cast<int>(kArt) - count) / 2 + i * 6 * scale + x * scale,
                             (static_cast<int>(kArt) - 5 * scale) / 2 + y * scale,
                             (static_cast<int>(kArt) - count) / 2 + i * 6 * scale + (x + 1) * scale - 1,
                             (static_cast<int>(kArt) - 5 * scale) / 2 + (y + 1) * scale - 1, color);
                }
            }
        }
    }
}

std::string key_name_for_control(int control) {
    if (g_icons.custom.load(std::memory_order_relaxed) &&
        g_icons.pack_buttons_pad.load(std::memory_order_relaxed)) {
        int c = control;
        if (global_kbm_input().settings().gamepad_swap_ab && c >= 0 && c < 2) c ^= 1;
        if (c >= 0 && c < 10) return kControlNames[c];
    }
    if (control < 0 || control >= KBM_CONTROL_COUNT) return "----";
    return ui_icons_short_key_name(global_kbm_input().primary_binding_name(control));
}

void make_builtin_art(int pack, const IconGlyph &g, uint8_t *art) {
    std::memset(art, 0, kArt * kArt * kBpp);
    if (pack == ICON_SWITCH) return;
    std::string label = g.label;
    uint32_t color = 0xffffffffu;
    if (pack == ICON_KEYBOARD) {
        label = key_name_for_control(g.binding);
        draw_box(art, 8, 24, 91, 76, 0xff282c34u);
        draw_box(art, 12, 28, 87, 72, 0xff3c4454u);
    } else if (pack == ICON_XBOX) {
        if (label == "A") color = 0xff14b854u;
        else if (label == "B") color = 0xffdf2b32u;
        else if (label == "X") color = 0xff1d74e8u;
        else if (label == "Y") color = 0xffe8c22au;
        else color = 0xff30343bu;
        draw_disc(art, static_cast<int>(kArt) / 2, static_cast<int>(kArt) / 2, 32, color);
        color = 0xffffffffu;
    } else {
        ShapeKind kind = SHAPE_CIRCLE;
        if (label == "A") { kind = SHAPE_CROSS; color = 0xff2b6cffu; }
        else if (label == "B") { kind = SHAPE_CIRCLE; color = 0xffe13b3bu; }
        else if (label == "X") { kind = SHAPE_SQUARE; color = 0xffe35aa8u; }
        else if (label == "ZL") { kind = SHAPE_TRIANGLE; color = 0xff38d47bu; }
        else { kind = SHAPE_CIRCLE; color = 0xff30343bu; }
        draw_shape(art, kind, color);
        color = 0xffffffffu;
    }
    draw_text(art, label.c_str(), label.size() > 2 ? 2 : 3, color);
}

// ---------- Pack loading ----------

bool read_file_bytes(const std::filesystem::path &path, std::vector<uint8_t> &out) {
    out.clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto sz = f.tellg();
    if (sz < 0 || sz > (1ll << 24)) return false;
    out.resize(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (sz > 0 && !f.read(reinterpret_cast<char *>(out.data()), sz)) {
        out.clear();
        return false;
    }
    return true;
}

bool read_astc_blocks(const std::filesystem::path &path, unsigned w, unsigned h, std::vector<uint8_t> &out) {
    std::vector<uint8_t> raw;
    const size_t want = widget_bytes(static_cast<int>(w), static_cast<int>(h));
    if (!read_file_bytes(path, raw) || raw.size() != 16 + want) return false;
    if (raw[0] != 0x13u || raw[1] != 0xabu || raw[2] != 0xa1u || raw[3] != 0x5cu) return false;
    if (raw[4] != 4u || raw[5] != 4u) return false;
    const size_t xs = static_cast<size_t>(raw[7]) | (static_cast<size_t>(raw[8]) << 8) |
                      (static_cast<size_t>(raw[9]) << 16);
    const size_t ys = static_cast<size_t>(raw[10]) | (static_cast<size_t>(raw[11]) << 8) |
                      (static_cast<size_t>(raw[12]) << 16);
    if (xs != w || ys != h) return false;
    out.assign(raw.begin() + 16, raw.end());
    return true;
}

bool valid_pack_name(std::string_view name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

void clear_pack_locked() {
    g_icons.pack_glyphs.clear();
    g_icons.pack_widgets.clear();
    g_icons.pack_labels.clear();
    g_icons.pack_keys.clear();
    g_icons.pack_arts.clear();
    g_icons.pack_bindings.store(false, std::memory_order_relaxed);
    g_icons.pack_buttons_pad.store(false, std::memory_order_relaxed);
    g_icons.custom.store(false, std::memory_order_relaxed);
}

bool parse_pack_dir(const std::filesystem::path &dir,
                    std::vector<PackGlyph> &glyphs,
                    std::vector<PackWidget> &widgets,
                    std::vector<PackLabel> &labels,
                    std::vector<PackKey> &keys,
                    std::vector<PackArt> &arts,
                    bool &labels_keyboard,
                    bool &buttons_pad) {
    std::ifstream f(dir / "pack.txt");
    if (!f) return false;
    glyphs.clear();
    widgets.clear();
    labels.clear();
    keys.clear();
    arts.clear();
    labels_keyboard = false;
    buttons_pad = false;

    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream iss(line);
        std::string kind;
        if (!(iss >> kind) || kind[0] == '#') continue;

        if (kind == "glyph") {
            std::string entry, file;
            if (!(iss >> entry >> file) || static_cast<int>(glyphs.size()) >= kPackGlyphs) continue;
            std::vector<uint8_t> art;
            if (!read_file_bytes(dir / file, art) || art.size() != kArt * kArt * kBpp) continue;
            glyphs.push_back({std::move(entry), std::move(art)});
        } else if (kind == "labels") {
            std::string mode;
            if ((iss >> mode) && mode == "keyboard") labels_keyboard = true;
        } else if (kind == "buttons") {
            std::string mode;
            if ((iss >> mode) && mode == "pad") buttons_pad = true;
        } else if (kind == "label") {
            std::string ctrl;
            if (!(iss >> ctrl) || static_cast<int>(labels.size()) >= kPackLabels) continue;
            std::string text;
            std::getline(iss, text);
            size_t s = 0;
            while (s < text.size() && (text[s] == ' ' || text[s] == '\t')) ++s;
            size_t e = text.size();
            while (e > s && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r')) --e;
            if (e <= s) continue;
            labels.push_back({std::move(ctrl), text.substr(s, e - s)});
        } else if (kind == "key") {
            std::string entry, file;
            if (!(iss >> entry >> file) || static_cast<int>(keys.size()) >= kPackKeys) continue;
            int ctrl = -1;
            for (int c = 0; c < 10; ++c) {
                if (entry == kControlNames[c]) { ctrl = c; break; }
            }
            if (ctrl < 0) continue;
            std::vector<uint8_t> blocks;
            if (!read_astc_blocks(dir / file, kKeyW, kKeyH, blocks)) continue;
            keys.push_back({ctrl, std::move(blocks)});
        } else if (kind == "art") {
            std::string entry, file;
            int artw = 0;
            if (!(iss >> entry >> file) || static_cast<int>(arts.size()) >= kPackArts) continue;
            iss >> artw;
            std::vector<uint8_t> blocks;
            if (!read_astc_blocks(dir / file, kKeyW, kKeyH, blocks)) continue;
            if (artw <= 0 || artw > static_cast<int>(kKeyW)) artw = static_cast<int>(kKeyW);
            arts.push_back({std::move(entry), artw, std::move(blocks)});
        } else if (kind == "widget") {
            unsigned w = 0, h = 0;
            std::string file;
            if (!(iss >> w >> h >> file) || static_cast<int>(widgets.size()) >= kPackWidgets) continue;
            if (!w || !h || widget_bytes(static_cast<int>(w), static_cast<int>(h)) > kWidgetMaxBytes) continue;
            std::vector<uint8_t> blocks;
            if (!read_astc_blocks(dir / file, w, h, blocks)) continue;
            widgets.push_back({static_cast<int>(w), static_cast<int>(h), std::move(blocks)});
        }
    }
    return !glyphs.empty() || !keys.empty() || !arts.empty() || !widgets.empty();
}

bool load_pack_locked(std::string_view name) {
    if (!valid_pack_name(name)) return false;
    std::vector<std::filesystem::path> roots;
    if (!g_icons.work_dir.empty()) roots.push_back(g_icons.work_dir / "icon-packs");
    if (const char *env_dir = std::getenv("DM_ICON_PACKS_DIR"); env_dir && *env_dir) {
        roots.emplace_back(env_dir);
    }
    if (const char *appdir = std::getenv("APPDIR"); appdir && *appdir) {
        roots.push_back(std::filesystem::path(appdir) / "usr/bin/icon-packs");
    }
    std::vector<PackGlyph> glyphs;
    std::vector<PackWidget> widgets;
    std::vector<PackLabel> labels;
    std::vector<PackKey> keys;
    std::vector<PackArt> arts;
    bool labels_kb = false;
    bool buttons_pad = false;
    bool loaded = false;
    for (const auto &root : roots) {
        const auto dir = root / std::string(name);
        glyphs.clear();
        widgets.clear();
        labels.clear();
        keys.clear();
        arts.clear();
        labels_kb = false;
        buttons_pad = false;
        if (parse_pack_dir(dir, glyphs, widgets, labels, keys, arts, labels_kb, buttons_pad)) {
            loaded = true;
            break;
        }
    }
    if (!loaded) return false;
    clear_pack_locked();
    g_icons.pack_glyphs = std::move(glyphs);
    g_icons.pack_widgets = std::move(widgets);
    g_icons.pack_labels = std::move(labels);
    g_icons.pack_keys = std::move(keys);
    g_icons.pack_arts = std::move(arts);
    g_icons.pack_bindings.store(labels_kb, std::memory_order_relaxed);
    g_icons.pack_buttons_pad.store(buttons_pad, std::memory_order_relaxed);
    g_icons.custom.store(true, std::memory_order_relaxed);
    std::cerr << "[icons] pack '" << name << "': " << g_icons.pack_glyphs.size() << " glyphs, "
              << g_icons.pack_keys.size() << " keys, " << g_icons.pack_arts.size() << " arts, "
              << g_icons.pack_widgets.size() << " widgets, " << g_icons.pack_labels.size() << " labels\n";
    return true;
}

const uint8_t *pack_glyph_locked(const char *label) {
    std::string_view want = label;
    if (want == "+") want = "PLUS";
    else if (want == "-") want = "MINUS";
    for (const auto &g : g_icons.pack_glyphs) {
        if (g.name == want) return g.art.data();
    }
    return nullptr;
}

const uint8_t *pack_widget_locked(int w, int h) {
    for (const auto &pw : g_icons.pack_widgets) {
        if (pw.w == w && pw.h == h) return pw.blocks.data();
    }
    return nullptr;
}

const char *pack_label_locked(int control) {
    if (control < 0 || control >= 10) return nullptr;
    for (const auto &pl : g_icons.pack_labels) {
        if (pl.control == kControlNames[control]) return pl.text.c_str();
    }
    return nullptr;
}

const uint8_t *control_art_locked(int control) {
    if (control < 0 || control >= 10) return nullptr;
    if (!g_icons.pack_arts.empty()) {
        const std::string name = key_name_for_control(control);
        for (const auto &pa : g_icons.pack_arts) {
            if (pa.name == name) return pa.blocks.data();
        }
    }
    for (const auto &pk : g_icons.pack_keys) {
        if (pk.control == control) return pk.blocks.data();
    }
    return nullptr;
}

bool is_widget_texture(const nvn_texdesc &d) {
    return d.format == kKeyFmt && d.target == NVN_TEXTURE_TARGET_2D &&
           d.width >= 4 && d.height >= 4 && d.depth <= 1;
}

bool is_font_sheet(const nvn_texdesc &d) {
    return d.width == 1024 && d.height == 1024 && d.depth == 2 &&
           d.target == NVN_TEXTURE_TARGET_2D_ARRAY &&
           (d.format == 0x38u || d.format == 0x25u);
}

bool track_size_locked(int w, int h) {
    if (w == static_cast<int>(kKeyW) && h == static_cast<int>(kKeyH)) return true;
    for (const auto &pw : g_icons.pack_widgets) {
        if (pw.w == w && pw.h == h) return true;
    }
    return false;
}

void assign_slots_locked() {
    int nslot = 0;
    const int n = g_icons.nwidgets.load(std::memory_order_relaxed);
    // Prefer live 100x90 textures that already have a registered descriptor ID,
    // then fill any remaining slots with other live 100x90 textures.
    for (int pass = 0; pass < 2 && nslot < kPackKeys; ++pass) {
        for (int i = 0; i < n && nslot < kPackKeys; ++i) {
            if (g_icons.widgets[i].w != static_cast<int>(kKeyW) ||
                g_icons.widgets[i].h != static_cast<int>(kKeyH))
                continue;
            const bool has_id = g_icons.widgets[i].id.load(std::memory_order_relaxed) != 0;
            if ((pass == 0) != has_id) continue;
            g_icons.slot_tex[nslot++] = i;
        }
    }
    g_icons.nslot.store(nslot, std::memory_order_release);
}

int slot_of_locked(int tex_idx) {
    const int nslot = g_icons.nslot.load(std::memory_order_relaxed);
    for (int k = 0; k < nslot; ++k) {
        if (g_icons.slot_tex[k] == tex_idx) return k;
    }
    return -1;
}

bool is_prompt_id(uint32_t id) {
    for (const auto &slot : g_icons.prompt_ids) {
        if (slot.load(std::memory_order_relaxed) == id) return true;
    }
    return false;
}

bool pool_still_live(const HorizonBoot &host, const NvnTexture &tex) {
    if (!tex.address || !tex.layout.size) return false;
    if (tex.state.pool) {
        const auto s = host.arena.readable_prefix(tex.state.pool, sizeof(uint32_t));
        if (s.size() != sizeof(uint32_t)) return false;
        uint32_t magic = 0;
        std::memcpy(&magic, s.data(), sizeof magic);
        if (magic != nvn_guest::PoolMagic) return false;
    }
    return true;
}

void upload_font_sheet_locked(HorizonBoot &host) {
    if (!g_icons.font_captured || !pool_still_live(host, g_icons.font_tex) ||
        g_icons.font_orig_layer0.size() != 1024u * 1024u * 4u)
        return;

    const int pack = g_icons.pack.load(std::memory_order_relaxed);
    const bool custom = g_icons.custom.load(std::memory_order_relaxed);

    // Start from captured original layer 0 (linear 1024x1024 RGBA8)
    std::vector<uint8_t> linear = g_icons.font_orig_layer0;
    uint8_t art[kArt * kArt * kBpp];
    for (const auto &g : kSplatoon3Glyphs) {
        const uint8_t *src_art = nullptr;
        if (custom) src_art = pack_glyph_locked(g.label);
        if (!src_art && !custom && pack != ICON_SWITCH && pack < ICON_PACK_COUNT) {
            make_builtin_art(pack, g, art);
            src_art = art;
        }
        if (!src_art) continue; // keep original Nintendo cell
        const unsigned col = g.glyph % 10u;
        const unsigned row = g.glyph / 10u;
        for (unsigned y = 0; y < kArt; ++y) {
            uint8_t *dst_row = linear.data() + ((row * kArt + y) * 1024u + col * kArt) * kBpp;
            std::memcpy(dst_row, src_art + y * kArt * kBpp, kArt * kBpp);
        }
    }

    // Swizzle layer 0 back into the texture's block-linear layout and upload only layer 0.
    const auto &desc = g_icons.font_tex.state.description;
    const size_t layer_sz = static_cast<size_t>(g_icons.font_tex.layout.layer_size);
    if (!layer_sz || layer_sz > g_icons.font_tex.layout.size) return;
    std::vector<uint8_t> swizzled(layer_sz, 0);
    if (nvn_swizzle(&desc, 0, 0, linear.data(), 1024u * kBpp, swizzled.data()) != 0) return;

    if (host.virtual_memory.upload(host.arena, g_icons.font_tex.address,
                                   std::span<const uint8_t>(swizzled.data(), swizzled.size()))) {
        if (auto *backend = host.gpu_backend)
            backend->on_texture_write_texels(g_icons.font_tex.address);
    }
}

void write_widget_locked(HorizonBoot &host, const TrackedWidget &tw, const uint8_t *blocks) {
    if (!blocks || !pool_still_live(host, tw.tex)) return;
    const auto &desc = tw.tex.state.description;
    const size_t bw = (static_cast<size_t>(tw.w) + 3u) / 4u;
    std::vector<uint8_t> swizzled(static_cast<size_t>(tw.tex.layout.size), 0);
    if (nvn_swizzle(&desc, 0, 0, blocks, bw * 16u, swizzled.data()) != 0) return;
    if (host.virtual_memory.upload(host.arena, tw.tex.address,
                                   std::span<const uint8_t>(swizzled.data(), swizzled.size()))) {
        if (auto *backend = host.gpu_backend)
            backend->on_texture_write_texels(tw.tex.address);
    }
}

void apply_widgets_locked(HorizonBoot &host) {
    g_icons.widgets_pending.store(false, std::memory_order_relaxed);
    assign_slots_locked();
    const int n = g_icons.nwidgets.load(std::memory_order_relaxed);
    const bool has_per_key = !g_icons.pack_keys.empty() || !g_icons.pack_arts.empty();
    const bool custom = g_icons.custom.load(std::memory_order_relaxed);
    const int pack = g_icons.pack.load(std::memory_order_relaxed);
    int changed = 0;
    for (int i = 0; i < n; ++i) {
        const auto &tw = g_icons.widgets[i];
        if (tw.orig_blocks.empty()) continue;
        const uint8_t *art = nullptr;
        const int k = slot_of_locked(i);
        if (has_per_key) {
            art = (k >= 0 && k < 10) ? control_art_locked(k) : nullptr;
        } else if (custom) {
            art = pack_widget_locked(tw.w, tw.h);
        } else if (pack == ICON_KEYBOARD && tw.w == static_cast<int>(kKeyW) && tw.h == static_cast<int>(kKeyH)) {
            art = g_keycap_astc;
        }
        if (art) ++changed;
        write_widget_locked(host, tw, art ? art : tw.orig_blocks.data());
    }
    std::cerr << "[icons] applied " << changed << "/" << n << " widget textures (nslot="
              << g_icons.nslot.load(std::memory_order_relaxed) << ")\n";
}

void set_pack_locked(HorizonBoot *host, int pack) {
    clear_pack_locked();
    g_icons.pack.store(pack, std::memory_order_relaxed);
    if (host) {
        upload_font_sheet_locked(*host);
        apply_widgets_locked(*host);
    }
}

void set_custom_locked(HorizonBoot *host) {
    g_icons.custom.store(true, std::memory_order_relaxed);
    g_icons.pack.store(ICON_PACK_COUNT, std::memory_order_relaxed);
    if (host) {
        upload_font_sheet_locked(*host);
        apply_widgets_locked(*host);
    }
}

void apply_style_locked(HorizonBoot &host, int style) {
    static constexpr const char *kStyleNames[4] = {"nintendo", "ps5", "xbox", "keyboard"};
    static constexpr int kOwnPack[4] = {ICON_SWITCH, ICON_PS5, ICON_XBOX, ICON_KEYBOARD};
    if (style < 0 || style > 3) return;
    if (load_pack_locked(kStyleNames[style])) {
        set_custom_locked(&host);
    } else if (kOwnPack[style] != g_icons.pack.load(std::memory_order_relaxed) ||
               g_icons.custom.load(std::memory_order_relaxed)) {
        set_pack_locked(&host, kOwnPack[style]);
    } else {
        return;
    }
    g_icons.last_menu_layer = global_kbm_input().menu_active();
    hid_poke_style();
    std::cerr << "[icons] input style selected '" << kStyleNames[style] << "' pack\n";
}

bool apply_request_locked(HorizonBoot &host, std::string_view value) {
    static constexpr const char *kStyleNames[4] = {"nintendo", "ps5", "xbox", "keyboard"};
    if (value.starts_with("custom:")) {
        const auto name = value.substr(7);
        if (!load_pack_locked(name)) {
            std::cerr << "[icons] custom pack not found: '" << name << "'\n";
            return false;
        }
        g_icons.last_menu_layer = global_kbm_input().menu_active();
        set_custom_locked(&host);
        hid_poke_style();
        return true;
    }
    int pack = -1;
    if (value == "switch" || value == "nintendo") pack = ICON_SWITCH;
    else if (value == "ps5") pack = ICON_PS5;
    else if (value == "xbox") pack = ICON_XBOX;
    else if (value == "keyboard") pack = ICON_KEYBOARD;
    if (pack < 0) return false;
    g_icons.last_menu_layer = global_kbm_input().menu_active();
    if (load_pack_locked(kStyleNames[pack])) {
        set_custom_locked(&host);
        hid_poke_style();
    } else if (pack != g_icons.pack.load(std::memory_order_relaxed) || g_icons.custom.load(std::memory_order_relaxed)) {
        set_pack_locked(&host, pack);
        hid_poke_style();
    }
    return true;
}

unsigned utf8_code(const char *s) {
    const unsigned c = static_cast<unsigned char>(s[0]);
    if (c < 0x80) return c;
    if ((c & 0xe0u) == 0xc0u && s[1])
        return ((c & 0x1fu) << 6) | (static_cast<unsigned char>(s[1]) & 0x3fu);
    if ((c & 0xf0u) == 0xe0u && s[1] && s[2])
        return ((c & 0x0fu) << 12) | ((static_cast<unsigned char>(s[1]) & 0x3fu) << 6) |
               (static_cast<unsigned char>(s[2]) & 0x3fu);
    return 0;
}

int label_control(const char *text) {
    const unsigned code = utf8_code(text);
    if (code == 0xE081) return KBM_R;
    if (code == 0xE041) return KBM_L;
    if (code == 0xE044) return KBM_B;
    if (code == 0xE046) return KBM_A;
    if (std::strcmp(text, "A") == 0) return KBM_A;
    if (std::strcmp(text, "B") == 0) return KBM_B;
    if (std::strcmp(text, "X") == 0) return KBM_X;
    if (std::strcmp(text, "Y") == 0) return KBM_Y;
    if (std::strcmp(text, "L") == 0) return KBM_L;
    if (std::strcmp(text, "R") == 0) return KBM_R;
    if (std::strcmp(text, "ZL") == 0) return KBM_ZL;
    if (std::strcmp(text, "ZR") == 0) return KBM_ZR;
    if (std::strcmp(text, "+") == 0) return KBM_PLUS;
    if (std::strcmp(text, "-") == 0) return KBM_MINUS;
    return -1;
}

// ---------- nn::ui2d guest inspection & menu mouse navigation ----------

constexpr int kMaxDepth = 40;
constexpr int kMaxPanes = 6000;
constexpr int kRoots = 32;
constexpr unsigned kRootButtons = 192;
constexpr uint64_t kShownNs = 150000000ull;
constexpr uint64_t kLookNs = 1000000000ull;
constexpr float kSquidNear = 150.0f;
constexpr uint64_t kPressNs = 50000000ull;
constexpr uint64_t kSettleNs = 70000000ull;
constexpr int kMaxSteps = 16;

constexpr uint64_t kPadA = 1ull << 0;
constexpr uint64_t kPadL = 1ull << 6;
constexpr uint64_t kPadR = 1ull << 7;
constexpr uint64_t kPadLeft = 1ull << 12;
constexpr uint64_t kPadUp = 1ull << 13;
constexpr uint64_t kPadRight = 1ull << 14;
constexpr uint64_t kPadDown = 1ull << 15;

constexpr float kRowScale = 0.85f;
constexpr float kBaseScale = 0.80f;

struct UiButton {
    uint64_t pane = 0;
    float box[4]{};
    float center[2]{};
    char name[25]{};
    int tab = 0;
};

struct UiRootSnap {
    uint64_t root = 0;
    uint64_t ns = 0;
    unsigned count = 0;
    int active_tab = -1;
    bool lobby_list = false;
    UiButton buttons[kRootButtons]{};
};

struct UiNavState {
    uint64_t target = 0;
    bool confirm = false;
    int steps = 0;
    bool failed[2]{false, false};
    int axis = 0;
    int tab_from = -1;
    uint64_t press = 0;
    uint64_t until = 0;
    uint64_t settle = 0;
    uint64_t from = 0;
    uint64_t hovered = 0;
    float last_x = -1.0f;
    float last_y = -1.0f;
    bool prev_click = false;
};

struct SavedScale {
    uint64_t pane = 0;
    char pane_name[25]{};
    float x = 1.0f, y = 1.0f;
    float w = 0.0f, h = 0.0f;
};

struct UiState {
    std::mutex mutex;
    UiRootSnap roots[kRoots]{};
    uint64_t squid = 0;
    uint64_t squid_ns = 0;
    float squid_center[2]{};
    uint64_t focus = 0;
    UiNavState nav{};

    SavedScale scales[64]{};
    int nscales = 0;
};

UiState g_ui;

bool guest_ok(const GuestArena &arena, uint64_t addr, size_t sz) {
    return addr >= 0x1000 && !(addr & 7u) && arena.readable_prefix(addr, sz).size() == sz;
}

bool guest_ok_align2(const GuestArena &arena, uint64_t addr, size_t sz) {
    return addr >= 0x1000 && !(addr & 1u) && arena.readable_prefix(addr, sz).size() == sz;
}

bool pane_ok(const GuestArena &arena, uint64_t pane) {
    return guest_ok(arena, pane, 0xe0);
}

uint8_t rd8(const GuestArena &arena, uint64_t addr) {
    const auto s = arena.readable_prefix(addr, 1);
    return s.empty() ? 0 : s[0];
}

uint16_t rd16(const GuestArena &arena, uint64_t addr) {
    uint16_t v = 0;
    const auto s = arena.readable_prefix(addr, 2);
    if (s.size() == 2) std::memcpy(&v, s.data(), 2);
    return v;
}

uint64_t rd64(const GuestArena &arena, uint64_t addr) {
    uint64_t v = 0;
    const auto s = arena.readable_prefix(addr, 8);
    if (s.size() == 8) std::memcpy(&v, s.data(), 8);
    return v;
}

float rdf32(const GuestArena &arena, uint64_t addr) {
    float v = 0.0f;
    const auto s = arena.readable_prefix(addr, 4);
    if (s.size() == 4) std::memcpy(&v, s.data(), 4);
    return v;
}

void wrf32(GuestArena &arena, uint64_t addr, float v) {
    auto s = arena.writable(addr, 4);
    if (s.size() == 4) std::memcpy(s.data(), &v, 4);
}

void name_of(const GuestArena &arena, uint64_t pane, char out[25]) {
    const auto s = arena.readable_prefix(pane + 0xb0, 24);
    if (s.size() == 24) std::memcpy(out, s.data(), 24);
    else std::memset(out, 0, 24);
    out[24] = '\0';
}

bool pane_seen(const GuestArena &arena, uint64_t pane) {
    return (rd8(arena, pane + 0x58) & 1u) != 0 && rd8(arena, pane + 0x59) != 0;
}

void text_of(const GuestArena &arena, uint64_t pane, char *out, size_t n) {
    out[0] = '\0';
    if (!guest_ok(arena, pane, 0x118)) return;
    const uint64_t buf = rd64(arena, pane + 0xd8);
    const unsigned len = rd16(arena, pane + 0x112);
    if (!buf || len > 256 || !guest_ok_align2(arena, buf, len * 2u)) return;
    size_t o = 0;
    for (unsigned i = 0; i < len && o + 4 < n; ++i) {
        unsigned c = rd16(arena, buf + i * 2u);
        if (c == '\n') c = '|';
        if (c < 0x80) {
            out[o++] = static_cast<char>(c < 0x20 ? '?' : c);
        } else if (c < 0x800) {
            out[o++] = static_cast<char>(0xc0u | (c >> 6));
            out[o++] = static_cast<char>(0x80u | (c & 0x3fu));
        } else if (c >= 0xd800 && c < 0xe000) {
            out[o++] = '?';
        } else {
            out[o++] = static_cast<char>(0xe0u | (c >> 12));
            out[o++] = static_cast<char>(0x80u | ((c >> 6) & 0x3fu));
            out[o++] = static_cast<char>(0x80u | (c & 0x3fu));
        }
    }
    out[o] = '\0';
}

void set_pane_text_u16(GuestArena &arena, uint64_t pane, const uint16_t *chars, size_t n) {
    if (!guest_ok(arena, pane, 0x118)) return;
    const uint64_t buf = rd64(arena, pane + 0xd8);
    if (!buf || (buf & 1u)) return;
    const uint16_t buf_bytes = rd16(arena, pane + 0x110);
    if (buf_bytes < 2) return;
    const size_t max_chars = static_cast<size_t>((buf_bytes - 2u) / 2u);
    if (n > max_chars) n = max_chars;
    auto dst = arena.writable(buf, 2 * (n + 1));
    if (dst.size() != 2 * (n + 1)) return;
    if (n > 0) std::memcpy(dst.data(), chars, 2 * n);
    const uint16_t z = 0;
    std::memcpy(dst.data() + n * 2, &z, 2);
    auto len_dst = arena.writable(pane + 0x112, 2);
    if (len_dst.size() == 2) {
        const uint16_t ulen = static_cast<uint16_t>(n);
        std::memcpy(len_dst.data(), &ulen, 2);
    }
}

void set_pane_text(GuestArena &arena, uint64_t pane, const char *text) {
    uint16_t u16[28]{};
    size_t n = 0;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(text); *p && n < 28; ) {
        if (*p < 0x80) {
            u16[n++] = *p++;
        } else if ((*p & 0xe0u) == 0xc0u && p[1]) {
            u16[n++] = static_cast<uint16_t>(((*p & 0x1fu) << 6) | (p[1] & 0x3fu));
            p += 2;
        } else if ((*p & 0xf0u) == 0xe0u && p[1] && p[2]) {
            u16[n++] = static_cast<uint16_t>(((*p & 0x0fu) << 12) | ((p[1] & 0x3fu) << 6) | (p[2] & 0x3fu));
            p += 3;
        } else {
            ++p;
        }
    }
    set_pane_text_u16(arena, pane, u16, n);
}

void box_of(const GuestArena &arena, uint64_t pane, float box[4]) {
    const float w = rdf32(arena, pane + 0x50);
    const float h = rdf32(arena, pane + 0x54);
    const uint8_t base = rd8(arena, pane + 0x5b);
    const float x0 = (base & 3) == 1 ? 0.0f : (base & 3) == 2 ? -w : -w * 0.5f;
    const float y0 = ((base >> 2) & 3) == 1 ? 0.0f : ((base >> 2) & 3) == 2 ? h : h * 0.5f;
    const float m00 = rdf32(arena, pane + 0x70);
    const float m01 = rdf32(arena, pane + 0x74);
    const float m03 = rdf32(arena, pane + 0x7c);
    const float m10 = rdf32(arena, pane + 0x80);
    const float m11 = rdf32(arena, pane + 0x84);
    const float m13 = rdf32(arena, pane + 0x8c);
    for (int i = 0; i < 4; ++i) {
        const float x = x0 + ((i & 1) ? w : 0.0f);
        const float y = y0 - ((i & 2) ? h : 0.0f);
        const float X = m00 * x + m01 * y + m03;
        const float Y = m10 * x + m11 * y + m13;
        if (!i || X < box[0]) box[0] = X;
        if (!i || Y < box[1]) box[1] = Y;
        if (!i || X > box[2]) box[2] = X;
        if (!i || Y > box[3]) box[3] = Y;
    }
}

void center_of(const GuestArena &arena, uint64_t pane, float c[2]) {
    float box[4]{};
    box_of(arena, pane, box);
    c[0] = (box[0] + box[2]) * 0.5f;
    c[1] = (box[1] + box[3]) * 0.5f;
}

bool valid_box(const float box[4]) {
    return std::isfinite(box[0]) && std::isfinite(box[1]) &&
           std::isfinite(box[2]) && std::isfinite(box[3]) &&
           box[2] > box[0] && box[3] > box[1];
}

uint64_t child_named_visible(const GuestArena &arena, uint64_t pane, const char *want, size_t n, bool visible) {
    const uint64_t head = pane + 0x20;
    int count = 0;
    char name[25];
    for (uint64_t node = rd64(arena, head + 8);
         node != head && guest_ok(arena, node, 16) && count < 256;
         node = rd64(arena, node + 8), ++count) {
        const uint64_t child = node - 8;
        if (!pane_ok(arena, child)) return 0;
        name_of(arena, child, name);
        if ((!visible || pane_seen(arena, child)) && std::strncmp(name, want, n) == 0) return child;
    }
    return 0;
}

uint64_t child_named(const GuestArena &arena, uint64_t pane, const char *want, size_t n) {
    return child_named_visible(arena, pane, want, n, true);
}

uint64_t descendant_named(const GuestArena &arena, uint64_t pane, const char *want, size_t n,
                          bool parts, int depth, int &budget) {
    if (depth > kMaxDepth) return 0;
    const uint64_t head = pane + 0x20;
    for (uint64_t node = rd64(arena, head + 8);
         node != head && guest_ok(arena, node, 16) && --budget > 0;
         node = rd64(arena, node + 8)) {
        const uint64_t child = node - 8;
        if (!pane_ok(arena, child) || !pane_seen(arena, child)) continue;
        char name[25];
        name_of(arena, child, name);
        if (std::strncmp(name, want, n) == 0) return child;
        if (!parts && name[0] == 'L' && name[1] == '_') continue;
        if (const uint64_t found = descendant_named(arena, child, want, n, parts, depth + 1, budget))
            return found;
    }
    return 0;
}

bool lobby_list_shown(const GuestArena &arena, uint64_t root) {
    const uint64_t all = child_named(arena, root, "N_All_00", sizeof "N_All_00");
    const uint64_t rotate = all ? child_named(arena, all, "N_Rotate_00", sizeof "N_Rotate_00") : 0;
    const uint64_t title = rotate ? child_named(arena, rotate, "T_Title_00", sizeof "T_Title_00") : 0;
    const uint64_t controls = child_named_visible(arena, root, "N_Rotate_02", sizeof "N_Rotate_02", false);
    if (!title || !rd8(arena, title + 0x5a) || !controls) return false;
    return child_named(arena, title, "T_Explain_00", sizeof "T_Explain_00") != 0 &&
           child_named_visible(arena, controls, "L_AddRoom_00", sizeof "L_AddRoom_00", false) != 0;
}

void find_buttons(const GuestArena &arena, uint64_t pane, int depth, int &budget,
                  unsigned &count, UiButton *out) {
    const uint64_t head = pane + 0x20;
    for (uint64_t node = rd64(arena, head + 8);
         node != head && guest_ok(arena, node, 16) && --budget > 0;
         node = rd64(arena, node + 8)) {
        const uint64_t child = node - 8;
        if (!pane_ok(arena, child) || !pane_seen(arena, child)) continue;
        char name[25];
        name_of(arena, child, name);
        uint64_t anchor = 0;
        if (name[0] == 'L' && name[1] == '_' && count < kRootButtons) {
            int anchor_budget = 256;
            anchor = descendant_named(arena, child, "N_Cursor", 8, false, 0, anchor_budget);
        }
        const int tab = (std::strncmp(name, "L_Tab_", 6) == 0 && name[6] >= '0' && name[6] <= '9' &&
                         name[7] >= '0' && name[7] <= '9' && name[8] == '\0')
                            ? (name[6] - '0') * 10 + (name[7] - '0') + 1
                            : 0;
        const uint64_t hit = (tab || anchor) ? child_named(arena, child, "B_Btn", 5) : 0;
        if ((anchor || (tab && hit)) && count < kRootButtons) {
            UiButton b{};
            b.tab = tab;
            b.pane = child;
            std::memcpy(b.name, name, sizeof b.name);
            box_of(arena, hit ? hit : child, b.box);
            center_of(arena, anchor ? anchor : hit, b.center);
            if (valid_box(b.box) && std::isfinite(b.center[0]) && std::isfinite(b.center[1]))
                out[count++] = b;
        }
        if (depth < kMaxDepth) find_buttons(arena, child, depth + 1, budget, count, out);
    }
}

int xmenu_active_tab(const GuestArena &arena, uint64_t root, const UiButton *buttons, unsigned count) {
    static constexpr const char *kContents[4] = {
        "N_ContensMap_00", "N_ContensStage_00", "N_ContensPlayer_00", "N_ContensOption_00",
    };
    unsigned mask = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (buttons[i].tab >= 1 && buttons[i].tab <= 4) mask |= 1u << (buttons[i].tab - 1);
    }
    if (mask != 15u) return -1;
    int budget = 8000;
    const uint64_t container = descendant_named(arena, root, "N_Contents_00", sizeof "N_Contents_00",
                                                true, 0, budget);
    if (!container) return -1;
    int selected = -1, alpha = 0;
    for (int i = 0; i < 4; ++i) {
        const uint64_t pane = child_named(arena, container, kContents[i], std::strlen(kContents[i]) + 1);
        const int a = pane ? rd8(arena, pane + 0x5a) : 0;
        if (a > alpha) {
            selected = i;
            alpha = a;
        } else if (a && a == alpha) {
            selected = -1;
        }
    }
    return selected;
}

SavedScale *find_scale(const GuestArena &arena, uint64_t pane) {
    char nm[25];
    name_of(arena, pane, nm);
    for (int i = 0; i < g_ui.nscales; ++i) {
        if (g_ui.scales[i].pane != pane) continue;
        if (std::strcmp(g_ui.scales[i].pane_name, nm) != 0) {
            g_ui.scales[i] = g_ui.scales[--g_ui.nscales];
            --i;
            continue;
        }
        return &g_ui.scales[i];
    }
    return nullptr;
}

SavedScale *save_scale(const GuestArena &arena, uint64_t pane) {
    if (auto *s = find_scale(arena, pane)) return s;
    if (g_ui.nscales >= static_cast<int>(std::size(g_ui.scales))) return nullptr;
    auto *s = &g_ui.scales[g_ui.nscales++];
    s->pane = pane;
    name_of(arena, pane, s->pane_name);
    s->x = rdf32(arena, pane + 0x48);
    s->y = rdf32(arena, pane + 0x4c);
    s->w = rdf32(arena, pane + 0x50);
    s->h = rdf32(arena, pane + 0x54);
    return s;
}

void restore_scale(GuestArena &arena, SavedScale *s) {
    wrf32(arena, s->pane + 0x48, s->x);
    wrf32(arena, s->pane + 0x4c, s->y);
    wrf32(arena, s->pane + 0x50, s->w);
    wrf32(arena, s->pane + 0x54, s->h);
    *s = g_ui.scales[--g_ui.nscales];
}

void scale_pane(GuestArena &arena, uint64_t pane, float factor, bool keyboard) {
    if (!keyboard) {
        if (auto *s = find_scale(arena, pane)) restore_scale(arena, s);
        return;
    }
    if (!save_scale(arena, pane)) return;
    wrf32(arena, pane + 0x48, factor);
    wrf32(arena, pane + 0x4c, factor);
}

void fit_label(GuestArena &arena, uint64_t pane, int n) {
    if (n <= 1) {
        if (auto *s = find_scale(arena, pane)) restore_scale(arena, s);
        return;
    }
    if (!save_scale(arena, pane)) return;
    const float factor = std::clamp(2.0f / static_cast<float>(n), 0.35f, 1.0f);
    wrf32(arena, pane + 0x48, factor);
    wrf32(arena, pane + 0x4c, factor);
    wrf32(arena, pane + 0x50, 100.0f);
}

void label_panes(GuestArena &arena, uint64_t pane, int depth, bool keyboard) {
    if (depth > kMaxDepth || !pane_ok(arena, pane)) return;
    if (!(rd8(arena, pane + 0x58) & 1u)) return;
    char name[25];
    name_of(arena, pane, name);
    if (std::strncmp(name, "L_GuideBtn_", 11) == 0) {
        scale_pane(arena, pane, kRowScale, keyboard);
    } else if (std::strncmp(name, "P_BtnBase_", 10) == 0) {
        scale_pane(arena, pane, kBaseScale, keyboard);
    }
    if (std::strncmp(name, "T_Btn_", 6) == 0 || std::strncmp(name, "T_L_", 4) == 0 ||
        std::strncmp(name, "T_R_", 4) == 0 || std::strncmp(name, "T_ZL_", 5) == 0 ||
        std::strncmp(name, "T_ZR_", 5) == 0) {
        char text[200];
        text_of(arena, pane, text, sizeof text);
        // Check saved table with pane_name validation and exact UTF-16 restore
        std::lock_guard lock(g_icons.mutex);
        const bool kb = g_icons.pack.load(std::memory_order_relaxed) == ICON_KEYBOARD ||
                        (g_icons.custom.load(std::memory_order_relaxed) &&
                         g_icons.pack_bindings.load(std::memory_order_relaxed));
        const bool custom = g_icons.custom.load(std::memory_order_relaxed) && !kb;
        int found_idx = -1;
        for (int i = 0; i < g_icons.nsaved; ++i) {
            if (g_icons.saved[i].pane != pane) continue;
            if (std::strcmp(g_icons.saved[i].pane_name, name) != 0) {
                g_icons.saved[i] = g_icons.saved[--g_icons.nsaved];
                --i;
                continue;
            }
            found_idx = i;
            break;
        }
        if (found_idx >= 0) {
            const int ctrl = g_icons.saved[found_idx].control;
            if (kb) {
                if (g_icons.custom.load(std::memory_order_relaxed) && control_art_locked(ctrl)) {
                    set_pane_text(arena, pane, "");
                    fit_label(arena, pane, 0);
                } else {
                    const std::string kn = key_name_for_control(ctrl);
                    set_pane_text(arena, pane, kn.c_str());
                    fit_label(arena, pane, static_cast<int>(kn.size()));
                }
            } else if (custom && control_art_locked(ctrl)) {
                set_pane_text(arena, pane, "");
                fit_label(arena, pane, 0);
            } else if (custom && pack_label_locked(ctrl) != nullptr) {
                const char *lbl = pack_label_locked(ctrl);
                set_pane_text(arena, pane, lbl);
                fit_label(arena, pane, static_cast<int>(std::strlen(lbl)));
            } else {
                // Exact UTF-16 restore (preserves 0xE046 etc. without UTF-8 expansion)
                set_pane_text_u16(arena, pane, g_icons.saved[found_idx].orig_u16,
                                  g_icons.saved[found_idx].orig_len);
                fit_label(arena, pane, static_cast<int>(g_icons.saved[found_idx].orig_len));
                g_icons.saved[found_idx] = g_icons.saved[--g_icons.nsaved];
            }
        } else if (kb || custom) {
            const int ctrl = label_control(text);
            if (ctrl >= 0) {
                const char *custom_lbl = nullptr;
                bool apply = true;
                if (custom) {
                    if (control_art_locked(ctrl)) custom_lbl = "";
                    else if ((custom_lbl = pack_label_locked(ctrl)) == nullptr) apply = false;
                }
                if (apply) {
                    if (g_icons.nsaved < static_cast<int>(std::size(g_icons.saved))) {
                        auto &sv = g_icons.saved[g_icons.nsaved++];
                        sv.pane = pane;
                        sv.control = ctrl;
                        std::memcpy(sv.pane_name, name, sizeof sv.pane_name);
                        sv.orig_len = 0;
                        if (guest_ok(arena, pane, 0x118)) {
                            const uint64_t buf = rd64(arena, pane + 0xd8);
                            const unsigned len = std::min<unsigned>(rd16(arena, pane + 0x112), 24u);
                            if (buf && guest_ok_align2(arena, buf, len * 2u)) {
                                for (unsigned k = 0; k < len; ++k) sv.orig_u16[k] = rd16(arena, buf + k * 2u);
                                sv.orig_len = static_cast<uint16_t>(len);
                            }
                        }
                    }
                    if (custom) {
                        set_pane_text(arena, pane, custom_lbl);
                        fit_label(arena, pane, static_cast<int>(std::strlen(custom_lbl)));
                    } else if (g_icons.custom.load(std::memory_order_relaxed) && control_art_locked(ctrl)) {
                        set_pane_text(arena, pane, "");
                        fit_label(arena, pane, 0);
                    } else {
                        const std::string kn = key_name_for_control(ctrl);
                        set_pane_text(arena, pane, kn.c_str());
                        fit_label(arena, pane, static_cast<int>(kn.size()));
                    }
                }
            }
        }
    }
    const uint64_t head = pane + 0x20;
    unsigned siblings = 0;
    for (uint64_t node = rd64(arena, head + 8);
         node != head && guest_ok(arena, node, 16) && siblings++ < static_cast<unsigned>(kMaxPanes);
         node = rd64(arena, node + 8)) {
        label_panes(arena, node - 8, depth + 1, keyboard);
    }
}

int shape_control(const char *nm) {
    if (std::strncmp(nm, "P_LBlack_", 9) == 0 || std::strncmp(nm, "P_L_", 4) == 0) return KBM_L;
    if (std::strncmp(nm, "P_RBlack_", 9) == 0 || std::strncmp(nm, "P_R_", 4) == 0) return KBM_R;
    if (std::strncmp(nm, "P_ZLBlack_", 10) == 0 || std::strncmp(nm, "P_ZL_", 5) == 0) return KBM_ZL;
    if (std::strncmp(nm, "P_ZRBlack_", 10) == 0 || std::strncmp(nm, "P_ZR_", 5) == 0) return KBM_ZR;
    return -1;
}

bool is_prompt_name(const char *nm) {
    return std::strncmp(nm, "P_BtnBase_", 10) == 0 || std::strncmp(nm, "P_BtnBlackBase_", 15) == 0 ||
           std::strncmp(nm, "P_L_", 4) == 0 || std::strncmp(nm, "P_LBlack_", 9) == 0 ||
           std::strncmp(nm, "P_R_", 4) == 0 || std::strncmp(nm, "P_RBlack_", 9) == 0 ||
           std::strncmp(nm, "P_ZL_", 5) == 0 || std::strncmp(nm, "P_ZLBlack_", 10) == 0 ||
           std::strncmp(nm, "P_ZR_", 5) == 0 || std::strncmp(nm, "P_ZRBlack_", 10) == 0;
}

int face_control_idx(const GuestArena &arena, uint64_t pane, int depth) {
    if (depth > 8 || !guest_ok(arena, pane, 0x30)) return -1;
    const uint64_t head = pane + 0x20;
    unsigned n = 0;
    char nm[25];
    for (uint64_t node = rd64(arena, head + 8);
         node != head && guest_ok(arena, node, 16) && n++ < 64;
         node = rd64(arena, node + 8)) {
        const uint64_t ch = node - 8;
        if (!pane_ok(arena, ch) || !(rd8(arena, ch + 0x58) & 1u)) continue;
        name_of(arena, ch, nm);
        if (std::strncmp(nm, "T_Btn_", 6) == 0) {
            const int idx = std::atoi(nm + 6);
            switch (idx) {
                case 0: return KBM_A;
                case 1: return KBM_B;
                case 2: return KBM_X;
                case 3: return KBM_Y;
                case 4: return KBM_PLUS;
                case 5: return KBM_MINUS;
                default: break;
            }
        }
        const int c = face_control_idx(arena, ch, depth + 1);
        if (c >= 0) return c;
    }
    return -1;
}

int face_control(const GuestArena &arena, uint64_t pane) {
    const uint64_t parent = rd64(arena, pane + 0x18);
    if (!parent || !guest_ok(arena, parent, 0x30)) return -1;
    return face_control_idx(arena, parent, 0);
}

int prompt_control_of(const GuestArena &arena, uint64_t pane) {
    if (!ui_icons_keys_active()) return -1;
    char nm[25];
    name_of(arena, pane, nm);
    if (std::strncmp(nm, "P_BtnBase_", 10) == 0 || std::strncmp(nm, "P_BtnBlackBase_", 15) == 0)
        return face_control(arena, pane);
    return shape_control(nm);
}

uint64_t find_desc_prefix(const GuestArena &arena, uint64_t pane, const char *prefix, int depth) {
    if (depth > 8 || !guest_ok(arena, pane + 0x20, 16)) return 0;
    const uint64_t head = pane + 0x20;
    unsigned n = 0;
    const size_t plen = std::strlen(prefix);
    char nm[25];
    for (uint64_t node = rd64(arena, head + 8);
         node != head && guest_ok(arena, node, 16) && n++ < 64;
         node = rd64(arena, node + 8)) {
        const uint64_t ch = node - 8;
        if (!pane_ok(arena, ch) || !(rd8(arena, ch + 0x58) & 1u)) continue;
        name_of(arena, ch, nm);
        if (std::strncmp(nm, prefix, plen) == 0) return ch;
        if (const uint64_t r = find_desc_prefix(arena, ch, prefix, depth + 1)) return r;
    }
    return 0;
}

uint64_t find_prompt_desc(const GuestArena &arena, uint64_t pane, int depth) {
    if (depth > 8 || !guest_ok(arena, pane + 0x20, 16)) return 0;
    const uint64_t head = pane + 0x20;
    unsigned n = 0;
    char nm[25];
    for (uint64_t node = rd64(arena, head + 8);
         node != head && guest_ok(arena, node, 16) && n++ < 64;
         node = rd64(arena, node + 8)) {
        const uint64_t ch = node - 8;
        if (!pane_ok(arena, ch) || !(rd8(arena, ch + 0x58) & 1u)) continue;
        name_of(arena, ch, nm);
        if (is_prompt_name(nm)) return ch;
        if (const uint64_t r = find_prompt_desc(arena, ch, depth + 1)) return r;
    }
    return 0;
}

uint64_t find_prompt_text_desc(const GuestArena &arena, uint64_t pane) {
    static constexpr const char *kNames[5] = {
        "N_BtnTextAnim_", "N_LTextAnim_", "N_RTextAnim_", "N_ZLTextAnim_", "N_ZRTextAnim_",
    };
    for (const char *nm : kNames) {
        if (const uint64_t r = find_desc_prefix(arena, pane, nm, 0)) return r;
    }
    return 0;
}

bool menu_shown_locked(uint64_t now) {
    if (g_ui.squid && now - g_ui.squid_ns < kShownNs) return true;
    for (const auto &r : g_ui.roots) {
        if (r.root && now - r.ns < kShownNs && (r.active_tab >= 0 || r.lobby_list)) return true;
    }
    return false;
}

const UiButton *button_find_locked(uint64_t pane, uint64_t now) {
    if (!pane) return nullptr;
    for (const auto &r : g_ui.roots) {
        if (!r.root || now - r.ns >= kShownNs) continue;
        for (unsigned i = 0; i < r.count; ++i) {
            if (r.buttons[i].pane == pane) return &r.buttons[i];
        }
    }
    return nullptr;
}

int root_active_tab_for_locked(uint64_t pane, uint64_t now) {
    for (const auto &r : g_ui.roots) {
        if (!r.root || now - r.ns >= kShownNs) continue;
        for (unsigned i = 0; i < r.count; ++i) {
            if (r.buttons[i].pane == pane) return r.active_tab;
        }
    }
    return -1;
}

uint64_t cursor_button_locked(uint64_t now) {
    if (!g_ui.squid || now - g_ui.squid_ns >= kShownNs) return 0;
    uint64_t best = 0;
    float best_d2 = kSquidNear * kSquidNear;
    for (const auto &r : g_ui.roots) {
        if (!r.root || now - r.ns >= kShownNs) continue;
        for (unsigned i = 0; i < r.count; ++i) {
            if (r.buttons[i].tab) continue;
            const float dx = r.buttons[i].center[0] - g_ui.squid_center[0];
            const float dy = r.buttons[i].center[1] - g_ui.squid_center[1];
            const float d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best = r.buttons[i].pane;
            }
        }
    }
    g_ui.focus = best;
    return best;
}

uint64_t button_at_locked(float lx, float ly, uint64_t now) {
    uint64_t best = 0;
    float best_area = 0.0f;
    for (const auto &r : g_ui.roots) {
        if (!r.root || now - r.ns >= kShownNs) continue;
        for (unsigned i = 0; i < r.count; ++i) {
            const auto &b = r.buttons[i];
            if (lx < b.box[0] || lx > b.box[2] || ly < b.box[1] || ly > b.box[3]) continue;
            const float area = (b.box[2] - b.box[0]) * (b.box[3] - b.box[1]);
            if (!best || area < best_area) {
                best = b.pane;
                best_area = area;
            }
        }
    }
    return best;
}

void nav_end_locked() {
    g_ui.nav.target = 0;
    g_ui.nav.confirm = false;
    g_ui.nav.steps = 0;
    g_ui.nav.failed[0] = g_ui.nav.failed[1] = false;
    g_ui.nav.press = 0;
    g_ui.nav.tab_from = -1;
}

void nav_step_locked(uint64_t now) {
    const UiButton *to = button_find_locked(g_ui.nav.target, now);
    if (!to) { nav_end_locked(); return; }
    if (to->tab) {
        const int cur = root_active_tab_for_locked(g_ui.nav.target, now);
        const int want = to->tab - 1;
        if (cur < 0 || cur == want || g_ui.nav.steps >= kMaxSteps) { nav_end_locked(); return; }
        if (g_ui.nav.steps > 0 && cur == g_ui.nav.tab_from) { nav_end_locked(); return; }
        g_ui.nav.tab_from = cur;
        g_ui.nav.press = (want > cur) ? kPadR : kPadL;
        g_ui.nav.steps++;
        g_ui.nav.until = now + kPressNs;
        g_ui.nav.settle = g_ui.nav.until + kSettleNs;
        return;
    }
    const uint64_t focus = cursor_button_locked(now);
    if (!focus) { nav_end_locked(); return; }
    if (focus == g_ui.nav.target) {
        if (!g_ui.nav.confirm) { nav_end_locked(); return; }
        g_ui.nav.press = kPadA;
        g_ui.nav.until = now + kPressNs;
        g_ui.nav.settle = g_ui.nav.until + kSettleNs;
        return;
    }
    if (g_ui.nav.steps >= kMaxSteps) { nav_end_locked(); return; }
    if (g_ui.nav.steps > 0 && focus == g_ui.nav.from) g_ui.nav.failed[g_ui.nav.axis] = true;
    else g_ui.nav.failed[0] = g_ui.nav.failed[1] = false;
    const UiButton *from = button_find_locked(focus, now);
    if (!from) { nav_end_locked(); return; }
    const float dx = to->center[0] - from->center[0];
    const float dy = to->center[1] - from->center[1];
    bool across = std::fabs(dx) > std::fabs(dy);
    if (g_ui.nav.failed[across ? 0 : 1]) across = !across;
    if (g_ui.nav.failed[across ? 0 : 1] || (across ? std::fabs(dx) : std::fabs(dy)) < 1.0f) {
        nav_end_locked();
        return;
    }
    g_ui.nav.axis = across ? 0 : 1;
    g_ui.nav.press = across ? (dx > 0.0f ? kPadRight : kPadLeft) : (dy > 0.0f ? kPadUp : kPadDown);
    g_ui.nav.from = focus;
    g_ui.nav.steps++;
    g_ui.nav.until = now + kPressNs;
    g_ui.nav.settle = g_ui.nav.until + kSettleNs;
}

void nav_start_locked(uint64_t target, bool confirm, uint64_t now) {
    if (g_ui.nav.target != target) {
        g_ui.nav.steps = 0;
        g_ui.nav.failed[0] = g_ui.nav.failed[1] = false;
        g_ui.nav.settle = g_ui.nav.press ? now + kSettleNs : 0;
        g_ui.nav.press = 0;
    }
    g_ui.nav.target = target;
    g_ui.nav.confirm = confirm;
}

} // namespace

// ---------- Public API ----------

std::string ui_icons_short_key_name(std::string_view binding_spec) {
    static constexpr std::pair<const char *, const char *> kShortMap[] = {
        {"Left Shift", "LSHFT"},   {"Right Shift", "RSHFT"}, {"Space", "SPC"},
        {"Mouse Left", "M1"},      {"Mouse Right", "M2"},    {"Mouse Middle", "M3"},
        {"Mouse X1", "M4"},        {"Mouse X2", "M5"},       {"Wheel Up", "WUP"},
        {"Wheel Down", "WDN"},     {"Left Ctrl", "LCTL"},    {"Right Ctrl", "RCTL"},
        {"Left Alt", "LALT"},      {"Right Alt", "RALT"},    {"Escape", "ESC"},
        {"Enter", "ENT"},          {"Return", "ENT"},        {"Keypad Enter", "ENT"},
        {"Tab", "TAB"},            {"Backspace", "BS"},
        {"Caps Lock", "CAPS"},     {"CapsLock", "CAPS"},
        {"-", "MINUS"},            {"=", "PLUS"},            {";", "SEMIC"},
        {"/", "SLASH"},            {"`", "TILDE"},           {"*", "ASTER"},
        {"'", "QUOTA"},            {"?", "QUEST"},
    };
    const auto comma = binding_spec.find(',');
    std::string_view first = (comma == std::string_view::npos) ? binding_spec : binding_spec.substr(0, comma);
    while (!first.empty() && first.front() == ' ') first.remove_prefix(1);
    while (!first.empty() && first.back() == ' ') first.remove_suffix(1);
    if (first.empty() || first == "None") return "----";
    for (const auto &[full, sh] : kShortMap) {
        if (first == full) return sh;
    }
    std::string out;
    out.reserve(5);
    for (size_t i = 0; i < first.size() && i < 5; ++i) {
        char c = first[i];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        out.push_back(c);
    }
    return out;
}

UiIconPackSummary ui_icons_inspect_pack(const std::filesystem::path &pack_dir) {
    UiIconPackSummary s{};
    std::vector<PackGlyph> glyphs;
    std::vector<PackWidget> widgets;
    std::vector<PackLabel> labels;
    std::vector<PackKey> keys;
    std::vector<PackArt> arts;
    s.loaded = parse_pack_dir(pack_dir, glyphs, widgets, labels, keys, arts,
                              s.labels_keyboard, s.buttons_pad);
    s.glyphs = static_cast<int>(glyphs.size());
    s.widgets = static_cast<int>(widgets.size());
    s.labels = static_cast<int>(labels.size());
    s.keys = static_cast<int>(keys.size());
    s.arts = static_cast<int>(arts.size());
    return s;
}

void ui_icons_init(const std::filesystem::path &work_dir, std::string_view title_id) {
    static constexpr const char *kStyleNames[4] = {"nintendo", "ps5", "xbox", "keyboard"};
    std::lock_guard lock(g_icons.mutex);
    g_icons.work_dir = work_dir;
    g_icons.title_id = std::string(title_id);
    g_icons.follow_style = -1;
    g_icons.manual_style = -1;
    g_icons.last_menu_layer = global_kbm_input().menu_active();

    // Discard any stale live-swap request file left over from launcher edits before boot;
    // startup icon selection comes from the .ini / environment settings below.
    if (!g_icons.work_dir.empty() && !g_icons.title_id.empty()) {
        std::error_code ec;
        std::filesystem::remove(g_icons.work_dir / (g_icons.title_id + ".icon-pack"), ec);
    }

    const auto &s = global_kbm_input().settings();
    g_icons.follow_enabled.store(s.icon_pack_follow, std::memory_order_relaxed);
    g_icons.ready.store(true, std::memory_order_release);

    if (!s.icon_pack_custom.empty() && load_pack_locked(s.icon_pack_custom)) {
        set_custom_locked(nullptr);
        if (s.icon_pack_follow) {
            g_icons.manual_style = global_kbm_input().active_icon_style();
        }
    } else if (!s.icon_pack_follow && s.icon_pack >= 0 && s.icon_pack < ICON_PACK_COUNT &&
               load_pack_locked(kStyleNames[s.icon_pack])) {
        set_custom_locked(nullptr);
    } else {
        set_pack_locked(nullptr, s.icon_pack);
    }
    std::cerr << "[icons] initialized (pack=" << s.icon_pack
              << " custom='" << s.icon_pack_custom
              << "' follow=" << (s.icon_pack_follow ? 1 : 0)
              << " dir='" << work_dir.string() << "')\n";
}

void ui_icons_on_texture_init(HorizonBoot &host, uint64_t tex_guest_addr, const NvnTexture &tex,
                              const uint8_t *packaged_src, size_t size) {
    if (!g_icons.ready.load(std::memory_order_acquire)) return;
    const auto &d = tex.state.description;

    if (is_widget_texture(d)) {
        std::lock_guard lock(g_icons.mutex);
        if (!track_size_locked(static_cast<int>(d.width), static_cast<int>(d.height))) return;
        const int n = g_icons.nwidgets.load(std::memory_order_relaxed);
        int idx = -1;
        for (int i = 0; i < n; ++i) {
            if (g_icons.widgets[i].guest_addr == tex_guest_addr) { idx = i; break; }
        }
        const bool is_new = (idx < 0);
        if (is_new) {
            if (n >= static_cast<int>(kKeyMax)) return;
            idx = n;
        }
        const size_t bytes = widget_bytes(static_cast<int>(d.width), static_cast<int>(d.height));
        auto &tw = g_icons.widgets[idx];
        if (!is_new && !tw.orig_blocks.empty()) {
            g_icons.orig_widget_bytes -= std::min(g_icons.orig_widget_bytes, tw.orig_blocks.size());
            tw.orig_blocks.clear();
        }
        if (g_icons.orig_widget_bytes + bytes > kMaxOrigWidgetBytes) return;

        tw.guest_addr = tex_guest_addr;
        tw.tex = tex;
        tw.w = static_cast<int>(d.width);
        tw.h = static_cast<int>(d.height);
        tw.id.store(0, std::memory_order_relaxed);

        // Capture original linear ASTC blocks (either from packaged_src or texture storage)
        std::vector<uint8_t> raw_storage;
        const uint8_t *src_ptr = packaged_src;
        if (!src_ptr && tex.address && tex.layout.size) {
            raw_storage.resize(static_cast<size_t>(tex.layout.size));
            if (host.virtual_memory.download(host.arena, tex.address, raw_storage))
                src_ptr = raw_storage.data();
        }
        if (src_ptr) {
            const size_t bw = (static_cast<size_t>(d.width) + 3u) / 4u;
            tw.orig_blocks.resize(bytes);
            if (nvn_deswizzle(&d, 0, 0, src_ptr, tw.orig_blocks.data(), bw * 16u) == 0) {
                g_icons.orig_widget_bytes += bytes;
            } else {
                tw.orig_blocks.clear();
            }
        }
        if (is_new) g_icons.nwidgets.store(n + 1, std::memory_order_release);
        g_icons.widgets_pending.store(true, std::memory_order_release);
        return;
    }

    if (is_font_sheet(d)) {
        std::lock_guard lock(g_icons.mutex);
        g_icons.font_guest_addr = tex_guest_addr;
        g_icons.font_tex = tex;
        g_icons.font_captured = false;
        g_icons.need_initial = true;
        if (packaged_src && size >= tex.layout.layer_size) {
            g_icons.font_orig_layer0.resize(1024u * 1024u * kBpp);
            if (nvn_deswizzle(&d, 0, 0, packaged_src, g_icons.font_orig_layer0.data(), 1024u * kBpp) == 0) {
                g_icons.font_captured = true;
                upload_font_sheet_locked(host);
            }
        }
        std::cerr << "[icons] captured GambitPic font texture at 0x" << std::hex << tex_guest_addr
                  << std::dec << (g_icons.font_captured ? " (packaged)\n" : " (deferred)\n");
    }
}

void ui_icons_on_texture_finalize(uint64_t tex_guest_addr) {
    if (!tex_guest_addr || !g_icons.ready.load(std::memory_order_acquire)) return;
    std::lock_guard lock(g_icons.mutex);
    if (g_icons.font_guest_addr == tex_guest_addr) {
        g_icons.font_guest_addr = 0;
        g_icons.font_captured = false;
        g_icons.need_initial = false;
    }
    int n = g_icons.nwidgets.load(std::memory_order_relaxed);
    bool removed = false;
    for (int i = 0; i < n; ) {
        if (g_icons.widgets[i].guest_addr == tex_guest_addr) {
            g_icons.orig_widget_bytes -= std::min(g_icons.orig_widget_bytes, g_icons.widgets[i].orig_blocks.size());
            const int last = n - 1;
            if (i != last) {
                g_icons.widgets[i].guest_addr = g_icons.widgets[last].guest_addr;
                g_icons.widgets[i].tex = g_icons.widgets[last].tex;
                g_icons.widgets[i].w = g_icons.widgets[last].w;
                g_icons.widgets[i].h = g_icons.widgets[last].h;
                g_icons.widgets[i].orig_blocks = std::move(g_icons.widgets[last].orig_blocks);
                g_icons.widgets[i].id.store(g_icons.widgets[last].id.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
            }
            g_icons.widgets[last].guest_addr = 0;
            g_icons.widgets[last].orig_blocks.clear();
            g_icons.widgets[last].id.store(0, std::memory_order_relaxed);
            --n;
            removed = true;
        } else {
            ++i;
        }
    }
    if (removed) {
        g_icons.nwidgets.store(n, std::memory_order_release);
        assign_slots_locked();
    }
}

void ui_icons_on_pool_finalize(uint64_t pool_guest_addr) {
    if (!pool_guest_addr || !g_icons.ready.load(std::memory_order_acquire)) return;
    bool evicted_widgets = false;
    {
        std::lock_guard lock(g_icons.mutex);
        if (g_icons.font_guest_addr && g_icons.font_tex.state.pool == pool_guest_addr) {
            g_icons.font_guest_addr = 0;
            g_icons.font_captured = false;
            g_icons.need_initial = false;
        }
        int n = g_icons.nwidgets.load(std::memory_order_relaxed);
        for (int i = 0; i < n; ) {
            if (g_icons.widgets[i].tex.state.pool == pool_guest_addr) {
                g_icons.orig_widget_bytes -= std::min(g_icons.orig_widget_bytes, g_icons.widgets[i].orig_blocks.size());
                const int last = n - 1;
                if (i != last) {
                    g_icons.widgets[i].guest_addr = g_icons.widgets[last].guest_addr;
                    g_icons.widgets[i].tex = g_icons.widgets[last].tex;
                    g_icons.widgets[i].w = g_icons.widgets[last].w;
                    g_icons.widgets[i].h = g_icons.widgets[last].h;
                    g_icons.widgets[i].orig_blocks = std::move(g_icons.widgets[last].orig_blocks);
                    g_icons.widgets[i].id.store(g_icons.widgets[last].id.load(std::memory_order_relaxed),
                                                std::memory_order_relaxed);
                }
                g_icons.widgets[last].guest_addr = 0;
                g_icons.widgets[last].orig_blocks.clear();
                g_icons.widgets[last].id.store(0, std::memory_order_relaxed);
                --n;
                evicted_widgets = true;
            } else {
                ++i;
            }
        }
        if (evicted_widgets) {
            g_icons.nwidgets.store(n, std::memory_order_release);
            assign_slots_locked();
            g_icons.nsaved = 0;
        }
    }
    if (evicted_widgets) {
        std::lock_guard ui_lock(g_ui.mutex);
        g_ui.nscales = 0;
    }
}

void ui_icons_on_texture_registered(uint64_t tex_guest_addr, const NvnTexture &tex, uint32_t id) {
    if (!g_icons.ready.load(std::memory_order_acquire) || !id) return;
    const auto &d = tex.state.description;
    if (d.format != kKeyFmt || d.width != kKeyW || d.height != kKeyH) return;
    const int n = g_icons.nwidgets.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        if (g_icons.widgets[i].guest_addr == tex_guest_addr) {
            g_icons.widgets[i].id.store(id, std::memory_order_relaxed);
        }
    }
    const unsigned slot = g_icons.nprompt_ids.fetch_add(1, std::memory_order_relaxed) & 1023u;
    g_icons.prompt_ids[slot].store(id, std::memory_order_relaxed);
}

bool ui_icons_keys_active() {
    if (!g_icons.ready.load(std::memory_order_relaxed)) return false;
    std::lock_guard lock(g_icons.mutex);
    return !g_icons.pack_keys.empty() || !g_icons.pack_arts.empty();
}

void ui_icons_set_prompt(int control) {
    g_icons.prompt_control.store(control, std::memory_order_relaxed);
}

bool ui_icons_prompt_active() {
    return g_icons.prompt_control.load(std::memory_order_relaxed) >= 0 && ui_icons_keys_active();
}

uint64_t ui_icons_bind_handle(uint64_t handle) {
    const int c = g_icons.prompt_control.load(std::memory_order_relaxed);
    if (c < 0) return handle;
    if (!g_icons.ready.load(std::memory_order_relaxed)) return handle;
    const uint32_t id = static_cast<uint32_t>(handle & 0xfffffu);
    if (!id || !is_prompt_id(id)) return handle;

    int tex_idx = -1;
    {
        std::lock_guard lock(g_icons.mutex);
        if (c >= g_icons.nslot.load(std::memory_order_relaxed)) return handle;
        if (!control_art_locked(c)) return handle;
        tex_idx = g_icons.slot_tex[c];
    }
    if (tex_idx < 0 || tex_idx >= static_cast<int>(kKeyMax)) return handle;
    const uint32_t slot = g_icons.widgets[tex_idx].id.load(std::memory_order_relaxed);
    if (!slot) return handle;
    return (handle & ~uint64_t(0xfffffu)) | slot;
}

void ui_icons_bind_handles(uint64_t *handles, int count) {
    if (g_icons.prompt_control.load(std::memory_order_relaxed) < 0) return;
    for (int i = 0; i < count; ++i) handles[i] = ui_icons_bind_handle(handles[i]);
}

bool ui_icons_keyboard_active() {
    if (!g_icons.ready.load(std::memory_order_relaxed)) return false;
    if (g_icons.pack.load(std::memory_order_relaxed) == ICON_KEYBOARD) return true;
    std::lock_guard lock(g_icons.mutex);
    return g_icons.custom.load(std::memory_order_relaxed) &&
           (g_icons.pack_bindings.load(std::memory_order_relaxed) ||
            pack_widget_locked(static_cast<int>(kKeyW), static_cast<int>(kKeyH)) != nullptr);
}

bool ui_icons_labels_active() {
    if (!g_icons.ready.load(std::memory_order_relaxed)) return g_icons.nsaved > 0;
    return g_icons.pack.load(std::memory_order_relaxed) == ICON_KEYBOARD ||
           g_icons.custom.load(std::memory_order_relaxed) ||
           g_icons.nsaved > 0;
}

int ui_icons_key_width(int control) {
    if (control < 0 || control >= 10) return 0;
    std::lock_guard lock(g_icons.mutex);
    if (g_icons.pack_arts.empty()) return 0;
    const std::string name = key_name_for_control(control);
    for (const auto &pa : g_icons.pack_arts) {
        if (pa.name == name) return pa.w;
    }
    return 0;
}

const char *ui_icons_label(uint64_t pane, const char *text) {
    if (!g_icons.ready.load(std::memory_order_relaxed)) return nullptr;
    std::lock_guard lock(g_icons.mutex);
    const bool kb = g_icons.pack.load(std::memory_order_relaxed) == ICON_KEYBOARD ||
                    (g_icons.custom.load(std::memory_order_relaxed) &&
                     g_icons.pack_bindings.load(std::memory_order_relaxed));
    const bool custom = g_icons.custom.load(std::memory_order_relaxed) && !kb;

    for (int i = 0; i < g_icons.nsaved; ++i) {
        if (g_icons.saved[i].pane != pane) continue;
        if (kb) {
            if (g_icons.custom.load(std::memory_order_relaxed) && control_art_locked(g_icons.saved[i].control)) {
                g_icons.label_buf[0] = '\0';
                return g_icons.label_buf;
            }
            const std::string kn = key_name_for_control(g_icons.saved[i].control);
            std::snprintf(g_icons.label_buf, sizeof g_icons.label_buf, "%s", kn.c_str());
            return g_icons.label_buf;
        }
        if (custom && control_art_locked(g_icons.saved[i].control)) {
            g_icons.label_buf[0] = '\0';
            return g_icons.label_buf;
        }
        if (custom) {
            if (const char *lbl = pack_label_locked(g_icons.saved[i].control)) {
                std::snprintf(g_icons.label_buf, sizeof g_icons.label_buf, "%s", lbl);
                return g_icons.label_buf;
            }
        }
        g_icons.label_buf[0] = '\0';
        g_icons.saved[i] = g_icons.saved[--g_icons.nsaved];
        return g_icons.label_buf;
    }

    if (!kb && !custom) return nullptr;
    const int control = label_control(text);
    if (control < 0) return nullptr;
    const char *custom_lbl = nullptr;
    if (custom) {
        if (control_art_locked(control)) custom_lbl = "";
        else if ((custom_lbl = pack_label_locked(control)) == nullptr) return nullptr;
    }
    if (g_icons.nsaved < static_cast<int>(std::size(g_icons.saved))) {
        g_icons.saved[g_icons.nsaved].pane = pane;
        g_icons.saved[g_icons.nsaved].control = control;
        g_icons.saved[g_icons.nsaved].orig_len = 0;
        g_icons.nsaved++;
    }
    if (custom) {
        std::snprintf(g_icons.label_buf, sizeof g_icons.label_buf, "%s", custom_lbl);
        return g_icons.label_buf;
    }
    if (g_icons.custom.load(std::memory_order_relaxed) && control_art_locked(control)) {
        g_icons.label_buf[0] = '\0';
        return g_icons.label_buf;
    }
    const std::string kn = key_name_for_control(control);
    std::snprintf(g_icons.label_buf, sizeof g_icons.label_buf, "%s", kn.c_str());
    return g_icons.label_buf;
}

void ui_icons_tick(HorizonBoot &host) {
    if (!g_icons.ready.load(std::memory_order_acquire)) return;
    std::lock_guard lock(g_icons.mutex);

    // Deferred font sheet capture if the game filled the texture after nvnTextureInitialize
    if (g_icons.font_guest_addr && !g_icons.font_captured && pool_still_live(host, g_icons.font_tex) &&
        g_icons.font_tex.layout.layer_size) {
        std::vector<uint8_t> raw(static_cast<size_t>(g_icons.font_tex.layout.layer_size));
        if (host.virtual_memory.download(host.arena, g_icons.font_tex.address, raw)) {
            bool any_nonzero = false;
            for (size_t i = 0; i < raw.size(); i += 64) {
                if (raw[i] != 0) { any_nonzero = true; break; }
            }
            if (any_nonzero) {
                g_icons.font_orig_layer0.resize(1024u * 1024u * kBpp);
                if (nvn_deswizzle(&g_icons.font_tex.state.description, 0, 0, raw.data(),
                                  g_icons.font_orig_layer0.data(), 1024u * kBpp) == 0) {
                    g_icons.font_captured = true;
                    g_icons.need_initial = true;
                }
            }
        }
    }

    // Poll launcher hot-swap request file (<workDir>/<titleId>.icon-pack)
    if (!g_icons.work_dir.empty() && !g_icons.title_id.empty()) {
        const auto req_path = g_icons.work_dir / (g_icons.title_id + ".icon-pack");
        std::ifstream f(req_path);
        if (f) {
            std::string value;
            std::getline(f, value);
            f.close();
            std::error_code ec;
            std::filesystem::remove(req_path, ec);
            while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' '))
                value.pop_back();
            if (value.starts_with("follow:")) {
                const bool on = value.size() > 7 && value[7] != '0';
                g_icons.follow_enabled.store(on, std::memory_order_relaxed);
                g_icons.follow_style = -1;
                g_icons.manual_style = -1;
            } else if (value.starts_with("force:")) {
                g_icons.follow_enabled.store(false, std::memory_order_relaxed);
                g_icons.manual_style = -1;
                apply_request_locked(host, std::string_view(value).substr(6));
            } else if (!value.empty()) {
                g_icons.manual_style = global_kbm_input().active_icon_style();
                apply_request_locked(host, value);
            }
        }
    }

    // Automatic controller / keyboard style following
    if (g_icons.follow_enabled.load(std::memory_order_relaxed)) {
        const int style = global_kbm_input().active_icon_style();
        if (style >= 0) {
            if (g_icons.manual_style >= 0) {
                if (style != g_icons.manual_style) {
                    g_icons.manual_style = -1;
                }
            }
            if (g_icons.manual_style < 0 && style != g_icons.follow_style) {
                g_icons.follow_style = style;
                apply_style_locked(host, style);
            }
        }
    }

    // Swap keyboard button icon textures when transitioning between Gameplay and Menu layers.
    const bool menu_layer = global_kbm_input().menu_active();
    if (menu_layer != g_icons.last_menu_layer) {
        g_icons.last_menu_layer = menu_layer;
        const bool uses_kbm_bindings =
            (g_icons.pack.load(std::memory_order_relaxed) == ICON_KEYBOARD) ||
            (g_icons.custom.load(std::memory_order_relaxed) &&
             !g_icons.pack_buttons_pad.load(std::memory_order_relaxed));
        if (uses_kbm_bindings) {
            upload_font_sheet_locked(host);
            apply_widgets_locked(host);
        }
    }

    if (g_icons.need_initial && g_icons.font_captured) {
        g_icons.need_initial = false;
        upload_font_sheet_locked(host);
    }

    if (g_icons.widgets_pending.exchange(false, std::memory_order_acq_rel)) {
        apply_widgets_locked(host);
    }
}

void ui_layout_draw_hook(Ctx *context, uint64_t orig_addr) {
    auto &host = *static_cast<HorizonBoot *>(context->rt);
    auto &arena = host.arena;
    const uint64_t layout = context->x[0];
    const uint64_t root = guest_ok(arena, layout, 0x20) ? rd64(arena, layout + 0x18) : 0;
    const uint64_t now = monotonic_ns();

    bool menu_up = false;
    {
        std::lock_guard lock(g_ui.mutex);
        if (root && pane_ok(arena, root)) {
            int cursor_budget = 512;
            uint64_t cursor = pane_seen(arena, root) ? child_named(arena, root, "L_Cursor_", 9) : 0;
            if (!cursor && pane_seen(arena, root))
                cursor = descendant_named(arena, root, "L_Cursor_", 9, true, 0, cursor_budget);
            const uint64_t dummy = cursor ? child_named(arena, cursor, "N_Dummy_00", 11) : 0;
            int tab_budget = 512;
            const uint64_t tab_bar = pane_seen(arena, root)
                                         ? descendant_named(arena, root, "N_Tab_00", 9, true, 0, tab_budget)
                                         : 0;
            int i = 0, oldest = 0;
            for (; i < kRoots; ++i) {
                if (g_ui.roots[i].root == root) break;
                if (g_ui.roots[i].ns < g_ui.roots[oldest].ns) oldest = i;
            }
            if (i == kRoots) {
                i = oldest;
                g_ui.roots[i].count = 0;
            }
            g_ui.roots[i].root = root;
            g_ui.roots[i].ns = now;
            g_ui.roots[i].active_tab = -1;
            g_ui.roots[i].lobby_list = pane_seen(arena, root) && lobby_list_shown(arena, root);
            if (dummy) {
                g_ui.squid = dummy;
                center_of(arena, dummy, g_ui.squid_center);
                if (std::isfinite(g_ui.squid_center[0]) && std::isfinite(g_ui.squid_center[1]))
                    g_ui.squid_ns = now;
                g_ui.roots[i].count = 0;
            } else if (pane_seen(arena, root) && (tab_bar || now - g_ui.squid_ns < kLookNs)) {
                int budget = 8000;
                g_ui.roots[i].count = 0;
                find_buttons(arena, root, 0, budget, g_ui.roots[i].count, g_ui.roots[i].buttons);
                if (tab_bar)
                    g_ui.roots[i].active_tab = xmenu_active_tab(arena, root, g_ui.roots[i].buttons,
                                                                g_ui.roots[i].count);
            } else {
                g_ui.roots[i].count = 0;
            }
        }
        menu_up = menu_shown_locked(now);
        global_kbm_input().set_menu_active(menu_up, now);

        if (root && (ui_icons_labels_active() || g_ui.nscales > 0)) {
            label_panes(arena, root, 0, ui_icons_keyboard_active());
        }
    }

    if (orig_addr) call_original(context, orig_addr);
}

void ui_pane_draw_hook(Ctx *context, uint64_t orig_addr) {
    auto &host = *static_cast<HorizonBoot *>(context->rt);
    auto &arena = host.arena;
    const uint64_t self = context->x[0];
    int control = -1;
    bool wide = false;
    uint64_t base = 0, text = 0;
    float ww = 0.0f, bx = 0.0f, tx = 0.0f;

    if (ui_icons_keys_active() && guest_ok(arena, self, 0xc8)) {
        char nm[25];
        name_of(arena, self, nm);
        if (std::strncmp(nm, "W_", 2) == 0) {
            base = find_prompt_desc(arena, self, 0);
            if (base) {
                const int c = prompt_control_of(arena, base);
                const int w = (c >= 0) ? ui_icons_key_width(c) : -1;
                if (w > 46) {
                    const float d = static_cast<float>(w - 46) * 0.5f;
                    ww = rdf32(arena, self + 0x50);
                    bx = rdf32(arena, base + 0x30);
                    wrf32(arena, self + 0x50, ww + d * 1.5f);
                    wrf32(arena, base + 0x30, bx - d);
                    text = find_prompt_text_desc(arena, self);
                    if (text) {
                        tx = rdf32(arena, text + 0x30);
                        wrf32(arena, text + 0x30, tx - d * 1.5f);
                    }
                    wide = true;
                }
            }
        } else {
            control = prompt_control_of(arena, self);
            if (control >= 0) ui_icons_set_prompt(control);
        }
    }

    if (orig_addr) call_original(context, orig_addr);

    if (wide) {
        wrf32(arena, self + 0x50, ww);
        wrf32(arena, base + 0x30, bx);
        if (text) wrf32(arena, text + 0x30, tx);
    }
    if (control >= 0) ui_icons_set_prompt(-1);
}

uint64_t ui_menu_pointer_buttons(float nx, float ny, bool inside, bool click_down, uint64_t now_ns) {
    if (!global_kbm_input().settings().mouse_in_menus) return 0;
    std::lock_guard lock(g_ui.mutex);
    if (!menu_shown_locked(now_ns)) {
        g_ui.focus = 0;
        nav_end_locked();
        g_ui.nav.prev_click = click_down;
        return 0;
    }
    const bool click = click_down && !g_ui.nav.prev_click;
    g_ui.nav.prev_click = click_down;
    if (!inside) {
        nav_end_locked();
        g_ui.nav.hovered = 0;
        return 0;
    }

    // Convert normalized [0..1] top-left window coords to Splatoon 3 ui2d 1920x1080 center-origin y-up
    const float lx = (nx - 0.5f) * 1920.0f;
    const float ly = (0.5f - ny) * 1080.0f;
    const bool moved = std::fabs(lx - g_ui.nav.last_x) > 1.0f || std::fabs(ly - g_ui.nav.last_y) > 1.0f;
    g_ui.nav.last_x = lx;
    g_ui.nav.last_y = ly;

    const uint64_t focus = cursor_button_locked(now_ns);
    const uint64_t hovered = (moved || click) ? button_at_locked(lx, ly, now_ns) : g_ui.nav.hovered;

    if (g_ui.nav.press == kPadA && focus != g_ui.nav.target) nav_end_locked();
    if (click && !hovered) nav_end_locked();
    if (click && hovered) {
        if (hovered == focus && !g_ui.nav.target) {
            g_ui.nav.target = hovered;
            g_ui.nav.confirm = true;
            g_ui.nav.settle = 0;
        } else {
            nav_start_locked(hovered, true, now_ns);
        }
    } else if (moved && hovered && hovered != g_ui.nav.hovered && hovered != focus && !g_ui.nav.confirm) {
        const auto *hb = button_find_locked(hovered, now_ns);
        if (hb && !hb->tab) nav_start_locked(hovered, false, now_ns);
    }
    if (moved) g_ui.nav.hovered = hovered;

    uint64_t out = 0;
    if (g_ui.nav.target) {
        if (g_ui.nav.press && now_ns < g_ui.nav.until) {
            out = g_ui.nav.press;
        } else if (now_ns >= g_ui.nav.settle) {
            if (g_ui.nav.press == kPadA) nav_end_locked();
            else nav_step_locked(now_ns);
            if (g_ui.nav.target && now_ns < g_ui.nav.until) out = g_ui.nav.press;
        }
    }
    return out;
}

} // namespace pc_aot
