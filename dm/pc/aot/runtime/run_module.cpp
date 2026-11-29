// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_sink.h"
#include "startup.h"
#include "nvn_boot.h"
#ifdef INKYPAINT_AOT_VULKAN
#include "../../vulkan/engine.h"
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#else
#include <csignal>
#endif

using pc_aot::GuestArena;

struct CompiledModule {
    std::string_view name;
    uint64_t &base;
    const FnEntry *table;
    const size_t &table_size;
    const char *id;
};
#include "run_modules.inc"

namespace {
std::string read_nacp_title(const std::filesystem::path &nacp_path) {
    std::ifstream f(nacp_path, std::ios::binary);
    if (!f) return {};
    // NACP starts with 16 language entries of 0x300 bytes each (0x200 title + 0x100 publisher).
    std::array<char, 0x200> buf{};
    for (int lang = 0; lang < 16; ++lang) {
        f.seekg(static_cast<std::streamoff>(lang) * 0x300, std::ios::beg);
        if (!f.read(buf.data(), static_cast<std::streamsize>(buf.size()))) break;
        size_t len = 0;
        while (len < buf.size() && buf[len] != '\0') ++len;
        if (len > 0) return std::string(buf.data(), len);
    }
    return {};
}

uint64_t hex(std::string_view text) {
    if (text.starts_with("0x")) text.remove_prefix(2);
    uint64_t value{};
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value, 16);
    if (result.ec != std::errc{} || result.ptr != end) throw std::invalid_argument("Expected a hexadecimal integer");
    return value;
}

const CompiledModule *find_module(std::string_view name) {
    for (const auto &module : compiled_modules) {
        if (module.name == name) return &module;
    }
    return nullptr;
}

uint64_t module_address(const GuestArena &arena, const CompiledModule &module, uint64_t offset) {
    if (offset >= arena.bytes().size() - module.base ||
        arena.query(module.base + offset).address != module.base)
        throw std::runtime_error("AOT entry outside its module");
    return module.base + offset;
}

// The same initializers are taken over in nxnative's hle_sdkinit.c.
// Their individual service interfaces are dispatched separately.
void initialize_service(Ctx *) {}

// The macOS graphics host records the application's pool, then routes NVN
// through its own driver entry points. The PC host owns its Vulkan resources.
void initialize_graphics(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    std::lock_guard lock(horizon.mutex);
    horizon.graphics_pool = pc_aot::HorizonBoot::GraphicsPool{context->x[0], context->x[1]};
    std::cerr << "PC graphics pool registered (" << std::dec << context->x[1] << " bytes)\n";
}

void finalize_graphics(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    std::lock_guard lock(horizon.mutex);
    horizon.graphics_pool.reset();
}

void check_graphics(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    std::lock_guard lock(horizon.mutex);
    if (!horizon.graphics_pool)
        throw std::runtime_error("nv::InitCheck called before graphics initialization");
}

// VI passes opaque objects between SDK and NVN calls. These are guest
// tokens, so the x86-64 process never exposes native pointers to the guest.
constexpr uint64_t Display = 0x100;
constexpr uint64_t Layer = 0x108;
constexpr uint64_t Window = 0x110;

void vi_object(Ctx *context, uint64_t object) {
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    auto output = horizon.arena.writable(context->x[0], sizeof object);
    if (output.empty()) throw std::runtime_error("Invalid VI output address");
    std::memcpy(output.data(), &object, sizeof object);
    context->x[0] = 0;
}

void open_default_display(Ctx *context) { vi_object(context, Display); }

void create_layer(Ctx *context) {
    if (context->x[1] != Display) throw std::runtime_error("Invalid VI display");
    vi_object(context, Layer);
}

void get_native_window(Ctx *context) {
    if (context->x[1] != Layer) throw std::runtime_error("Invalid VI layer");
    vi_object(context, Window);
}

void get_display_vsync_event(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    if (context->x[1] != Display) throw std::runtime_error("Invalid VI display");
    if (!horizon.attach_readable_event)
        throw std::runtime_error("The guest SDK's event attachment function is unavailable");
    const auto handle = horizon.create_vsync_event();
    if (!handle) {
        context->x[0] = 0xce01; // OutOfResource
        return;
    }
    context->x[1] = handle;
    context->x[2] = 1; // SDK takes ownership of the native handle.
    context->x[3] = 1; // AutoClear, as in nn::vi::GetDisplayVsyncEvent.
    call_indirect(context, horizon.attach_readable_event);
    context->x[0] = 0;
}

void oe_active_time(Ctx *context) {
    static const auto start = std::chrono::steady_clock::now();
    context->x[0] = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
}
void oe_pop_notification(Ctx *context) { context->x[0] = 0; }
void oe_pseudo_device_id(Ctx *context) {
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    const uint64_t uuid[2] = {0x494e4b595041494eull, 0x504356554c4b414eull};
    auto out = horizon.arena.writable(context->x[0], sizeof uuid);
    if (!out.empty()) std::memcpy(out.data(), uuid, sizeof uuid);
}
void get_applet_resource_user_id(Ctx *context) { context->x[0] = 0x0100000000001000ull; }

// Match the native oe notification switch behavior. The PC event loop can
// consult these once it starts dispatching window and performance changes.
void enable_operation_notifications(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    std::lock_guard lock(horizon.mutex);
    horizon.operation_notifications = (context->x[0] & 0xff) != 0;
}
void enable_performance_notifications(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    std::lock_guard lock(horizon.mutex);
    horizon.performance_notifications = (context->x[0] & 0xff) != 0;
}

// Match the native host's file-backed launch parameters. A regular single
// program launch has no parameter, and each explicit parameter is read once.
void pop_launch_parameter(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    const uint64_t count_address = context->x[0];
    context->x[0] = 0;
    auto count = horizon.arena.writable(count_address, sizeof(uint64_t));
    if (count_address && count.empty()) return;
    if (!count.empty()) std::memset(count.data(), 0, count.size());
    const auto *path = std::getenv("DM_LAUNCH_PARAM");
    if (!path || !*path || horizon.launch_parameter_popped.exchange(true)) return;
    const auto size = context->x[2];
    auto data = horizon.arena.writable(context->x[1], size);
    if (data.empty() || size > uint64_t(std::numeric_limits<std::streamsize>::max())) return;
    std::ifstream file(path, std::ios::binary);
    if (!file) return;
    file.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(size));
    const uint64_t read = file.gcount();
    if (!count.empty()) std::memcpy(count.data(), &read, sizeof read);
    context->x[0] = read != 0;
}

void get_desired_language(Ctx *context) {
    const auto *configured = std::getenv("DM_LANG");
    const std::string_view language = configured && *configured ? configured : "en-US";
    uint64_t code = 0;
    std::memcpy(&code, language.data(), std::min(language.size(), sizeof code - 1));
    context->x[0] = code;
}

