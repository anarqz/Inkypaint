// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cpu.h"
#include "horizon_boot.h"
#include "kbm_input.h"
#include "nvn_guest.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace pc_aot {

// Dynamic controller/keyboard button icon system & Splatoon 3 nn::ui2d hooks
// (ported from upstream Inkypaint ui-keybind-dynamic-update + main).

void ui_icons_init(const std::filesystem::path &work_dir, std::string_view title_id);

// Called from nvn_window_present once per frame: polls <titleId>.icon-pack requests,
// auto-follows the active input device, and flushes pending font/widget uploads.
void ui_icons_tick(HorizonBoot &host);

// Called from nvnTextureInitialize after texture layout & address are validated.
// Captures the font sheet (1024x1024x2 RGBA8) or ASTC 0x87 widget textures and
// uploads patched font bytes when packaged_src is supplied.
void ui_icons_on_texture_init(HorizonBoot &host, uint64_t tex_guest_addr, const NvnTexture &tex,
                              const uint8_t *packaged_src, size_t size);

// Called from nvnTextureFinalize and nvnMemoryPoolFinalize to evict finalized
// textures so scene transitions never write into freed/reused memory pools.
void ui_icons_on_texture_finalize(uint64_t tex_guest_addr);
void ui_icons_on_pool_finalize(uint64_t pool_guest_addr);

// Called from nvnTexturePoolRegisterTexture for non-image textures.
void ui_icons_on_texture_registered(uint64_t tex_guest_addr, const NvnTexture &tex, uint32_t id);

// Query / bind hooks used by nvn_command.cpp during prompt base draws.
bool ui_icons_keys_active();
bool ui_icons_prompt_active();
void ui_icons_set_prompt(int control);
uint64_t ui_icons_bind_handle(uint64_t handle);
void ui_icons_bind_handles(uint64_t *handles, int count);

// Label / sizing helpers for nn::ui2d::Layout::Draw & Pane::Draw.
bool ui_icons_labels_active();
bool ui_icons_keyboard_active();
const char *ui_icons_label(uint64_t pane, const char *text);
int ui_icons_key_width(int control);

// Splatoon 3 nn::ui2d hooks (called from run_module.cpp overrides).
void ui_layout_draw_hook(Ctx *context, uint64_t orig_addr);
void ui_pane_draw_hook(Ctx *context, uint64_t orig_addr);

// Mouse-in-menus directional navigation (returns Npad button bits to OR into KBM pad).
uint64_t ui_menu_pointer_buttons(float nx, float ny, bool inside, bool click_down, uint64_t now_ns);

// Unit-testable pack parser & key short-name helper.
struct UiIconPackSummary {
    bool loaded = false;
    int glyphs = 0;
    int keys = 0;
    int arts = 0;
    int widgets = 0;
    int labels = 0;
    bool labels_keyboard = false;
    bool buttons_pad = false;
};
UiIconPackSummary ui_icons_inspect_pack(const std::filesystem::path &pack_dir);
std::string ui_icons_short_key_name(std::string_view binding_spec);

} // namespace pc_aot
