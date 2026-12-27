// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include "audio_sink.h"
#include "aspect_heap_budget.h"
#include "grid0_net.h"
#include "game_status.h"
#include "kbm_input.h"
#include "plugin_host.h"
#include "startup.h"
#include "nvn_boot.h"
#include "ui_icons.h"
#ifdef INKYPAINT_AOT_VULKAN
#include "../../vulkan/engine.h"
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <csignal>
#include <exception>
#include <thread>
#include <ctime>
#include <fstream>
#include <sstream>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#else
#include <csignal>
#include <execinfo.h>
#include <unistd.h>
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
std::unordered_map<std::string_view, size_t> g_module_sizes;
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
    const auto sz_it = g_module_sizes.find(module.name);
    const size_t mod_size = sz_it != g_module_sizes.end() ? sz_it->second : 0;
    if (offset >= arena.bytes().size() - module.base ||
        (mod_size ? offset >= mod_size : arena.query(module.base + offset).address != module.base))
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
    uint64_t vtbl_frustum = 0;
    uint64_t persp_get_aspect = 0;
    uint64_t persp_get_offset = 0;
    uint64_t persp_update_mtx = 0;
    uint64_t persp_screen_to_cam = 0;
    uint64_t frustum_get_offset = 0;
    uint64_t frustum_update_mtx = 0;
    uint64_t proj_update_dev_mtx = 0;
    uint64_t display_buffer_init = 0;
    uint64_t mgr_factory_create = 0;
    uint64_t heap_definition_bss = 0;
    uint64_t npln_create_handshaker = 0;
    // Splatoon 3's Pia session AES-128 key expansion (image offset 0x9268e0):
    // every GCM seal/open of the revision-15 Pia packets passes the session
    // key through it. Dumped for the crossplay bridge when
    // DM_GRID0_PIA_TRACE=1, so GRID0+ can learn the key derivation.
    uint64_t pia_aes_expand_key = 0;
    std::once_flag heap_budget_once;
    bool heap_budget_ready = false;
};
SeadProjectionHooks g_sead_hooks{};

struct GraphicsQualityHooks {
    bool shadows = true;
    bool bloom = true;
    bool dof = true;
    bool vignette = true;
    bool fog = true;
    bool lens_flares = true;
    bool env_fx = true;
    bool anti_aliasing = true;
    float lod_scale = 1.0f;
    float shadow_map_scale = 1.0f;
    uint32_t shadow_cascades = 0;

    uint64_t lod_apply = 0;
    uint64_t aa_to_string = 0;
    uint64_t flares_small = 0;
    uint64_t flares_large = 0;
    uint64_t shadow_map_size = 0;
    uint64_t shadow_cascades_fn = 0;
    uint64_t envfx = 0;
    uint64_t bloom_fn = 0;
    uint64_t dof_fn = 0;
    uint64_t depth_shadows_fn = 0;
    uint64_t shadow_post_fn = 0;
    uint64_t vignette_fn = 0;
    uint64_t depth_fog_fn = 0;
    uint64_t height_fog_fn = 0;
};
GraphicsQualityHooks g_gfx_hooks{};

void call_env_setter_zero(Ctx *c, uint64_t orig_addr, bool disabled) {
    if (!disabled) {
        call_original(c, orig_addr);
        return;
    }
    auto &h = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const uint64_t saved_sp = c->sp;
    const uint64_t saved_x2 = c->x[2];
    c->sp -= 16;
    auto slot = h.arena.writable(c->sp, 4);
    if (slot.size() == 4) {
        std::memset(slot.data(), 0, 4);
        c->x[2] = c->sp;
    }
    call_original(c, orig_addr);
    c->x[2] = saved_x2;
    c->sp = saved_sp;
}

void hook_gfx_lod_apply(Ctx *c) {
    const uint64_t obj = c->x[0];
    call_original(c, g_gfx_hooks.lod_apply);
    const float scale = g_gfx_hooks.lod_scale;
    if (scale == 1.0f || !obj) return;
    auto &h = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    auto dst = h.arena.writable(obj + 0x30, 8);
    if (dst.size() == 8) {
        float end_d = 0.0f, start_d = 0.0f;
        std::memcpy(&end_d, dst.data(), 4);
        std::memcpy(&start_d, dst.data() + 4, 4);
        if (std::isfinite(end_d) && std::isfinite(start_d) && end_d > 0.0f && start_d > 0.0f) {
            end_d *= scale;
            start_d *= scale;
            std::memcpy(dst.data(), &end_d, 4);
            std::memcpy(dst.data() + 4, &start_d, 4);
        }
    }
}

void hook_gfx_aa_to_string(Ctx *c) {
    if (!g_gfx_hooks.anti_aliasing) c->x[1] = 0;
    call_original(c, g_gfx_hooks.aa_to_string);
}

void hook_gfx_flares_small(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.flares_small, !g_gfx_hooks.lens_flares); }
void hook_gfx_flares_large(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.flares_large, !g_gfx_hooks.lens_flares); }
void hook_gfx_envfx(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.envfx, !g_gfx_hooks.env_fx); }
void hook_gfx_bloom(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.bloom_fn, !g_gfx_hooks.bloom); }
void hook_gfx_dof(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.dof_fn, !g_gfx_hooks.dof); }
void hook_gfx_depth_shadows(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.depth_shadows_fn, !g_gfx_hooks.shadows); }
void hook_gfx_shadow_post(Ctx *c) { call_original(c, g_gfx_hooks.shadow_post_fn); }
void hook_gfx_vignette(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.vignette_fn, !g_gfx_hooks.vignette); }
void hook_gfx_depth_fog(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.depth_fog_fn, !g_gfx_hooks.fog); }
void hook_gfx_height_fog(Ctx *c) { call_env_setter_zero(c, g_gfx_hooks.height_fog_fn, !g_gfx_hooks.fog); }

void hook_gfx_shadow_map_size(Ctx *c) {
    const float scale = g_gfx_hooks.shadow_map_scale;
    if (scale == 1.0f || !c->x[2]) {
        call_original(c, g_gfx_hooks.shadow_map_size);
        return;
    }
    auto &h = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const auto src = h.arena.readable_prefix(c->x[2], 8);
    if (src.size() < 8) {
        call_original(c, g_gfx_hooks.shadow_map_size);
        return;
    }
    uint32_t dims[2]{};
    std::memcpy(dims, src.data(), 8);
    for (uint32_t &v : dims) {
        if (v) v = std::max<uint32_t>(64u, static_cast<uint32_t>(static_cast<float>(v) * scale));
    }
    const uint64_t saved_sp = c->sp;
    const uint64_t saved_x2 = c->x[2];
    c->sp -= 16;
    auto dst = h.arena.writable(c->sp, 8);
    if (dst.size() == 8) {
        std::memcpy(dst.data(), dims, 8);
        c->x[2] = c->sp;
    }
    call_original(c, g_gfx_hooks.shadow_map_size);
    c->x[2] = saved_x2;
    c->sp = saved_sp;
}

void hook_gfx_shadow_cascades(Ctx *c) {
    const uint32_t most = g_gfx_hooks.shadow_cascades;
    if (!most || !c->x[2]) {
        call_original(c, g_gfx_hooks.shadow_cascades_fn);
        return;
    }
    auto &h = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const auto src = h.arena.readable_prefix(c->x[2], 4);
    uint32_t val = 0;
    if (src.size() == 4) std::memcpy(&val, src.data(), 4);
    if (val <= most) {
        call_original(c, g_gfx_hooks.shadow_cascades_fn);
        return;
    }
    const uint64_t saved_sp = c->sp;
    const uint64_t saved_x2 = c->x[2];
    c->sp -= 16;
    auto dst = h.arena.writable(c->sp, 4);
    if (dst.size() == 4) {
        std::memcpy(dst.data(), &most, 4);
        c->x[2] = c->sp;
    }
    call_original(c, g_gfx_hooks.shadow_cascades_fn);
    c->x[2] = saved_x2;
    c->sp = saved_sp;
}