void get_display_version(Ctx *context) {
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    auto output = horizon.arena.writable(context->x[0], 16);
    if (output.empty()) throw std::runtime_error("GetDisplayVersion received an invalid guest destination");
    std::fill(output.begin(), output.end(), 0);
    std::memcpy(output.data(), horizon.display_version.data(),
                std::min(horizon.display_version.size(), output.size() - 1));
}

void get_operation_mode(Ctx *context) {
    context->x[0] = static_cast<pc_aot::HorizonBoot *>(context->rt)->operation_mode;
}

void get_performance_mode(Ctx *context) {
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    context->x[0] = horizon.performance_boost ? 1 : horizon.operation_mode;
}

void get_focus_state(Ctx *context) {
    // The bring-up runner starts active, as the native host does.
    context->x[0] = 1;
}

void set_focus_mode(Ctx *context) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(context->rt);
    std::lock_guard lock(horizon.mutex);
    horizon.focus_mode = static_cast<int32_t>(context->x[0]);
}

struct SeadProjectionHooks {
    uint64_t vtbl_persp = 0;
    uint64_t vtbl_ortho = 0;
    uint64_t vtbl_frustum = 0;
    uint64_t persp_get_aspect = 0;
    uint64_t persp_get_offset = 0;
    uint64_t persp_update_mtx = 0;
    uint64_t persp_screen_to_cam = 0;
    uint64_t ortho_get_offset = 0;
    uint64_t ortho_update_mtx = 0;
    uint64_t frustum_get_offset = 0;
    uint64_t frustum_update_mtx = 0;
    uint64_t proj_update_dev_mtx = 0;
    uint64_t display_buffer_init = 0;
    uint64_t mgr_factory_create = 0;
    uint64_t dyn_tex_alloc_config = 0;
};
SeadProjectionHooks g_sead_hooks{};

inline bool is_16x9_aspect(float a) {
    return a >= 1.70f && a <= 1.85f;
}

inline float active_render_aspect(const pc_aot::HorizonBoot &horizon) {
    return horizon.backing_render_w > 1920u
        ? horizon.render_aspect.load(std::memory_order_relaxed)
        : horizon.window_aspect.load(std::memory_order_relaxed);
}

void hook_display_buffer_init(Ctx *c) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const uint64_t self = c->x[0];
    horizon.display_buffer_addr.store(self, std::memory_order_release);
    if (horizon.backing_render_w > 1920u && self) {
        const float cur_w = ld<float>(self + 8);
        const float cur_h = ld<float>(self + 12);
        if (std::fabs(cur_w - 1920.0f) < 1.0f && std::fabs(cur_h - 1080.0f) < 1.0f) {
            st<float>(self + 8, static_cast<float>(horizon.backing_render_w));
            st<float>(self + 12, static_cast<float>(horizon.backing_render_h));
            if (horizon.game_framework_bss) {
                const uint64_t fw = ld<uint64_t>(horizon.game_framework_bss);
                if (fw && !horizon.arena.writable(fw + 156, 8).empty() &&
                    ld<uint32_t>(fw + 156) == 1920u && ld<uint32_t>(fw + 160) == 1080u) {
                    st<uint32_t>(fw + 156, horizon.backing_render_w);
                    st<uint32_t>(fw + 160, horizon.backing_render_h);
                }
            }
            std::cerr << "[PC Aspect] DisplayBufferNvn backing allocated at "
                      << horizon.backing_render_w << "x" << horizon.backing_render_h << "\n";
        }
    }
    call_original(c, g_sead_hooks.display_buffer_init);
    horizon.sync_dynamic_resolution();
}

void hook_mgr_factory_create(Ctx *c) {
    call_original(c, g_sead_hooks.mgr_factory_create);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const uint64_t ret = c->x[0];
    if (horizon.backing_render_w > 1920u && ret && !horizon.arena.writable(ret + 3208, 16).empty()) {
        if (ld<uint32_t>(ret + 3208) == 1920u && ld<uint32_t>(ret + 3212) == 1080u &&
            ld<uint32_t>(ret + 3216) == 1280u && ld<uint32_t>(ret + 3220) == 720u) {
            st<uint32_t>(ret + 3208, horizon.backing_render_w);
            st<uint32_t>(ret + 3212, horizon.backing_render_h);
            std::cerr << "[PC Aspect] gsys docked backing set to "
                      << horizon.backing_render_w << "x" << horizon.backing_render_h << "\n";
        }
    }
}

void hook_dyn_tex_alloc_config(Ctx *c) {
    const uint64_t arg = c->x[1];
    call_original(c, g_sead_hooks.dyn_tex_alloc_config);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.backing_render_w > 1920u && arg && !horizon.arena.writable(arg + 168, 8).empty()) {
        const uint64_t cur = ld<uint64_t>(arg + 168);
        if (cur >= 0x4000000ull && cur <= 0x20000000ull) {
            const double scale = (static_cast<double>(horizon.backing_render_w) *
                                  static_cast<double>(horizon.backing_render_h)) / (1920.0 * 1080.0);
            constexpr uint64_t kAlign = 16ull * 1024 * 1024;
            const uint64_t scaled = (static_cast<uint64_t>(std::ceil(static_cast<double>(cur) * scale)) + kAlign - 1) & ~(kAlign - 1);
            if (scaled > cur) {
                st<uint64_t>(arg + 168, scaled);
                std::cerr << "[PC Aspect] DynamicTextureAllocator pool scaled "
                          << (cur >> 20) << " MB -> " << (scaled >> 20) << " MB\n";
            }
        }
    }
}

void hook_persp_get_aspect(Ctx *c) {
    call_original(c, g_sead_hooks.persp_get_aspect);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.aspect_mode.load(std::memory_order_relaxed) != 1u) return;
    const float a = c->v[0].f[0];
    if (is_16x9_aspect(a))
        c->v[0] = V128::f32(active_render_aspect(horizon));
}

void hook_persp_get_offset(Ctx *c) {
    const uint64_t self = c->x[0];
    call_original(c, g_sead_hooks.persp_get_offset);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const float fovy_tan = ld<float>(self + 0xac);
    const float a = ld<float>(self + 0xb0);
    if (!is_16x9_aspect(a) || std::fabs(fovy_tan) <= 1e-6f) return;
    const float target = horizon.aspect_mode.load(std::memory_order_relaxed) == 1u ? active_render_aspect(horizon) : a;
    const float want_m0 = 1.0f / (fovy_tan * target);
    const float cur_m0 = ld<float>(self + 0x0c);
    if (std::fabs(cur_m0 - want_m0) > std::fabs(want_m0) * 0.005f)
        st<uint8_t>(self + 8, 1);
}

void hook_persp_update_mtx(Ctx *c) {
    const uint64_t self = c->x[0];
    const uint64_t mtx = c->x[1];
    call_original(c, g_sead_hooks.persp_update_mtx);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.aspect_mode.load(std::memory_order_relaxed) != 1u) return;
    const float a = ld<float>(self + 0xb0);
    if (!is_16x9_aspect(a)) return;
    const float live = active_render_aspect(horizon);
    if (std::fabs(live - a) / a > 0.005f)
        st<float>(mtx + 0x00, ld<float>(mtx + 0x00) * (a / live));
}

void hook_persp_screen_to_cam(Ctx *c) {
    const uint64_t self = c->x[0];
    const uint64_t dst = c->x[1];
    call_original(c, g_sead_hooks.persp_screen_to_cam);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.aspect_mode.load(std::memory_order_relaxed) != 1u) return;
    const float a = ld<float>(self + 0xb0);
    if (!is_16x9_aspect(a)) return;
    const float live = active_render_aspect(horizon);
    if (std::fabs(live - a) / a > 0.005f)
        st<float>(dst + 0x00, ld<float>(dst + 0x00) * (live / a));
}

void hook_frustum_get_offset(Ctx *c) {
    const uint64_t self = c->x[0];
    call_original(c, g_sead_hooks.frustum_get_offset);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const float near_z = ld<float>(self + 0x98);
    const float top = ld<float>(self + 0xa0), bottom = ld<float>(self + 0xa4);
    const float left = ld<float>(self + 0xa8), right = ld<float>(self + 0xac);
    const float h = std::fabs(top - bottom), w = std::fabs(right - left);
    if (h <= 1e-6f || w <= 1e-6f) return;
    const float ar = w / h;
    if (!is_16x9_aspect(ar)) return;
    const float target = horizon.aspect_mode.load(std::memory_order_relaxed) == 1u ? active_render_aspect(horizon) : ar;
    const float want_m0 = (2.0f * near_z / (right - left)) * (ar / target);
    const float cur_m0 = ld<float>(self + 0x0c);
    if (std::fabs(cur_m0 - want_m0) > std::fabs(want_m0) * 0.005f)
        st<uint8_t>(self + 8, 1);
}

void hook_frustum_update_mtx(Ctx *c) {
    const uint64_t self = c->x[0];
    const uint64_t mtx = c->x[1];
    call_original(c, g_sead_hooks.frustum_update_mtx);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.aspect_mode.load(std::memory_order_relaxed) != 1u) return;
    const float top = ld<float>(self + 0xa0), bottom = ld<float>(self + 0xa4);
    const float left = ld<float>(self + 0xa8), right = ld<float>(self + 0xac);
    const float h = std::fabs(top - bottom), w = std::fabs(right - left);
    if (h <= 1e-6f) return;
    const float ar = w / h;
    if (!is_16x9_aspect(ar)) return;
    const float live = active_render_aspect(horizon);
    if (std::fabs(live - ar) / ar > 0.005f)
        st<float>(mtx + 0x00, ld<float>(mtx + 0x00) * (ar / live));
}

void hook_ortho_get_offset(Ctx *c) {
    const uint64_t self = c->x[0];
    call_original(c, g_sead_hooks.ortho_get_offset);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const float top = ld<float>(self + 0xa0), bottom = ld<float>(self + 0xa4);
    const float left = ld<float>(self + 0xa8), right = ld<float>(self + 0xac);
    const float w = std::fabs(right - left), h = std::fabs(top - bottom);
    if (w < 600.0f || h <= 1.0f) return;
    const float ar = w / h;
    if (!is_16x9_aspect(ar)) return;
    float sx = 1.0f, sy = 1.0f;
    if (horizon.aspect_mode.load(std::memory_order_relaxed) == 1u) {
        const float live = active_render_aspect(horizon);
        if (live > ar * 1.005f) sx = ar / live;
        else if (live < ar * 0.995f) sy = live / ar;
    }
    const float want_m0 = (2.0f / (right - left)) * sx;
    const float want_m5 = (2.0f / (top - bottom)) * sy;
    const float cur_m0 = ld<float>(self + 0x0c);
    const float cur_m5 = ld<float>(self + 0x20);
    if (std::fabs(cur_m0 - want_m0) > std::fabs(want_m0) * 0.005f ||
        std::fabs(cur_m5 - want_m5) > std::fabs(want_m5) * 0.005f)
        st<uint8_t>(self + 8, 1);
}

void hook_ortho_update_mtx(Ctx *c) {
    const uint64_t self = c->x[0];
    const uint64_t mtx = c->x[1];
    call_original(c, g_sead_hooks.ortho_update_mtx);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.aspect_mode.load(std::memory_order_relaxed) != 1u) return;
    const float top = ld<float>(self + 0xa0), bottom = ld<float>(self + 0xa4);
    const float left = ld<float>(self + 0xa8), right = ld<float>(self + 0xac);
    const float w = std::fabs(right - left), h = std::fabs(top - bottom);
    // Keep 16:9 UI canvases (e.g. 1920x1080 / 1280x720) unstretched at 16:9 centered;
    // ignore unit [-1, 1] fullscreen post-process quads and square shadow/ink ortho projections.
    if (w < 600.0f || h <= 1.0f) return;
    const float ar = w / h;
    if (!is_16x9_aspect(ar)) return;
    const float live = active_render_aspect(horizon);
    if (live > ar * 1.005f) {
        const float sx = ar / live;
        st<float>(mtx + 0x00, ld<float>(mtx + 0x00) * sx);
        st<float>(mtx + 0x0c, ld<float>(mtx + 0x0c) * sx);
    } else if (live < ar * 0.995f) {
        const float sy = live / ar;
        st<float>(mtx + 0x14, ld<float>(mtx + 0x14) * sy);
        st<float>(mtx + 0x1c, ld<float>(mtx + 0x1c) * sy);
    }
}