// Pia revision-15 key observability: the GCM seal/open of the encrypted Pia
// packets expand the session's AES-128 key on every packet. Dumping each
// distinct key (with the caller's return address, which names the seal or
// open path) lets the GRID0+ bridge learn Splatoon 3's Pia session key and
// recover its derivation from a couple of runs. Gated by DM_GRID0_PIA_TRACE.
void hook_pia_aes_expand_key(Ctx *c) {
    if (c && c->x[1] && c->x[2] >= 16) {
        auto &h = *static_cast<pc_aot::HorizonBoot *>(c->rt);
        const auto bytes = h.arena.readable_prefix(c->x[1], 16);
        if (bytes.size() == 16) {
            char hex[33]{};
            static constexpr char digits[] = "0123456789abcdef";
            for (size_t i = 0; i < 16; ++i) {
                hex[2 * i] = digits[bytes[i] >> 4];
                hex[2 * i + 1] = digits[bytes[i] & 0xf];
            }
            static std::mutex lock;
            static std::map<std::string, uint64_t> seen;
            const std::lock_guard<std::mutex> guard(lock);
            auto &count = seen[hex];
            ++count;
            if (count == 1) {
                std::fprintf(stderr,
                             "[PC GRID0+ Pia] AES-128 key %s (len %llu, direction %llu, lr 0x%llx)\n",
                             hex,
                             static_cast<unsigned long long>(c->x[2]),
                             static_cast<unsigned long long>(c->x[3]),
                             static_cast<unsigned long long>(c->x[30]));
            }
        }
    }
    call_original(c, g_sead_hooks.pia_aes_expand_key);
}

void hook_npln_create_handshaker(Ctx *c) {
    if (c && c->x[2]) {
        auto &h = *static_cast<pc_aot::HorizonBoot *>(c->rt);
        const auto bytes = h.arena.readable_prefix(c->x[2], 256);
        if (!bytes.empty()) {
            size_t len = 0;
            while (len < bytes.size() && bytes[len] != 0) ++len;
            const std::string_view name(reinterpret_cast<const char *>(bytes.data()), len);
            if (pc_aot::grid0_unnamed(h, name)) {
                static std::atomic_flag logged = ATOMIC_FLAG_INIT;
                if (!logged.test_and_set(std::memory_order_relaxed)) {
                    std::fprintf(stderr,
                                 "GRID0+: NPLN's TLS hello names no server (%.*s), so a VPN that routes by the name keeps GRID0+\n",
                                 static_cast<int>(name.size()), name.data());
                }
                c->x[2] = 0;
            }
        }
    }
    call_original(c, g_sead_hooks.npln_create_handshaker);
}

inline bool is_16x9_aspect(float a) {
    return a >= 1.70f && a <= 1.85f;
}

inline float active_render_aspect(const pc_aot::HorizonBoot &horizon) {
    return horizon.render_aspect.load(std::memory_order_relaxed);
}

// How a 16:9 projection's horizontal (x, row 0) and vertical (y, row 1) coefficients change for
// the live frame. A wider frame keeps the vertical field of view and sees more at the sides
// (Hor+); a narrower one (a Steam Deck's 16:10, 4:3) keeps the horizontal field and sees more
// above and below (Vert+), where scaling x as for a wider frame cut the sides off.
struct AspectScale {
    float x = 1.0f, y = 1.0f;
    bool identity() const { return x == 1.0f && y == 1.0f; }
};
inline AspectScale aspect_scale(float game, float live) {
    if (!(game > 0.0f) || !(live > 0.0f) || std::fabs(live - game) / game <= 0.005f) return {};
    if (live > game) return {game / live, 1.0f};
    return {1.0f, live / game};
}
inline bool coefficient_off(float cur, float want) { return std::fabs(cur - want) > std::fabs(want) * 0.005f; }
inline bool coefficient_near(float cur, float want) { return std::fabs(cur - want) <= std::fabs(want) * 0.02f; }

bool prepare_aspect_heap(const pc_aot::HorizonBoot &horizon) {
    if (horizon.backing_render_w <= 1920u) return false;
    std::call_once(g_sead_hooks.heap_budget_once, [&] {
        const auto read_pointer = [&](uint64_t address) {
            uint64_t pointer = 0;
            const auto bytes = horizon.arena.readable_prefix(address, sizeof pointer);
            if (bytes.size() == sizeof pointer) std::memcpy(&pointer, bytes.data(), sizeof pointer);
            return pointer;
        };
        const uint64_t definition = read_pointer(g_sead_hooks.heap_definition_bss);
        const uint64_t document = definition ? read_pointer(definition) : 0;
        pc_aot::AspectHeapBudget budget{};
        if (document) {
            const size_t readable = horizon.arena.readable_prefix(document, 64 * 1024).size();
            budget = pc_aot::widen_aspect_heaps(horizon.arena.writable(document, readable),
                                               horizon.backing_render_w, horizon.backing_render_h);
        }
        g_sead_hooks.heap_budget_ready = budget.graphics_kib != 0;
        if (g_sead_hooks.heap_budget_ready)
            std::cerr << "[PC Aspect] graphics heap " << budget.graphics_kib / 1024.0
                      << " MiB, dynamic texture allocator " << budget.textures_kib / 1024.0 << " MiB\n";
        else
            std::cerr << "[PC Aspect] HeapDef budgets unavailable, keeping the original 16:9 targets\n";
    });
    return g_sead_hooks.heap_budget_ready;
}

void hook_display_buffer_init(Ctx *c) {
    auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const uint64_t self = c->x[0];
    bool widened = false;
    if (self && horizon.backing_render_w > 1920u) {
        const float cur_w = ld<float>(self + 8);
        const float cur_h = ld<float>(self + 12);
        if (std::fabs(cur_w - 1920.0f) < 1.0f && std::fabs(cur_h - 1080.0f) < 1.0f &&
            prepare_aspect_heap(horizon)) {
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
            widened = true;
        }
    }
    call_original(c, g_sead_hooks.display_buffer_init);
    if (widened) {
        horizon.display_buffer_addr.store(self, std::memory_order_release);
        horizon.sync_dynamic_resolution();
    }
}