void hook_proj_update_dev_mtx(Ctx *c) {
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.aspect_mode.load(std::memory_order_relaxed) == 1u) {
        const uint64_t self = c->x[0];
        const uint64_t src = c->x[2];
        const uint64_t vt = ld<uint64_t>(self);
        const float live = active_render_aspect(horizon);
        if (vt == g_sead_hooks.vtbl_persp) {
            const float fovy_tan = ld<float>(self + 0xac);
            const float a = ld<float>(self + 0xb0);
            if (is_16x9_aspect(a) && std::fabs(fovy_tan) > 1e-6f && std::fabs(live - a) / a > 0.005f) {
                const float orig_m0 = 1.0f / (fovy_tan * a);
                const float cur_m0 = ld<float>(src + 0x00);
                if (std::fabs(cur_m0 - orig_m0) <= std::fabs(orig_m0) * 0.02f)
                    st<float>(src + 0x00, cur_m0 * (a / live));
            }
        } else if (vt == g_sead_hooks.vtbl_frustum) {
            const float near_z = ld<float>(self + 0x98);
            const float top = ld<float>(self + 0xa0), bottom = ld<float>(self + 0xa4);
            const float left = ld<float>(self + 0xa8), right = ld<float>(self + 0xac);
            const float h = std::fabs(top - bottom), w = std::fabs(right - left);
            if (h > 1e-6f && w > 1e-6f) {
                const float ar = w / h;
                if (is_16x9_aspect(ar) && std::fabs(live - ar) / ar > 0.005f) {
                    const float orig_m0 = 2.0f * near_z / (right - left);
                    const float cur_m0 = ld<float>(src + 0x00);
                    if (std::fabs(cur_m0 - orig_m0) <= std::fabs(orig_m0) * 0.02f)
                        st<float>(src + 0x00, cur_m0 * (ar / live));
                }
            }
        } else if (vt == g_sead_hooks.vtbl_ortho) {
            const float top = ld<float>(self + 0xa0), bottom = ld<float>(self + 0xa4);
            const float left = ld<float>(self + 0xa8), right = ld<float>(self + 0xac);
            const float w = std::fabs(right - left), h = std::fabs(top - bottom);
            if (w >= 600.0f && h > 1.0f) {
                const float ar = w / h;
                if (is_16x9_aspect(ar)) {
                    const float orig_m0 = 2.0f / (right - left);
                    const float orig_m5 = 2.0f / (top - bottom);
                    const float cur_m0 = ld<float>(src + 0x00);
                    const float cur_m5 = ld<float>(src + 0x14);
                    if (live > ar * 1.005f && std::fabs(cur_m0 - orig_m0) <= std::fabs(orig_m0) * 0.02f) {
                        const float sx = ar / live;
                        st<float>(src + 0x00, cur_m0 * sx);
                        st<float>(src + 0x0c, ld<float>(src + 0x0c) * sx);
                    } else if (live < ar * 0.995f && std::fabs(cur_m5 - orig_m5) <= std::fabs(orig_m5) * 0.02f) {
                        const float sy = live / ar;
                        st<float>(src + 0x14, cur_m5 * sy);
                        st<float>(src + 0x1c, ld<float>(src + 0x1c) * sy);
                    }
                }
            }
        }
    }
    call_original(c, g_sead_hooks.proj_update_dev_mtx);
}

void install_sead_aspect_hooks(const GuestArena &arena, pc_aot::GuestRuntime &runtime,
                               pc_aot::HorizonBoot &horizon, uint64_t main_base) {
    const auto region = arena.query(main_base);
    if (region.state != GuestArena::State::CodeData || region.size < 0x10000) return;
    const auto bytes = arena.readable_prefix(main_base, region.size);
    if (bytes.size() < 0x10000) return;

    auto resolve_ptr = [&](uint64_t raw) -> uint64_t {
        if (raw >= main_base && raw < main_base + bytes.size()) return raw;
        if (raw > 0 && raw < bytes.size()) return main_base + raw;
        return 0;
    };
    auto read_u64 = [&](size_t off) -> uint64_t {
        uint64_t v = 0;
        if (off + 8 <= bytes.size()) std::memcpy(&v, bytes.data() + off, 8);
        return v;
    };
    auto read_u32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        if (off + 4 <= bytes.size()) std::memcpy(&v, bytes.data() + off, 4);
        return v;
    };
    auto decode_adrp_ldr_got = [&](size_t adrp_off, size_t ldr_off) -> uint64_t {
        const uint32_t op1 = read_u32(adrp_off);
        const uint32_t op2 = read_u32(ldr_off);
        if ((op1 & 0x9f000000u) != 0x90000000u || (op2 & 0xffc00000u) != 0xf9400000u) return 0;
        const uint32_t rd1 = op1 & 0x1fu;
        const uint32_t rn2 = (op2 >> 5) & 0x1fu;
        if (rd1 != rn2) return 0;
        int64_t imm = static_cast<int64_t>((((op1 >> 5) & 0x7ffffu) << 2) | ((op1 >> 29) & 0x3u));
        if (imm & (1LL << 20)) imm -= (1LL << 21);
        const int64_t slot_off = static_cast<int64_t>(adrp_off & ~size_t(0xfff)) + (imm << 12) +
                                 static_cast<int64_t>(((op2 >> 10) & 0xfffu) * 8u);
        if (slot_off < 0 || static_cast<size_t>(slot_off) + 8 > bytes.size()) return 0;
        return resolve_ptr(read_u64(static_cast<size_t>(slot_off)));
    };

    // 1. Locate sead::PerspectiveProjection's contiguous 4-getter signature:
    //    getNear (+0x98), getFar (+0x9c), getFovy (+0xa0), getAspect (+0xb0).
    constexpr uint32_t kSig[8] = {
        0xbd409800u, 0xd65f03c0u,
        0xbd409c00u, 0xd65f03c0u,
        0xbd40a000u, 0xd65f03c0u,
        0xbd40b000u, 0xd65f03c0u,
    };
    uint64_t get_near_off = UINT64_MAX;
    for (size_t off = 0; off + sizeof(kSig) <= bytes.size(); off += 4) {
        if (std::memcmp(bytes.data() + off, kSig, sizeof(kSig)) == 0) {
            get_near_off = static_cast<uint64_t>(off);
            break;
        }
    }
    if (get_near_off != UINT64_MAX) {
        const uint64_t get_near_abs = main_base + get_near_off;
        size_t vtbl_persp_off = 0;
        for (size_t off = 32; off + 14 * 8 <= bytes.size(); off += 8) {
            const uint64_t q = read_u64(off);
            if (q == get_near_abs || q == get_near_off) {
                const uint64_t q_asp = resolve_ptr(read_u64(off + 24));
                if (q_asp == get_near_abs + 24) {
                    vtbl_persp_off = off - 32;
                    break;
                }
            }
        }
        if (vtbl_persp_off) {
            g_sead_hooks.vtbl_persp = main_base + vtbl_persp_off;
            g_sead_hooks.persp_get_aspect = resolve_ptr(read_u64(vtbl_persp_off + 7 * 8));
            g_sead_hooks.persp_get_offset = resolve_ptr(read_u64(vtbl_persp_off + 8 * 8));
            g_sead_hooks.persp_update_mtx = resolve_ptr(read_u64(vtbl_persp_off + 11 * 8));
            g_sead_hooks.proj_update_dev_mtx = resolve_ptr(read_u64(vtbl_persp_off + 12 * 8));
            g_sead_hooks.persp_screen_to_cam = resolve_ptr(read_u64(vtbl_persp_off + 13 * 8));

            // Scan neighboring vtables within +/- 0x400 bytes for Ortho (type=1) and Frustum (type=0, != Persp).
            const size_t scan_lo = vtbl_persp_off > 0x400 ? (vtbl_persp_off - 0x400) : 0;
            const size_t scan_hi = std::min(bytes.size() - 14 * 8, vtbl_persp_off + 0x400);
            for (size_t off = scan_lo; off <= scan_hi; off += 8) {
                if (off == vtbl_persp_off) continue;
                if (resolve_ptr(read_u64(off + 12 * 8)) != g_sead_hooks.proj_update_dev_mtx) continue;
                const uint64_t gn = resolve_ptr(read_u64(off + 4 * 8));
                const uint64_t gt = resolve_ptr(read_u64(off + 10 * 8));
                if (!gn || !gt) continue;
                const size_t gn_off = static_cast<size_t>(gn - main_base);
                const size_t gt_off = static_cast<size_t>(gt - main_base);
                if (read_u32(gn_off) != 0xbd409800u || read_u32(gn_off + 4) != 0xd65f03c0u) continue;
                if (read_u32(gt_off + 4) != 0xd65f03c0u) continue;
                const uint32_t gt_op = read_u32(gt_off);
                if (gt_op == 0x52800020u && !g_sead_hooks.vtbl_ortho) { // mov w0, #1; ret (Ortho)
                    g_sead_hooks.vtbl_ortho = main_base + off;
                    g_sead_hooks.ortho_get_offset = resolve_ptr(read_u64(off + 8 * 8));
                    g_sead_hooks.ortho_update_mtx = resolve_ptr(read_u64(off + 11 * 8));
                } else if ((gt_op == 0x2a1f03e0u || gt_op == 0x52800000u) && !g_sead_hooks.vtbl_frustum) {
                    // mov w0, wzr; ret (FrustumProjection shares type=0 with PerspectiveProjection)
                    g_sead_hooks.vtbl_frustum = main_base + off;
                    g_sead_hooks.frustum_get_offset = resolve_ptr(read_u64(off + 8 * 8));
                    g_sead_hooks.frustum_update_mtx = resolve_ptr(read_u64(off + 11 * 8));
                }
            }
        }
    }

    // 2. Locate true native-aspect render buffer hooks and live resolution globals in main.img.
    const size_t text_scan_limit = std::min<size_t>(bytes.size(), 0x5000000u);
    for (size_t off = 0; off + 28 <= text_scan_limit; off += 4) {
        const uint32_t op0 = read_u32(off);
        // 2a. sead::DisplayBufferNvn::initialize: stp w8, w9, [sp, #8]; ldrb w19, [x20, #81]; cmp w19, #3
        if (!g_sead_hooks.display_buffer_init && op0 == 0x290127e8u &&
            read_u32(off + 4) == 0x39414693u && read_u32(off + 8) == 0x71000e7fu) {
            for (size_t back = off; back > 0 && off - back <= 0x100; back -= 4) {
                if (read_u32(back) == 0x6db923e9u) { // stp d9, d8, [sp, #-112]!
                    g_sead_hooks.display_buffer_init = main_base + back;
                    break;
                }
            }
        }
        // 2b. GameFrameworkNx::sInstance BSS pointer (near CreateArg 1080 + movk 1920<<32)
        if (!horizon.game_framework_bss && (op0 & 0xffffffe0u) == 0x52808700u) {
            bool has_1920 = false;
            for (size_t j = off + 4; j < std::min(text_scan_limit, off + 64); j += 4) {
                if ((read_u32(j) & 0xffffffe0u) == 0xf2c0f000u) { has_1920 = true; break; }
            }
            if (has_1920) {
                for (size_t j = off + 64; j + 16 < std::min(text_scan_limit, off + 0x320); j += 4) {
                    if (read_u32(j) == 0xf9000113u) { // str x19, [x8]
                        for (size_t a = j - 4; a > off && j - a <= 40; a -= 4) {
                            if ((read_u32(a) & 0x9f00001fu) == 0x90000008u) { // adrp x8, ...
                                for (size_t l = a + 4; l < j; l += 4) {
                                    if (const uint64_t bss = decode_adrp_ldr_got(a, l)) {
                                        horizon.game_framework_bss = bss;
                                        break;
                                    }
                                }
                                if (horizon.game_framework_bss) break;
                            }
                        }
                        if (horizon.game_framework_bss) break;
                    }
                }
            }
        }
        // 2c. Lp::Sys::MgrFactory::createMgr (docked 1920x1080 + handheld 1280x720 table)
        if (!g_sead_hooks.mgr_factory_create && op0 == 0xd280f008u && read_u32(off + 4) == 0xf2c08708u &&
            read_u32(off + 12) == 0xd280a008u && read_u32(off + 16) == 0xf2c05a08u) {
            for (size_t back = off; back > 0 && off - back <= 0x1000; back -= 4) {
                const uint32_t bop = read_u32(back);
                if (bop == 0xd65f03c0u || bop == 0x00000000u) {
                    g_sead_hooks.mgr_factory_create = main_base + back + 4;
                    break;
                }
            }
        }
        // 2d. DynamicTextureAllocator GPU pool size config (0x500000 + 0x8000000)
        if (!g_sead_hooks.dyn_tex_alloc_config && op0 == 0x52a00a08u) {
            for (size_t j = off + 4; j < std::min(text_scan_limit, off + 96); j += 4) {
                if (read_u32(j) == 0x52a10008u) {
                    for (size_t back = off; back > 0 && off - back <= 0x80; back -= 4) {
                        if (read_u32(back) == 0xd10103ffu) { // sub sp, sp, #64
                            g_sead_hooks.dyn_tex_alloc_config = main_base + back;
                            break;
                        }
                    }
                    break;
                }
            }
        }
        // 2e. GfxMgr::sInstance BSS pointer (near str x?, [xR, #904] + mDisplayBuffer->mCropDirty=1)
        if (!horizon.gfxmgr_instance_bss && (op0 & 0xfffffc00u) == 0x39014800u &&
            (read_u32(off + 4) & 0xfffffc1fu) == 0xf805401fu &&
            (read_u32(off + 8) & 0xffff8000u) == 0x290b8000u) {
            for (size_t back = off - 4; back > 0 && off - back <= 24; back -= 4) {
                const uint32_t sop = read_u32(back);
                // str x?, [xR, #904] (imm12 = 904 / 8 = 113)
                if ((sop & 0xffc00000u) == 0xf9000000u && ((sop >> 10) & 0xfffu) == 904u / 8u) {
                    const uint32_t reg = (sop >> 5) & 0x1fu;
                    for (size_t a = back - 4; a > 0 && back - a <= 64; a -= 4) {
                        if ((read_u32(a) & 0x9f00001fu) == (0x90000000u | reg)) {
                            for (size_t l = a + 4; l < back; l += 4) {
                                if ((read_u32(l) & 0x1fu) == reg) {
                                    if (const uint64_t bss = decode_adrp_ldr_got(a, l)) {
                                        horizon.gfxmgr_instance_bss = bss;
                                        break;
                                    }
                                }
                            }
                            if (horizon.gfxmgr_instance_bss) break;
                        }
                    }
                    break;
                }
            }
        }
    }

    if (g_sead_hooks.persp_get_aspect) runtime.register_override(g_sead_hooks.persp_get_aspect, hook_persp_get_aspect);
    if (g_sead_hooks.persp_get_offset) runtime.register_override(g_sead_hooks.persp_get_offset, hook_persp_get_offset);
    if (g_sead_hooks.persp_update_mtx) runtime.register_override(g_sead_hooks.persp_update_mtx, hook_persp_update_mtx);
    if (g_sead_hooks.persp_screen_to_cam) runtime.register_override(g_sead_hooks.persp_screen_to_cam, hook_persp_screen_to_cam);
    if (g_sead_hooks.ortho_get_offset) runtime.register_override(g_sead_hooks.ortho_get_offset, hook_ortho_get_offset);
    if (g_sead_hooks.ortho_update_mtx) runtime.register_override(g_sead_hooks.ortho_update_mtx, hook_ortho_update_mtx);
    if (g_sead_hooks.frustum_get_offset) runtime.register_override(g_sead_hooks.frustum_get_offset, hook_frustum_get_offset);
    if (g_sead_hooks.frustum_update_mtx) runtime.register_override(g_sead_hooks.frustum_update_mtx, hook_frustum_update_mtx);
    if (g_sead_hooks.proj_update_dev_mtx) runtime.register_override(g_sead_hooks.proj_update_dev_mtx, hook_proj_update_dev_mtx);
    if (g_sead_hooks.display_buffer_init) runtime.register_override(g_sead_hooks.display_buffer_init, hook_display_buffer_init);
    if (g_sead_hooks.mgr_factory_create) runtime.register_override(g_sead_hooks.mgr_factory_create, hook_mgr_factory_create);
    if (g_sead_hooks.dyn_tex_alloc_config) runtime.register_override(g_sead_hooks.dyn_tex_alloc_config, hook_dyn_tex_alloc_config);

    // Only activate widened backing buffers if all three native resolution hooks were located cleanly.
    if (!(g_sead_hooks.display_buffer_init && g_sead_hooks.mgr_factory_create &&
          g_sead_hooks.dyn_tex_alloc_config && horizon.gfxmgr_instance_bss)) {
        horizon.backing_render_w = 1920;
        horizon.backing_render_h = 1080;
    }

    std::cerr << "[PC Aspect] hooks installed (persp=0x" << std::hex << g_sead_hooks.persp_update_mtx
              << ", ortho=0x" << g_sead_hooks.ortho_update_mtx
              << ", frustum=0x" << g_sead_hooks.frustum_update_mtx
              << ", dispInit=0x" << g_sead_hooks.display_buffer_init
              << ", mgrCreate=0x" << g_sead_hooks.mgr_factory_create
              << ", dynTex=0x" << g_sead_hooks.dyn_tex_alloc_config
              << ", gfxMgrBss=0x" << horizon.gfxmgr_instance_bss
              << ", fwBss=0x" << horizon.game_framework_bss
              << ", backing=" << std::dec << horizon.backing_render_w << "x" << horizon.backing_render_h << ")\n";
}