void hook_mgr_factory_create(Ctx *c) {
    call_original(c, g_sead_hooks.mgr_factory_create);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const uint64_t ret = c->x[0];
    if (horizon.has_dynamic_backing() && ret &&
        !horizon.arena.writable(ret + 3208, 16).empty()) {
        if (ld<uint32_t>(ret + 3208) == 1920u && ld<uint32_t>(ret + 3212) == 1080u &&
            ld<uint32_t>(ret + 3216) == 1280u && ld<uint32_t>(ret + 3220) == 720u) {
            st<uint32_t>(ret + 3208, horizon.backing_render_w);
            st<uint32_t>(ret + 3212, horizon.backing_render_h);
            std::cerr << "[PC Aspect] gsys docked backing set to "
                      << horizon.backing_render_w << "x" << horizon.backing_render_h << "\n";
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
    const auto s = aspect_scale(a, target);
    // The cached matrix (row major, from self + 0x0c) against the one the live frame wants.
    if (coefficient_off(ld<float>(self + 0x0c), s.x / (fovy_tan * a)) ||
        coefficient_off(ld<float>(self + 0x20), s.y / fovy_tan))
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
    const auto s = aspect_scale(a, active_render_aspect(horizon));
    if (s.x != 1.0f) st<float>(mtx + 0x00, ld<float>(mtx + 0x00) * s.x);
    if (s.y != 1.0f) st<float>(mtx + 0x14, ld<float>(mtx + 0x14) * s.y);
}

void hook_persp_screen_to_cam(Ctx *c) {
    const uint64_t self = c->x[0];
    const uint64_t dst = c->x[1];
    call_original(c, g_sead_hooks.persp_screen_to_cam);
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (horizon.aspect_mode.load(std::memory_order_relaxed) != 1u) return;
    const float a = ld<float>(self + 0xb0);
    if (!is_16x9_aspect(a)) return;
    const auto s = aspect_scale(a, active_render_aspect(horizon));
    if (s.x != 1.0f) st<float>(dst + 0x00, ld<float>(dst + 0x00) / s.x);
    if (s.y != 1.0f) st<float>(dst + 0x04, ld<float>(dst + 0x04) / s.y);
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
    const auto s = aspect_scale(ar, target);
    if (coefficient_off(ld<float>(self + 0x0c), (2.0f * near_z / (right - left)) * s.x) ||
        coefficient_off(ld<float>(self + 0x20), (2.0f * near_z / (top - bottom)) * s.y))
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
    const auto s = aspect_scale(ar, active_render_aspect(horizon));
    if (s.x != 1.0f) st<float>(mtx + 0x00, ld<float>(mtx + 0x00) * s.x);
    if (s.y != 1.0f) st<float>(mtx + 0x14, ld<float>(mtx + 0x14) * s.y);
}

void hook_proj_update_dev_mtx(Ctx *c) {
    const auto &horizon = *static_cast<pc_aot::HorizonBoot *>(c->rt);
    const uint64_t dst = c->x[1];
    const auto orientation = uint32_t(c->x[3]);
    AspectScale scale{};
    if (horizon.aspect_mode.load(std::memory_order_relaxed) == 1u) {
        const uint64_t self = c->x[0];
        const uint64_t src = c->x[2];
        const uint64_t vt = ld<uint64_t>(self);
        const float live = active_render_aspect(horizon);
        // Only a source the projection hooks have not already scaled (its coefficients still the
        // game's 16:9 ones) is scaled here.
        if (vt == g_sead_hooks.vtbl_persp) {
            const float fovy_tan = ld<float>(self + 0xac);
            const float a = ld<float>(self + 0xb0);
            if (is_16x9_aspect(a) && std::fabs(fovy_tan) > 1e-6f &&
                coefficient_near(ld<float>(src + 0x00), 1.0f / (fovy_tan * a)) &&
                coefficient_near(ld<float>(src + 0x14), 1.0f / fovy_tan))
                scale = aspect_scale(a, live);
        } else if (vt == g_sead_hooks.vtbl_frustum) {
            const float near_z = ld<float>(self + 0x98);
            const float top = ld<float>(self + 0xa0), bottom = ld<float>(self + 0xa4);
            const float left = ld<float>(self + 0xa8), right = ld<float>(self + 0xac);
            const float h = std::fabs(top - bottom), w = std::fabs(right - left);
            if (h > 1e-6f && w > 1e-6f) {
                const float ar = w / h;
                if (is_16x9_aspect(ar) &&
                    coefficient_near(ld<float>(src + 0x00), 2.0f * near_z / (right - left)) &&
                    coefficient_near(ld<float>(src + 0x14), 2.0f * near_z / (top - bottom)))
                    scale = aspect_scale(ar, live);
            }
        }
    }
    call_original(c, g_sead_hooks.proj_update_dev_mtx);
    if (!scale.identity()) {
        // Quarter turns swap the rows: the horizontal coefficient moves to row 1 and the vertical
        // one to row 0. Leave the shared source projection intact for later passes.
        const bool quarter = orientation == 1 || orientation == 2;
        const uint64_t cx = dst + (quarter ? 0x10 : 0x00);
        const uint64_t cy = dst + (quarter ? 0x04 : 0x14);
        if (scale.x != 1.0f) st<float>(cx, ld<float>(cx) * scale.x);
        if (scale.y != 1.0f) st<float>(cy, ld<float>(cy) * scale.y);
    }
}

void install_sead_aspect_hooks(const GuestArena &arena, pc_aot::GuestRuntime &runtime,
                               pc_aot::HorizonBoot &horizon, uint64_t main_base, size_t main_size) {
    const auto region = arena.query(main_base);
    const bool is_code_region =
        region.state == GuestArena::State::Code || region.state == GuestArena::State::CodeData;
    const size_t scan_size = main_size ? main_size : static_cast<size_t>(region.size);
    if (!is_code_region || scan_size < 0x10000) return;
    const auto bytes = arena.readable_prefix(main_base, scan_size);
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

            // Find the neighboring Frustum vtable. Screen layouts are fitted on the final frame in Vulkan.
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
                if ((gt_op == 0x2a1f03e0u || gt_op == 0x52800000u) && !g_sead_hooks.vtbl_frustum) {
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
        // 2d. Locate the HeapDef object read by the dynamic texture allocator.
        if (!g_sead_hooks.heap_definition_bss && op0 == 0x52a00a08u) {
            for (size_t j = off + 4; j < std::min(text_scan_limit, off + 96); j += 4) {
                if (read_u32(j) == 0x52a10008u) {
                    for (size_t back = off; back > 0 && off - back <= 0x80; back -= 4) {
                        if (read_u32(back) == 0xd10103ffu && // sub sp, sp, #64
                            read_u32(back + 32) == 0xf94002a0u) { // ldr x0, [x21]
                            g_sead_hooks.heap_definition_bss = decode_adrp_ldr_got(back + 20, back + 28);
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
    if (g_sead_hooks.frustum_get_offset) runtime.register_override(g_sead_hooks.frustum_get_offset, hook_frustum_get_offset);
    if (g_sead_hooks.frustum_update_mtx) runtime.register_override(g_sead_hooks.frustum_update_mtx, hook_frustum_update_mtx);
    if (g_sead_hooks.proj_update_dev_mtx) runtime.register_override(g_sead_hooks.proj_update_dev_mtx, hook_proj_update_dev_mtx);
    if (g_sead_hooks.display_buffer_init) runtime.register_override(g_sead_hooks.display_buffer_init, hook_display_buffer_init);
    if (g_sead_hooks.mgr_factory_create) runtime.register_override(g_sead_hooks.mgr_factory_create, hook_mgr_factory_create);

    // 3. Hook Splatoon 3's gRPC tsi_ssl_client_handshaker_factory_create_handshaker so NPLN omits SNI
    //    on the public GRID0+ server (keeps VPNs with domain sniffing/destination override on GRID0+).
    {
        constexpr size_t kKnownOff = 0x157510;
        constexpr uint32_t kCreateWord = 0xd10143ffu; // sub sp, sp, #0x50
        constexpr uint32_t kNameTestWord = 0xb40000f6u; // cbz x22, +0x1c
        if (kKnownOff + 0x88 <= bytes.size() &&
            read_u32(kKnownOff) == kCreateWord && read_u32(kKnownOff + 0x84) == kNameTestWord) {
            g_sead_hooks.npln_create_handshaker = main_base + kKnownOff;
        } else {
            for (size_t off = 0; off + 0x88 <= text_scan_limit; off += 4) {
                if (read_u32(off) == kCreateWord && read_u32(off + 0x84) == kNameTestWord) {
                    g_sead_hooks.npln_create_handshaker = main_base + off;
                    break;
                }
            }
        }
        if (g_sead_hooks.npln_create_handshaker) {
            runtime.register_override(g_sead_hooks.npln_create_handshaker, hook_npln_create_handshaker);
            std::cerr << "[PC GRID0+] NPLN TLS hook installed at 0x" << std::hex
                      << g_sead_hooks.npln_create_handshaker << std::dec << "\n";
        }
    }

    // 3b. Observability for the Pia revision-15 session key: match the AES-128
    //     key expansion the GCM seal/open feed (image offset 0x9268e0) and
    //     dump every distinct key while DM_GRID0_PIA_TRACE=1.
    {
        const bool trace = [](const char *k) {
            const char *v = std::getenv(k);
            return v && *v && std::atoi(v) != 0;
        }("DM_GRID0_PIA_TRACE");
        if (trace) {
            constexpr size_t kKnownOff = 0x9268e0;
            constexpr uint32_t kSignature[] = {
                0xf81d0ffeu, // str x30, [sp, #-0x30]!
                0xa90157f6u, // stp x22, x21, [sp, #0x10]
                0xa9024ff4u, // stp x20, x19, [sp, #0x20]
                0x2a0203f6u, // mov w22, w2
            };
            auto matches = [&](size_t off) {
                for (size_t i = 0; i < sizeof(kSignature) / sizeof(kSignature[0]); ++i) {
                    if (read_u32(off + 4 * i) != kSignature[i]) return false;
                }
                return true;
            };
            if (kKnownOff + sizeof kSignature <= bytes.size() && matches(kKnownOff)) {
                g_sead_hooks.pia_aes_expand_key = main_base + kKnownOff;
            } else {
                for (size_t off = 0; off + sizeof kSignature <= text_scan_limit; off += 4) {
                    if (matches(off)) {
                        g_sead_hooks.pia_aes_expand_key = main_base + off;
                        break;
                    }
                }
            }
            if (g_sead_hooks.pia_aes_expand_key) {
                runtime.register_override(g_sead_hooks.pia_aes_expand_key, hook_pia_aes_expand_key);
                std::cerr << "[PC GRID0+] Pia key trace hook installed at 0x" << std::hex
                          << g_sead_hooks.pia_aes_expand_key << std::dec << "\n";
            } else {
                std::cerr << "[PC GRID0+] Pia key trace requested but the AES key expansion signature did not match\n";
            }
        }
    }
    pc_aot::grid0_start_network_check(horizon);

    // 4. Install Splatoon 3 (12.0.1) graphics quality hooks (only when instruction words match).
    {
        auto env_bool = [](const char *k, bool def) {
            const char *v = std::getenv(k);
            return (v && *v) ? (std::atoi(v) != 0) : def;
        };
        auto env_float = [](const char *k, float def, float lo, float hi) {
            const char *v = std::getenv(k);
            if (!v || !*v) return def;
            const float f = std::strtof(v, nullptr);
            return std::isfinite(f) ? std::clamp(f, lo, hi) : def;
        };
        g_gfx_hooks.shadows = env_bool("DM_PC_SHADOWS", true);
        g_gfx_hooks.bloom = env_bool("DM_PC_BLOOM", true);
        g_gfx_hooks.dof = env_bool("DM_PC_DOF", true);
        g_gfx_hooks.vignette = env_bool("DM_PC_VIGNETTE", true);
        g_gfx_hooks.fog = env_bool("DM_PC_FOG", true);
        g_gfx_hooks.lens_flares = env_bool("DM_PC_LENS_FLARES", true);
        g_gfx_hooks.env_fx = env_bool("DM_PC_ENV_FX", true);
        g_gfx_hooks.anti_aliasing = env_bool("DM_PC_ANTI_ALIASING", true);
        g_gfx_hooks.lod_scale = env_float("DM_PC_LOD_SCALE", 1.0f, 0.25f, 2.0f);
        g_gfx_hooks.shadow_map_scale = env_float("DM_PC_SHADOW_MAP_SCALE", 1.0f, 0.25f, 2.0f);
        if (const char *sc = std::getenv("DM_PC_SHADOW_CASCADES"); sc && *sc)
            g_gfx_hooks.shadow_cascades = static_cast<uint32_t>(std::clamp(std::atoi(sc), 0, 4));

        const bool any_custom = !g_gfx_hooks.shadows || !g_gfx_hooks.bloom || !g_gfx_hooks.dof ||
                                !g_gfx_hooks.vignette || !g_gfx_hooks.fog || !g_gfx_hooks.lens_flares ||
                                !g_gfx_hooks.env_fx || !g_gfx_hooks.anti_aliasing ||
                                g_gfx_hooks.lod_scale != 1.0f || g_gfx_hooks.shadow_map_scale != 1.0f ||
                                g_gfx_hooks.shadow_cascades != 0;
        if (any_custom) {
            struct Site {
                size_t off;
                uint32_t w[4];
                uint64_t *slot;
                GuestFn fn;
            };
            const Site sites[] = {
                {0x1426b24, {0xd10243ffu, 0xa9057bfdu, 0xf90033f7u, 0xa90757f6u}, &g_gfx_hooks.lod_apply, hook_gfx_lod_apply},
                {0x44c269c, {0x7100083fu, 0x54000148u, 0xa9be7bfdu, 0xf9000bf3u}, &g_gfx_hooks.aa_to_string, hook_gfx_aa_to_string},
                {0x1281b34, {0xa9be7bfdu, 0xa9014ff4u, 0x910003fdu, 0xd0026569u}, &g_gfx_hooks.flares_small, hook_gfx_flares_small},
                {0x1281960, {0xa9be7bfdu, 0xa9014ff4u, 0x910003fdu, 0xd0026569u}, &g_gfx_hooks.flares_large, hook_gfx_flares_large},
                {0x127fbe0, {0xf949c828u, 0xb4000268u, 0xb9400049u, 0x11001d29u}, &g_gfx_hooks.shadow_map_size, hook_gfx_shadow_map_size},
                {0x127fc48, {0xf949c828u, 0xb4000188u, 0xb9400049u, 0xb943710au}, &g_gfx_hooks.shadow_cascades_fn, hook_gfx_shadow_cascades},
                {0x12825dc, {0xa9bc7bfdu, 0xf9000bf7u, 0xa90257f6u, 0xa9034ff4u}, &g_gfx_hooks.envfx, hook_gfx_envfx},
                {0x127f570, {0xf9556028u, 0xb4000068u, 0x39400049u, 0x391f6109u}, &g_gfx_hooks.bloom_fn, hook_gfx_bloom},
                {0x12800dc, {0xf9556828u, 0xb4000088u, 0x39400049u, 0x52826a0au}, &g_gfx_hooks.dof_fn, hook_gfx_dof},
                {0x127f068, {0xf940e028u, 0xb4000068u, 0x39400049u, 0x39134109u}, &g_gfx_hooks.depth_shadows_fn, hook_gfx_depth_shadows},
                {0x127f090, {0xf940e028u, 0xb4000068u, 0x39400049u, 0x3917c109u}, &g_gfx_hooks.shadow_post_fn, hook_gfx_shadow_post},
                {0x1280340, {0xf9556828u, 0xb40000a8u, 0x39400049u, 0x3943210au}, &g_gfx_hooks.vignette_fn, hook_gfx_vignette},
                {0x127f1e0, {0xd0026f08u, 0x912c4108u, 0xf9400100u, 0xb4000060u}, &g_gfx_hooks.depth_fog_fn, hook_gfx_depth_fog},
                {0x127f460, {0xd0026f08u, 0x912c4108u, 0xf9400100u, 0xb4000060u}, &g_gfx_hooks.height_fog_fn, hook_gfx_height_fog},
            };
            int installed = 0;
            for (const auto &s : sites) {
                if (s.off + 16 <= bytes.size() &&
                    read_u32(s.off) == s.w[0] && read_u32(s.off + 4) == s.w[1] &&
                    read_u32(s.off + 8) == s.w[2] && read_u32(s.off + 12) == s.w[3]) {
                    *s.slot = main_base + s.off;
                    runtime.register_override(*s.slot, s.fn);
                    ++installed;
                }
            }
            if (installed > 0) {
                std::cerr << "[PC Graphics] installed " << installed << " quality hooks\n";
            }
        }
    }

    // Widen only when we can update both the allocation budget and the live dimensions.
    if (!(g_sead_hooks.display_buffer_init && g_sead_hooks.mgr_factory_create &&
          g_sead_hooks.heap_definition_bss && horizon.gfxmgr_instance_bss)) {
        horizon.backing_render_w = 1920;
        horizon.backing_render_h = 1080;
    }
    if (horizon.backing_render_w > 1920u) horizon.app_pool += pc_aot::AspectHeapHeadroom;

    std::cerr << "[PC Aspect] hooks installed (persp=0x" << std::hex << g_sead_hooks.persp_update_mtx
              << ", frustum=0x" << g_sead_hooks.frustum_update_mtx
              << ", dispInit=0x" << g_sead_hooks.display_buffer_init
              << ", mgrCreate=0x" << g_sead_hooks.mgr_factory_create
              << ", heapDef=0x" << g_sead_hooks.heap_definition_bss
              << ", gfxMgrBss=0x" << horizon.gfxmgr_instance_bss
              << ", fwBss=0x" << horizon.game_framework_bss
              << ", backing=" << std::dec << horizon.backing_render_w << "x" << horizon.backing_render_h << ")\n";
}

// Splatoon 3 native mouse camera (ported from Inkypaint debug-mouse-cam ed128aa8b)
// and nn::ui2d menu/icon hooks (ported from ui-keybind-dynamic-update f03b3e57a).
struct Splatoon3CameraUiHooks {
    uint64_t cam_update = 0;
    uint64_t cam_compose = 0;
    uint64_t layout_draw = 0;
    uint64_t pane_draw = 0;
    float pitch_deg = 0.0f;
    bool spawn_cam = false;
    bool was_hold = false;
    bool mouse_cam_was_active = false;
};
Splatoon3CameraUiHooks g_s3_hooks;

bool s3_read_f32(const GuestArena &arena, uint64_t addr, float &out) {
    const auto s = arena.readable_prefix(addr, 4);
    if (s.size() != 4) return false;
    std::memcpy(&out, s.data(), 4);
    return true;
}

void s3_write_f32(GuestArena &arena, uint64_t addr, float v) {
    auto s = arena.writable(addr, 4);
    if (s.size() == 4) std::memcpy(s.data(), &v, 4);
}

bool s3_read_u64(const GuestArena &arena, uint64_t addr, uint64_t &out) {
    const auto s = arena.readable_prefix(addr, 8);
    if (s.size() != 8) return false;
    std::memcpy(&out, s.data(), 8);
    return true;
}

bool s3_read_u32(const GuestArena &arena, uint64_t addr, uint32_t &out) {
    const auto s = arena.readable_prefix(addr, 4);
    if (s.size() != 4) return false;
    std::memcpy(&out, s.data(), 4);
    return true;
}

void hook_s3_camera_update(Ctx *c) {
    auto &kbm = pc_aot::global_kbm_input();
    const auto &settings = kbm.settings();
    if (!kbm.native_mouse_camera_active()) {
        g_s3_hooks.mouse_cam_was_active = false;
        float drop_dx = 0.0f, drop_dy = 0.0f;
        kbm.take_look_delta(drop_dx, drop_dy);
        call_original(c, g_s3_hooks.cam_update);
        return;
    }

    auto &arena = static_cast<pc_aot::HorizonBoot *>(c->rt)->arena;
    const uint64_t cam = c->x[0];
    constexpr float kBaseDeg = 0.06f;
    constexpr float kPi = 3.14159265358979f;
    constexpr float kSpawnPitchGain = 2.44f;

    float cur_pitch = 0.0f;
    const bool have_pitch = cam && s3_read_f32(arena, cam + 0x162c, cur_pitch);
    const bool hold = have_pitch && std::fabs(cur_pitch + 90.0f) < 0.01f;

    uint32_t mode = 2;
    if (cam && s3_read_u32(arena, cam + 0x18c0, mode)) {
        if (mode != 0) g_s3_hooks.spawn_cam = false;
        else if (hold) g_s3_hooks.spawn_cam = true;
    }

    const float limit_up = std::clamp(settings.mouselook_up, 1.0f, 89.0f);
    const float limit_down = std::clamp(settings.mouselook_down, -89.0f, -1.0f);

    // When handing control back from controller/gyro to native mouse camera, sync pitch
    // from the live camera eye->interest angle so the view doesn't snap.
    if (!g_s3_hooks.mouse_cam_was_active) {
        g_s3_hooks.mouse_cam_was_active = true;
        if (!hold && !g_s3_hooks.spawn_cam && cam) {
            uint64_t interest = 0;
            float ex = 0, ey = 0, ez = 0, ix = 0, iy = 0, iz = 0;
            if (s3_read_u64(arena, cam + 0x60, interest) && interest &&
                s3_read_f32(arena, cam + 0x70, ex) && s3_read_f32(arena, cam + 0x74, ey) &&
                s3_read_f32(arena, cam + 0x78, ez) &&
                s3_read_f32(arena, interest, ix) && s3_read_f32(arena, interest + 4, iy) &&
                s3_read_f32(arena, interest + 8, iz)) {
                const float horiz = std::hypot(ex - ix, ez - iz);
                if (horiz > 1e-4f) {
                    const float cur_deg = std::atan2(iy - ey, horiz) * (180.0f / kPi);
                    if (std::isfinite(cur_deg)) {
                        g_s3_hooks.pitch_deg = std::clamp(cur_deg, limit_down, limit_up);
                    }
                }
            }
        }
    }

    auto *host_boot = static_cast<pc_aot::HorizonBoot *>(c->rt);
    if (host_boot && host_boot->gpu_backend) {
        host_boot->gpu_backend->pump_window_events();
    }

    float dx = 0.0f, dy = 0.0f;
    kbm.take_look_delta(dx, dy);

    const float scale = kBaseDeg * static_cast<float>(settings.mouselook_sensitivity) / 100.0f;
    const float sy = static_cast<float>(settings.mouselook_vertical_sensitivity) / 100.0f;

    g_s3_hooks.pitch_deg -= dy * scale * sy * (settings.mouse_invert_y ? -1.0f : 1.0f);
    g_s3_hooks.pitch_deg = std::clamp(g_s3_hooks.pitch_deg, limit_down, limit_up);
    const float eff = g_s3_hooks.spawn_cam ? (g_s3_hooks.pitch_deg / kSpawnPitchGain - 90.0f)
                                           : g_s3_hooks.pitch_deg;
    const float view_turn = (dx != 0.0f) ? (-dx * scale) : 0.0f;

    uint64_t sensor_holder = 0, sensor = 0;
    if (cam && s3_read_u64(arena, cam + 0x1970, sensor_holder) && sensor_holder &&
        s3_read_u64(arena, sensor_holder + 0x60, sensor) && sensor) {
        const float rad = -eff * kPi / 180.0f;
        s3_write_f32(arena, sensor + 0x3f50 + 0x10, std::sin(rad));
        s3_write_f32(arena, sensor + 0x3f50 + 0x1c, std::cos(rad));
    }

    g_s3_hooks.was_hold = hold;
    call_original(c, g_s3_hooks.cam_update);

    if (!hold && !g_s3_hooks.spawn_cam && cam) {
        uint64_t interest = 0;
        float ex = 0, ey = 0, ez = 0, ix = 0, iz = 0;
        if (s3_read_u64(arena, cam + 0x60, interest) && interest &&
            s3_read_f32(arena, cam + 0x70, ex) && s3_read_f32(arena, cam + 0x74, ey) &&
            s3_read_f32(arena, cam + 0x78, ez) &&
            s3_read_f32(arena, interest, ix) && s3_read_f32(arena, interest + 8, iz)) {
            const float horiz = std::hypot(ex - ix, ez - iz);
            if (horiz > 1e-6f) {
                s3_write_f32(arena, interest + 4, ey + std::tan(g_s3_hooks.pitch_deg * kPi / 180.0f) * horiz);
            }
        }
    }
    if (!hold && cam) {
        s3_write_f32(arena, cam + 0x1900, 0.0f);
        s3_write_f32(arena, cam + 0x1904, 0.0f);
    }
    if (view_turn != 0.0f && cam) {
        float vx = 0, vz = 0;
        if (s3_read_f32(arena, cam + 0x18c, vx) && s3_read_f32(arena, cam + 0x194, vz)) {
            const float a = view_turn * kPi / 180.0f;
            const float s = std::sin(a), cv = std::cos(a);
            s3_write_f32(arena, cam + 0x18c, vx * cv + vz * s);
            s3_write_f32(arena, cam + 0x194, -vx * s + vz * cv);
        }
    }
}

void hook_s3_camera_compose(Ctx *c) {
    call_original(c, g_s3_hooks.cam_compose);
    if (!pc_aot::global_kbm_input().native_mouse_camera_active()) return;

    auto &arena = static_cast<pc_aot::HorizonBoot *>(c->rt)->arena;
    const uint64_t cam = c->x[0];
    if (!cam) return;
    float cur_pitch = 0.0f;
    if (s3_read_f32(arena, cam + 0x162c, cur_pitch) && std::fabs(cur_pitch + 90.0f) < 0.01f) return;

    s3_write_f32(arena, cam + 0x194c, -g_s3_hooks.pitch_deg - 90.0f);
    s3_write_f32(arena, cam + 0x1900, 0.0f);
    s3_write_f32(arena, cam + 0x1904, 0.0f);

    uint64_t interest = 0;
    if (s3_read_u64(arena, cam + 0x60, interest) && interest) {
        float ix = 0, iy = 0, iz = 0;
        if (s3_read_f32(arena, interest, ix) && s3_read_f32(arena, interest + 4, iy) &&
            s3_read_f32(arena, interest + 8, iz)) {
            s3_write_f32(arena, cam + 0x1940, ix);
            s3_write_f32(arena, cam + 0x1944, iy);
            s3_write_f32(arena, cam + 0x1948, iz);
        }
    }
}

void hook_s3_layout_draw(Ctx *c) { pc_aot::ui_layout_draw_hook(c, g_s3_hooks.layout_draw); }
void hook_s3_pane_draw(Ctx *c) { pc_aot::ui_pane_draw_hook(c, g_s3_hooks.pane_draw); }

void install_splatoon3_kbm_and_ui_hooks(GuestArena &arena, pc_aot::GuestRuntime &runtime,
                                        const CompiledModule *main_module) {
    if (!main_module || !main_module->id) return;
    const std::string_view bid(main_module->id);
    const auto sz_it = g_module_sizes.find(main_module->name);
    const size_t main_size = sz_it != g_module_sizes.end() ? sz_it->second : 0;
    if (!main_size) return;
    const auto bytes = arena.readable_prefix(main_module->base, main_size);
    if (bytes.size() < 0x100000) return;

    auto read_u32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        if (off + 4 <= bytes.size()) std::memcpy(&v, bytes.data() + off, 4);
        return v;
    };

    struct HookSite {
        size_t off;
        uint32_t w[4];
        uint64_t *slot;
        GuestFn fn;
        const char *label;
    };

    // Build-ID gated offsets (12.0.1, 12.0.0 and 11.3.0), verified by 4-word prologue. lift.py
    // lifts the camera functions and Pane::Draw of the same builds as indirect calls, so the
    // game's direct calls to them reach these hooks too.
    struct BuildOffsets {
        uint32_t cam_update, cam_compose, layout_draw, pane_draw;
    };
    const auto starts_with_ci = [&](std::string_view prefix) {
        if (bid.size() < prefix.size()) return false;
        for (size_t i = 0; i < prefix.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(bid[i])) != prefix[i]) return false;
        return true;
    };
    BuildOffsets o{};
    if (starts_with_ci("90550d9101b01532")) o = {0x28f5520u, 0x28faf64u, 0xa94654u, 0xaa5b90u};       // 12.0.1
    else if (starts_with_ci("6cbb16698653e1af")) o = {0x28f54e0u, 0x28faf24u, 0xa94654u, 0xaa5b90u};  // 12.0.0
    else if (starts_with_ci("28c4287a")) o = {0x28f4e20u, 0x28fa864u, 0xa94344u, 0xaa5880u};          // 11.3.0
    else {
        std::cerr << "[PC Input/UI] no Splatoon 3 camera & ui2d hooks for build " << bid.substr(0, 16)
                  << ": the mouse aims through motion\n";
        return;
    }

    const HookSite sites[] = {
        {o.cam_update,
         {0xd104c3ffu, 0x6d093befu, 0x6d0a33edu, 0x6d0b2bebu},
         &g_s3_hooks.cam_update, hook_s3_camera_update, "PlayerCamera::update"},
        {o.cam_compose,
         {0xd101c3ffu, 0xa9047bfdu, 0xa90557f6u, 0xa9064ff4u},
         &g_s3_hooks.cam_compose, hook_s3_camera_compose, "PlayerCamera::compose"},
        {o.layout_draw,
         {0xf9400c08u, 0xb40002c8u, 0xa9bd7bfdu, 0xf9000bf5u},
         &g_s3_hooks.layout_draw, hook_s3_layout_draw, "nn::ui2d::Layout::Draw"},
        {o.pane_draw,
         {0x39416008u, 0x52801029u, 0x6a28013fu, 0x540005c1u},
         &g_s3_hooks.pane_draw, hook_s3_pane_draw, "nn::ui2d::Pane::Draw"},
    };

    int installed = 0;
    for (const auto &s : sites) {
        if (s.off + 16 <= bytes.size() &&
            read_u32(s.off) == s.w[0] && read_u32(s.off + 4) == s.w[1] &&
            read_u32(s.off + 8) == s.w[2] && read_u32(s.off + 12) == s.w[3]) {
            *s.slot = main_module->base + s.off;
            runtime.register_override(*s.slot, s.fn);
            ++installed;
        }
    }
    if (installed > 0) {
        std::cerr << "[PC Input/UI] installed " << installed
                  << " Splatoon 3 camera & ui2d hooks (build " << bid.substr(0, 16) << ")\n";
    }
    // The native mouse camera needs both camera hooks; without them the mouse aims through motion.
    if (g_s3_hooks.cam_update && g_s3_hooks.cam_compose) pc_aot::global_kbm_input().set_native_mouse_camera_hooked(true);
}

void load_linked(const std::filesystem::path &directory, GuestArena &arena, pc_aot::GuestRuntime &runtime) {
    struct SegmentSplit { uint64_t ro_offset = 0, data_offset = 0, size = 0; };
    std::unordered_map<std::string, SegmentSplit> seg_map;
    if (std::ifstream seg_file(directory / "segments.tsv"); seg_file) {
        std::string sline;
        while (std::getline(seg_file, sline)) {
            std::istringstream row(sline);
            std::string name, ro_s, data_s, sz_s, extra;
            if ((row >> name >> ro_s >> data_s >> sz_s) && !(row >> extra)) {
                seg_map[name] = SegmentSplit{hex(ro_s), hex(data_s), hex(sz_s)};
            }
        }
    }
    std::ifstream manifest(directory / "modules.tsv");
    if (!manifest) throw std::runtime_error("Could not open the linked module manifest");
    std::string line;
    size_t registered = 0;
    g_module_sizes.clear();
    while (std::getline(manifest, line)) {
        std::istringstream row(line);
        std::string name, base, size, id, extra;
        if (!(row >> name >> base >> size >> id) || row >> extra)
            throw std::invalid_argument("Invalid linked module manifest row");
        if (name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
            throw std::invalid_argument("Invalid linked module name");
        const auto address = hex(base);
        const auto bytes = hex(size);
        const auto seg_it = seg_map.find(name);
        if (seg_it != seg_map.end() && seg_it->second.size == bytes) {
            arena.map_image(address, bytes, directory / (name + ".img"),
                            seg_it->second.ro_offset, seg_it->second.data_offset);
        } else {
            arena.map_image(address, bytes, directory / (name + ".img"));
        }
        if (const auto *module = find_module(name)) {
            if (id != module->id)
                throw std::invalid_argument("Linked module differs from the recompiled build: " + name);
            runtime.register_image(address, bytes, {module->table, module->table_size}, module->base);
            g_module_sizes[module->name] = static_cast<size_t>(bytes);
            ++registered;
        }
    }
    if (!manifest.eof() || registered != std::size(compiled_modules)) throw std::runtime_error("Incomplete linked module manifest");
}
}


#ifdef _WIN32
namespace {
// A fault inside the runtime or a graphics driver DLL ends the process with no message, because
// nothing here handles a Windows exception. Name the exception, the faulting module and offset, and
// the return addresses of the frames, so a report from a machine without a debugger still says
// where the process died.
void print_address(std::ostream &out, void *address) {
    const auto value = reinterpret_cast<uintptr_t>(address);
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &module) || !module) {
        out << "0x" << std::hex << value << std::dec;
        return;
    }
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    const wchar_t *name = path;
    for (const wchar_t *p = path; *p; ++p)
        if (*p == L'\\' || *p == L'/') name = p + 1;
    char narrow[MAX_PATH]{};
    if (length) WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, MAX_PATH, nullptr, nullptr);
    out << (narrow[0] ? narrow : "?") << "+0x" << std::hex
        << (value - reinterpret_cast<uintptr_t>(module)) << std::dec;
}

// Walk a loaded module's PE export table and name the function that holds the given offset from
// its base. The Vulkan loader exports every vk function as a small trampoline, so the frame that
// called into a driver names the API call; a driver module that exports nothing yields nothing.
const char *export_name_for_offset(HMODULE module, uintptr_t offset) {
    thread_local char buffer[64];
    const auto base = reinterpret_cast<const uint8_t *>(module);
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    const size_t image_size = nt->OptionalHeader.SizeOfImage;
    const auto inside_image = [image_size](size_t rva, size_t size) {
        return rva != 0 && rva < image_size && size <= image_size - rva;
    };
    if (nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT) return nullptr;
    const auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (dir.Size < sizeof(IMAGE_EXPORT_DIRECTORY) || !inside_image(dir.VirtualAddress, dir.Size)) return nullptr;
    const auto exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY *>(base + dir.VirtualAddress);
    if (!exports->NumberOfFunctions || exports->NumberOfFunctions > 65536 ||
        exports->NumberOfNames > 65536 ||
        !inside_image(exports->AddressOfFunctions, exports->NumberOfFunctions * sizeof(uint32_t)) ||
        !inside_image(exports->AddressOfNames, exports->NumberOfNames * sizeof(uint32_t)) ||
        !inside_image(exports->AddressOfNameOrdinals, exports->NumberOfNames * sizeof(uint16_t)))
        return nullptr;
    const auto functions = reinterpret_cast<const uint32_t *>(base + exports->AddressOfFunctions);
    const auto names = reinterpret_cast<const uint32_t *>(base + exports->AddressOfNames);
    const auto ordinals = reinterpret_cast<const uint16_t *>(base + exports->AddressOfNameOrdinals);
    uint32_t best = UINT32_MAX;
    for (uint32_t i = 0; i < exports->NumberOfFunctions; ++i) {
        const uint32_t rva = functions[i];
        if (!inside_image(rva, 1) || rva > offset ||
            (rva >= dir.VirtualAddress && rva - dir.VirtualAddress < dir.Size))
            continue; // An RVA in the export directory refers to a forwarding string.
        if (best == UINT32_MAX || rva > functions[best]) best = i;
    }
    if (best == UINT32_MAX || offset - functions[best] >= 4096) return nullptr;
    for (uint32_t i = 0; i < exports->NumberOfNames; ++i) {
        if (ordinals[i] != best || !inside_image(names[i], 1)) continue;
        const auto name = reinterpret_cast<const char *>(base + names[i]);
        const size_t max_length = std::min(sizeof buffer - 1, image_size - names[i]);
        size_t length = 0;
        while (length < max_length && name[length]) ++length;
        std::memcpy(buffer, name, length);
        buffer[length] = '\0';
        return buffer;
    }
    return nullptr;
}

void print_native_stack() {
    void *frames[32]{};
    const USHORT count = CaptureStackBackTrace(0, 32, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        const auto value = reinterpret_cast<uintptr_t>(frames[i]);
        std::cerr << "  #" << i << ' ';
        HMODULE module = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(frames[i]), &module) && module) {
            print_address(std::cerr, frames[i]);
            if (const char *export_name = export_name_for_offset(module, value - reinterpret_cast<uintptr_t>(module)))
                std::cerr << " (" << export_name << ")";
        } else {
            std::cerr << "0x" << std::hex << value << std::dec;
        }
        std::cerr << '\n';
    }
}

LONG WINAPI report_unhandled_exception(EXCEPTION_POINTERS *info);

// abort() (std::terminate's default, a failed assert, a driver's own abort) never reaches the
// unhandled-exception filter: without this the process ends with exit code 3 and no log line.
void report_abort(int) {
    std::cerr << "\n[PC CRASH] abort()\n";
    print_native_stack();
    std::cerr.flush();
    _exit(3);
}

// A graphics driver may install its own unhandled-exception filter when the device is created,
// after ours, and a crash then leaves no report. Put ours back, and name the module that replaced it.
void keep_crash_filter() {
    std::thread([] {
        bool reported = false;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            const auto previous = SetUnhandledExceptionFilter(report_unhandled_exception);
            if (previous == report_unhandled_exception || !previous || reported) continue;
            reported = true;
            std::cerr << "[RED] [PC] another module replaced the crash filter (";
            print_address(std::cerr, reinterpret_cast<void *>(previous));
            std::cerr << "); restored\n";
        }
    }).detach();
}

LONG WINAPI report_unhandled_exception(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record = info ? info->ExceptionRecord : nullptr;
    std::cerr << "\n[PC CRASH] exception 0x" << std::hex << (record ? record->ExceptionCode : 0u)
              << std::dec << " at ";
    print_address(std::cerr, record ? record->ExceptionAddress : nullptr);
    const bool memory_fault = record && (record->ExceptionCode == 0xc0000005u || record->ExceptionCode == 0xc0000006u);
    if (memory_fault && record->NumberParameters >= 2) {
        std::cerr << (record->ExceptionInformation[0] ? " writing " : " reading ")
                  << "0x" << std::hex << record->ExceptionInformation[1] << std::dec;
    }
    std::cerr << '\n';
    // The NVN operations the replay reached on this thread, oldest first: a driver that faults
    // while recording a command names the operation that reached it.
#ifdef INKYPAINT_AOT_VULKAN
    uint32_t ops[16]{}, sizes[16]{};
    if (const size_t trace_count = nvk::last_replay_ops(ops, sizes, 16)) {
        std::cerr << "[PC CRASH] last NVN records:";
        for (size_t i = 0; i < trace_count; ++i) std::cerr << ' ' << ops[i] << '/' << sizes[i];
        std::cerr << '\n';
    }
#endif
    print_native_stack();
    // The NVN calls the faulting thread made, oldest first: a driver fault names the operation
    // that reached it, whether it came through the command stream or a synchronous call.
    uint64_t calls[12]{};
    if (const size_t call_count = pc_aot::last_nvn_calls(calls, 12)) {
        std::cerr << "[PC CRASH] last NVN calls:";
        for (size_t i = 0; i < call_count; ++i) {
            if (const char *name = pc_aot::nvn_name_for_entry(calls[i]))
                std::cerr << ' ' << name;
            else
                std::cerr << " 0x" << std::hex << calls[i] << std::dec;
        }
        std::cerr << '\n';
    }
    std::cerr.flush();
    return EXCEPTION_EXECUTE_HANDLER;
}
} // namespace
#endif
#ifndef _WIN32
namespace {
void write_str_fd(int fd, const char *s) {
    if (!s) return;
    size_t n = 0;
    while (s[n]) ++n;
    (void)::write(fd, s, n);
}

void write_hex_fd(int fd, uint64_t val) {
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    static constexpr char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) buf[2 + i] = hex[(val >> (60 - 4 * i)) & 0xf];
    buf[18] = '\0';
    (void)::write(fd, buf, 18);
}

void report_linux_signal(int sig, siginfo_t *info, void *) {
    const int fd = STDERR_FILENO;
    write_str_fd(fd, "\n[PC CRASH] signal ");
    char sigbuf[16];
    int n = 0;
    int v = sig;
    if (v <= 0) sigbuf[n++] = '0';
    else {
        char tmp[16];
        int tn = 0;
        while (v > 0 && tn < 15) { tmp[tn++] = char('0' + (v % 10)); v /= 10; }
        while (tn > 0) sigbuf[n++] = tmp[--tn];
    }
    (void)::write(fd, sigbuf, static_cast<size_t>(n));
    if (info) {
        const auto addr = reinterpret_cast<uintptr_t>(info->si_addr);
        write_str_fd(fd, " fault_addr=");
        write_hex_fd(fd, static_cast<uint64_t>(addr));
        if (g_membase && addr >= g_membase && addr - g_membase < (1ull << 39)) {
            write_str_fd(fd, " (guest ");
            write_hex_fd(fd, static_cast<uint64_t>(addr - g_membase));
            write_str_fd(fd, ")");
        }
    }
    write_str_fd(fd, "\n");
    void *frames[32]{};
    const int count = backtrace(frames, 32);
    if (count > 0) backtrace_symbols_fd(frames, count, fd);
    _exit(128 + (sig & 0x7f));
}