void load_linked(const std::filesystem::path &directory, GuestArena &arena, pc_aot::GuestRuntime &runtime) {
    std::ifstream manifest(directory / "modules.tsv");
    if (!manifest) throw std::runtime_error("Could not open the linked module manifest");
    std::string line;
    size_t registered = 0;
    while (std::getline(manifest, line)) {
        std::istringstream row(line);
        std::string name, base, size, id, extra;
        if (!(row >> name >> base >> size >> id) || row >> extra)
            throw std::invalid_argument("Invalid linked module manifest row");
        if (name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
            throw std::invalid_argument("Invalid linked module name");
        const auto address = hex(base);
        const auto bytes = hex(size);
        arena.map_image(address, bytes, directory / (name + ".img"));
        if (const auto *module = find_module(name)) {
            if (id != module->id)
                throw std::invalid_argument("Linked module differs from the recompiled build: " + name);
            runtime.register_image(address, bytes, {module->table, module->table_size}, module->base);
            ++registered;
        }
    }
    if (!manifest.eof() || registered != std::size(compiled_modules)) throw std::runtime_error("Incomplete linked module manifest");
}
}


int main(int argc, char **argv) {
#ifndef _WIN32
    // Prevent OpenSSL / socket writes to peer-closed sockets from silently killing the process with SIGPIPE.
    std::signal(SIGPIPE, SIG_IGN);
#endif
    try {
        if (argc < 3 || argc > 11)
            throw std::invalid_argument("Usage: inkypaint-aot-run <linked directory> <--boot|module+hex offset> [x0..x7, hex]");
        const bool boot = std::string_view(argv[2]) == "--boot";
        if (boot && argc > 4) throw std::invalid_argument("Use --boot with an optional nxnative game.tsv");
        constexpr uint64_t stack_start = 0x10000, stack_size = 0x10000;
        GuestArena arena(1ull << 39);
        pc_aot::GuestRuntime runtime(arena.bytes(), pc_aot::HorizonBoot::service,
                                    pc_aot::HorizonBoot::yield);
        load_linked(argv[1], arena, runtime);
        Ctx context{};
        pc_aot::HorizonBoot horizon{arena};
        horizon.threads.attach_main(context);
        context.rt = &horizon;
        if (boot) {
#ifdef _WIN32
            // Presentation and audio both sleep against sub-16 ms deadlines.
            struct TimerResolution {
                bool active = timeBeginPeriod(1) == TIMERR_NOERROR;
                ~TimerResolution() { if (active) timeEndPeriod(1); }
            } timer_resolution;
#endif
            if (const auto *romfs = std::getenv("DM_ROMFS")) horizon.romfs.set_image(romfs);
            const auto *main_module = find_module("main");
            if (argc == 4) {
                horizon.read_profile(argv[3], main_module ? main_module->id : "");
            }
            pc_aot::init_grid0_account_from_stdin(horizon, main_module ? main_module->id : "");
            if (const auto *mode = std::getenv("DM_OPMODE")) horizon.operation_mode = std::atoi(mode) != 0;
            if (const auto *api = std::getenv("DM_NVN_API")) horizon.set_nvn_api(api);
            pc_aot::AudioSink audio_sink(horizon.audio);
            if (!std::getenv("DM_PC_NO_AUDIO")) audio_sink.start();
#ifdef INKYPAINT_AOT_VULKAN
            std::unique_ptr<nvk::VulkanNvnEngine> vk_engine;
            const char *prewarm = std::getenv("DM_PC_PREWARM_FRAMES");
            if (prewarm && std::getenv("DM_PC_NO_VULKAN"))
                throw std::invalid_argument("Pipeline prewarm requires Vulkan");
            if (!std::getenv("DM_PC_NO_VULKAN")) {
                nvk::EngineConfig vk_cfg{};
                if (const auto *sd = std::getenv("DM_PC_SHADER_DIR")) vk_cfg.shader_dir = sd;
                if (const auto *pc = std::getenv("DM_PC_PIPELINE_CACHE")) vk_cfg.pipeline_cache_path = pc;
                else if (!vk_cfg.shader_dir.empty()) vk_cfg.pipeline_cache_path = vk_cfg.shader_dir / "vk-pipeline.cache";
                vk_cfg.async_pipelines = true;
                if (const auto *async = std::getenv("DM_PC_ASYNC_PIPELINES")) vk_cfg.async_pipelines = std::atoi(async) != 0;
                if (const auto *win = std::getenv("DM_PC_WINDOW")) vk_cfg.windowed = std::atoi(win) != 0;
                if (const auto *fs = std::getenv("DM_PC_FULLSCREEN")) vk_cfg.fullscreen = std::atoi(fs) != 0;
                if (const auto *fps = std::getenv("DM_PC_FPS")) vk_cfg.target_fps = static_cast<uint32_t>(std::max(0, std::atoi(fps)));
                if (const auto *hud = std::getenv("DM_PC_PERF_HUD")) vk_cfg.perf_overlay = std::atoi(hud) != 0;
                if (const auto *am = std::getenv("DM_PC_ASPECT_MODE"); am && *am) {
                    const std::string_view sv(am);
                    if (sv == "16:9" || sv == "0" || sv == "letterbox") vk_cfg.aspect_mode = 0;
                    else if (sv == "stretch" || sv == "2") vk_cfg.aspect_mode = 2;
                    else vk_cfg.aspect_mode = 1;
                }
                horizon.aspect_mode.store(vk_cfg.aspect_mode, std::memory_order_relaxed);
                if (const auto *title = std::getenv("DM_PC_TITLE"); title && *title) {
                    vk_cfg.window_title = title;
                } else if (const auto *romfs_env = std::getenv("DM_ROMFS"); romfs_env && *romfs_env) {
                    const auto extract_dir = std::filesystem::path(romfs_env).parent_path();
                    if (auto nacp_title = read_nacp_title(extract_dir / "control.nacp"); !nacp_title.empty())
                        vk_cfg.window_title = std::move(nacp_title);
                }
                if (const auto *icon = std::getenv("DM_PC_ICON"); icon && *icon) {
                    vk_cfg.window_icon_path = icon;
                } else if (const auto *romfs_env = std::getenv("DM_ROMFS"); romfs_env && *romfs_env) {
                    const auto extract_dir = std::filesystem::path(romfs_env).parent_path();
                    std::error_code ec;
                    if (std::filesystem::exists(extract_dir / "icon.jpg", ec))
                        vk_cfg.window_icon_path = extract_dir / "icon.jpg";
                    else if (std::filesystem::exists(extract_dir / "icon.png", ec))
                        vk_cfg.window_icon_path = extract_dir / "icon.png";
                }
                if (prewarm) {
                    const std::string_view count(prewarm);
                    const auto [end, ec] = std::from_chars(count.begin(), count.end(), vk_cfg.prewarm_frames);
                    if (ec != std::errc{} || end != count.end() || !vk_cfg.prewarm_frames ||
                        vk_cfg.pipeline_cache_path.empty())
                        throw std::invalid_argument("Pipeline prewarm requires a positive frame count and cache path");
                    vk_cfg.async_pipelines = false;
                    vk_cfg.windowed = false;
                    vk_cfg.aspect_mode = 0;
                    vk_cfg.target_fps = 0;
                    // The build tool runs this guest in a separate process with a temporary save.
                    // Present can run on a guest worker thread. Exit after the cache has been committed.
                    vk_cfg.prewarm_complete = [](bool saved) { std::_Exit(saved ? 0 : 1); };
                }
                horizon.aspect_mode.store(vk_cfg.aspect_mode, std::memory_order_relaxed);
                if (vk_cfg.windowed && vk_cfg.aspect_mode == 1u) {
                    horizon.backing_render_w = 3840;
                    horizon.backing_render_h = 1080;
                    horizon.app_pool += 0x10000000ull; // +256 MiB headroom for widened swapchain & render target pool
                }
                vk_engine = std::make_unique<nvk::VulkanNvnEngine>(horizon, vk_cfg);
                if (prewarm && std::getenv("DM_PC_PREWARM_REUSE") && vk_engine->pipeline_cache_loaded()) {
                    std::cerr << "[PC Vulkan] pipeline prewarm reused\n";
                    return 0;
                }
                horizon.gpu_backend = vk_engine.get();
                std::cerr << "PC Vulkan engine active on " << vk_engine->device_name()
                          << " (target " << vk_cfg.target_fps << " fps)\n";
            }
#endif
            struct ShutdownGuard {
                pc_aot::HorizonBoot &horizon;
                ~ShutdownGuard() {
                    horizon.threads.stop();
                    horizon.gpu_backend = nullptr;
                }
            } shutdown_guard{horizon};
            pc_aot::install_nvn_entry_points(runtime);
            if (main_module) install_sead_aspect_hooks(arena, runtime, horizon, main_module->base);
            const std::filesystem::path dir = argv[1];
            auto plan = pc_aot::read_startup(dir / "startup.tsv");
            if (const auto imports = dir / "startup-imports.tsv"; std::filesystem::exists(imports)) {
                for (const auto &step : pc_aot::read_startup(imports, true)) {
                    const auto *module = find_module(step.module);
                    if (!module) throw std::runtime_error("Import module was not recompiled: " + step.module);
                    const uint64_t addr = module_address(arena, *module, step.offset);
                    if (step.name == "_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE")
                        horizon.attach_readable_event = addr;
                    if (step.name == "_ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE")
                        horizon.audio.orig_exec_public = addr;
                    horizon.services.register_import(step.name, addr);
                }
            }
            std::unordered_set<uint64_t> registered_override_addrs;
            for (const auto &step : pc_aot::read_startup(dir / "startup-overrides.tsv", true)) {
                const auto *module = find_module(step.module);
                if (!module) throw std::runtime_error("Override module was not recompiled: " + step.module);
                const uint64_t addr = module_address(arena, *module, step.offset);
                // Record original SDK addresses for overrides that wrap the SDK implementation.
                if (step.name == "_ZN2nn6fontll18ScalableFontEngine8LoadFontEPcPKvjj")
                    horizon.shared_fonts.orig_load_font = addr;
                if (step.name == "_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE")
                    horizon.audio.orig_work_size = addr;
                if (step.name == "_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm")
                    horizon.audio.orig_open_ev = addr;
                if (step.name == "_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameterEPvm")
                    horizon.audio.orig_open = addr;
                if (step.name == "_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE")
                    horizon.audio.orig_close = addr;
                if (step.name == "_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRendererRenderingEv")
                    horizon.audio.orig_exec_impl = addr;
                if (step.name == "_ZN2nn5audio6server17AudioRenderSystem29ExecuteAudioRendererRenderingEv")
                    horizon.audio.orig_exec_sys = addr;
                if (step.name == "_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm")
                    horizon.audio.orig_sys_update = addr;
                if (step.name == "_ZN2nn5audio6server16UpsamplerManager8AllocateEv")
                    horizon.audio.orig_upsampler_alloc = addr;

                if (!registered_override_addrs.insert(addr).second) continue;
                if (runtime.register_fiber_override(step.name, addr)) continue;

                GuestFn service = initialize_service;
                if (const auto svc = pc_aot::HorizonServices::override_for(step.name)) service = svc;
                if (step.name == "_ZN2nn2oe42SetOperationModeChangedNotificationEnabledEb")
                    service = enable_operation_notifications;
                if (step.name == "_ZN2nn2oe44SetPerformanceModeChangedNotificationEnabledEb")
                    service = enable_performance_notifications;
                if (step.name == "_ZN2nn2oe21TryPopLaunchParameterEPmPvm") service = pop_launch_parameter;
                if (step.name == "_ZN2nn2oe18GetDesiredLanguageEv") service = get_desired_language;
                if (step.name == "_ZN2nn2oe17GetDisplayVersionEPNS0_14DisplayVersionE") service = get_display_version;
                if (step.name == "_ZN2nn2oe16GetOperationModeEv") service = get_operation_mode;
                if (step.name == "_ZN2nn2oe18GetPerformanceModeEv") service = get_performance_mode;
                if (step.name == "_ZN2nn2oe20GetCurrentFocusStateEv") service = get_focus_state;
                if (step.name == "_ZN2nn2oe20SetFocusHandlingModeENS0_17FocusHandlingModeE") service = set_focus_mode;
                if (step.name == "_ZN2nn2oe25GetProgramTotalActiveTimeEv") service = oe_active_time;
                if (step.name == "_ZN2nn2oe25TryPopNotificationMessageEPj") service = oe_pop_notification;
                if (step.name == "_ZN2nn2oe17GetPseudoDeviceIdEPNS_4util4UuidE") service = oe_pseudo_device_id;
                if (step.name == "_ZN2nn6applet23GetAppletResourceUserIdEv") service = get_applet_resource_user_id;
                if (step.name == "_ZN2nv18InitializeGraphicsEPvm") service = initialize_graphics;
                if (step.name == "_ZN2nv16FinalizeGraphicsEv") service = finalize_graphics;
                if (step.name == "_ZN2nv9InitCheckEv") service = check_graphics;
                if (step.name == "nvnBootstrapLoader") service = pc_aot::nvn_bootstrap;
                if (step.name == "_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE")
                    service = open_default_display;
                if (step.name == "_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE")
                    service = create_layer;
                if (step.name == "_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE")
                    service = get_native_window;
                if (step.name == "_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE")
                    service = get_display_vsync_event;
                if (const auto hid = pc_aot::hid_override(step.name)) service = hid;
                if (const auto account = pc_aot::account_override(step.name)) service = account;
                if (const auto fs = pc_aot::RomFsService::override_for(step.name)) service = fs;
                if (const auto pl = pc_aot::SharedFontService::override_for(step.name)) service = pl;
                if (const auto audio = pc_aot::AudioService::override_for(step.name)) service = audio;
                runtime.register_override(addr, service);
            }
            pc_aot::initialize_main_thread(arena, context);
            for (const auto &step : plan) {
                const auto *module = find_module(step.module);
                if (!module) throw std::runtime_error("Startup module was not recompiled: " + step.module);
                pc_aot::startup_arguments(context, step.name);
                std::cerr << ">>> " << step.name << " (" << step.module << "+0x" << std::hex << step.offset << ")\n";
                runtime.call(context, module_address(arena, *module, step.offset));
                std::cerr << "<<< " << step.name << '\n';
            }
            return 0;
        }
        arena.commit(stack_start, stack_size, GuestArena::State::Stack);
        context.sp = stack_start + stack_size;
        const bool query = argc == 5 && std::string_view(argv[3]) == "--query-memory";
        uint64_t query_address = 0;
        if (query) {
            query_address = hex(argv[4]);
            context.x[0] = stack_start;
            context.x[1] = stack_start + 0x40;
            context.x[2] = query_address;
            st<uint32_t>(context.x[1], UINT32_MAX);
        } else {
            for (int i = 3; i < argc; ++i) context.x[i - 3] = hex(argv[i]);
        }
        std::string_view target = argv[2];
        const auto plus = target.find('+');
        const auto *module = &compiled_modules[0];
        if (plus != std::string_view::npos) {
            module = find_module(target.substr(0, plus));
            if (!module) throw std::invalid_argument("Entry module was not recompiled");
            target.remove_prefix(plus + 1);
        }
        const auto entry = hex(target);
        const auto base = module->base;
        if (entry >= arena.bytes().size() - base) throw std::invalid_argument("AOT entry offset outside guest arena");
        runtime.call(context, base + entry);

        if (query) {
            const auto region = arena.query(query_address);
            if (context.x[0] || ld<uint64_t>(stack_start) != region.address ||
                ld<uint64_t>(stack_start + 8) != region.size ||
                ld<uint32_t>(stack_start + 0x10) != static_cast<uint32_t>(region.state) ||
                ld<uint32_t>(stack_start + 0x40) != 0)
                throw std::runtime_error("Guest QueryMemory wrapper returned incorrect data");
            std::cout << "Verified guest QueryMemory at 0x" << std::hex << query_address
                      << " (base 0x" << region.address << ", size 0x" << region.size << ")\n";
        }
        std::cout << module->name << "+0x" << std::hex << entry << " returned";
        for (unsigned i = 0; i < 4; ++i) std::cout << " x" << i << "=0x" << context.x[i];
        std::cout << '\n';
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