void install_linux_crash_handlers() {
    struct sigaction sa{};
    sa.sa_sigaction = report_linux_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);
    sigaction(SIGABRT, &sa, nullptr);
}
} // namespace
#endif

// An exception nothing caught: name it before the process ends. std::terminate then calls abort(),
// whose handler (report_abort on Windows, report_linux_signal elsewhere) prints the stack.
[[noreturn]] void report_terminate() {
    std::cerr << "\n[PC CRASH] std::terminate";
    if (const auto current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception &e) {
            std::cerr << ": uncaught exception: " << e.what();
        } catch (...) {
            std::cerr << ": uncaught exception of an unknown type";
        }
    }
    std::cerr << std::endl;
    std::abort();
}

int main(int argc, char **argv) {
    std::set_terminate(report_terminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(report_unhandled_exception);
    std::signal(SIGABRT, report_abort);
    keep_crash_filter();
#else
    // Prevent OpenSSL / socket writes to peer-closed sockets from silently killing the process with SIGPIPE.
    std::signal(SIGPIPE, SIG_IGN);
    install_linux_crash_handlers();
#endif
#ifdef __linux__
    // Development only: with Yama's ptrace_scope=1, only an ancestor may attach a debugger, and the
    // launcher starts the game. DM_PC_ALLOW_DEBUGGER=1 lets gdb -p attach to a running game.
    if (const char *dbg = std::getenv("DM_PC_ALLOW_DEBUGGER"); dbg && std::strcmp(dbg, "1") == 0) {
        ::prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
        std::fprintf(stderr, "[PC] DM_PC_ALLOW_DEBUGGER=1: any process of this user may attach a debugger\n");
    }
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
            if (const auto *aoc_dir = std::getenv("DM_AOC_DIR"); aoc_dir && *aoc_dir) {
                horizon.romfs.set_aoc_dir(aoc_dir);
            } else if (const auto *wd = std::getenv("DM_WORK_DIR"); wd && *wd) {
                const auto cand = std::filesystem::path(wd) / "aoc";
                if (std::filesystem::is_directory(cand)) horizon.romfs.set_aoc_dir(cand);
            } else if (const auto *romfs = std::getenv("DM_ROMFS"); romfs && *romfs) {
                const auto cand = std::filesystem::path(romfs).parent_path().parent_path() / "aoc";
                if (std::filesystem::is_directory(cand)) horizon.romfs.set_aoc_dir(cand);
            }
            if (const auto *mods_dir = std::getenv("DM_MODS_DIR"); mods_dir && *mods_dir) {
                const auto *mods_off = std::getenv("DM_MODS_OFF");
                horizon.romfs.set_mods(mods_dir, mods_off ? mods_off : "");
            }
            const auto *main_module = find_module("main");
            if (argc == 4) {
                horizon.read_profile(argv[3], main_module ? main_module->id : "");
            }
            if (const auto *mods_dir = std::getenv("DM_MODS_DIR"); mods_dir && *mods_dir) {
                const auto *mods_off = std::getenv("DM_MODS_OFF");
                pc_aot::plugins::load({arena, runtime, mods_dir, mods_off ? mods_off : "",
                                       pc_aot::splatoon3_version(main_module ? main_module->id : ""),
                                       horizon.program_id ? horizon.program_id : 0x0100C2500FC20000ull});
                for (const auto &module : compiled_modules)
                    pc_aot::plugins::add_module(module.name, module.base, g_module_sizes[module.name]);
            }
            pc_aot::global_kbm_input().configure_from_env();
            {
                std::filesystem::path work_dir;
                if (const auto *wd = std::getenv("DM_WORK_DIR"); wd && *wd) {
                    work_dir = wd;
                } else if (const auto *ini = std::getenv("DM_PC_SETTINGS_INI"); ini && *ini) {
                    work_dir = std::filesystem::path(ini).parent_path();
                } else {
                    work_dir = std::filesystem::path(argv[1]).parent_path().parent_path();
                }
                std::string title_id = "0100C2500FC20000";
                if (const auto *tid = std::getenv("DM_TITLE_ID"); tid && *tid) title_id = tid;
                pc_aot::ui_icons_init(work_dir, title_id);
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
                if (const auto *vs = std::getenv("DM_PC_VSYNC")) vk_cfg.vsync = std::atoi(vs) != 0;
                if (const auto *pf = std::getenv("DM_PC_PRESENT_FILTER")) vk_cfg.present_linear = std::atoi(pf) != 0;
                if (const auto *sh = std::getenv("DM_PC_SHADOWS")) vk_cfg.shadows = std::atoi(sh) != 0;
                if (const auto *an = std::getenv("DM_PC_ANISOTROPY"); an && *an) {
                    const float f = std::strtof(an, nullptr);
                    if (std::isfinite(f) && f >= 0.0f) vk_cfg.anisotropy_override = std::clamp(f, 0.0f, 16.0f);
                }
                if (const auto *lb = std::getenv("DM_PC_TEX_LOD_BIAS"); lb && *lb) {
                    const float f = std::strtof(lb, nullptr);
                    if (std::isfinite(f)) vk_cfg.texture_lod_bias = std::clamp(f, -4.0f, 4.0f);
                }
                if (const auto *tv = std::getenv("DM_PC_TV_RESOLUTION"); tv && *tv) {
                    const std::string_view sv(tv);
                    if (sv == "720p" || sv == "1280x720") { vk_cfg.window_width = 1280; vk_cfg.window_height = 720; }
                    else if (sv == "1080p" || sv == "1920x1080") { vk_cfg.window_width = 1920; vk_cfg.window_height = 1080; }
                    else if (sv == "1440p" || sv == "2560x1440") { vk_cfg.window_width = 2560; vk_cfg.window_height = 1440; }
                    else if (sv == "2160p" || sv == "3840x2160" || sv == "4k") { vk_cfg.window_width = 3840; vk_cfg.window_height = 2160; }
                }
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
                vk_engine = std::make_unique<nvk::VulkanNvnEngine>(horizon, vk_cfg);
                if (vk_cfg.windowed && vk_cfg.aspect_mode == 1u && horizon.operation_mode == 1u &&
                    vk_engine->has_screen_ui_shaders()) {
                    horizon.backing_render_w = 3840;
                    horizon.backing_render_h = 1080;
                }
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
                    pc_aot::plugins::on_exit();
                    horizon.threads.stop();
                    horizon.gpu_backend = nullptr;
                }
            } shutdown_guard{horizon};
            pc_aot::install_nvn_entry_points(runtime);
            // The presence file and team light reader (game_status.cpp, build-gated); stopped
            // before the guest threads, and it removes the presence file.
            pc_aot::GameStatusHandle game_status;
            if (main_module) {
                const auto sz_it = g_module_sizes.find(main_module->name);
                install_sead_aspect_hooks(arena, runtime, horizon, main_module->base,
                                          sz_it != g_module_sizes.end() ? sz_it->second : 0);
                install_splatoon3_kbm_and_ui_hooks(arena, runtime, main_module);
                if (main_module->id) game_status = pc_aot::start_game_status(arena, main_module->id, main_module->base);
            }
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
                    pc_aot::plugins::add_import(step.name, addr);
                }
            }
            std::unordered_set<uint64_t> registered_override_addrs;
            for (const auto &step : pc_aot::read_startup(dir / "startup-overrides.tsv", true)) {
                const auto *module = find_module(step.module);
                if (!module) throw std::runtime_error("Override module was not recompiled: " + step.module);
                const uint64_t addr = module_address(arena, *module, step.offset);
                // Record original SDK addresses for overrides that wrap the SDK implementation.
                horizon.shared_fonts.register_engine_orig(step.name, addr);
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
                runtime.register_override(addr, pc_aot::plugins::install(step.name, addr, service));
            }
            pc_aot::plugins::game_loaded();
            pc_aot::plugins::game_starts();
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
