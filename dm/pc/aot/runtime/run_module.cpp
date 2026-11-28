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
                if (const auto *fps = std::getenv("DM_PC_FPS")) vk_cfg.target_fps = static_cast<uint32_t>(std::max(0, std::atoi(fps)));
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
                    vk_cfg.target_fps = 0;
                    // The build tool runs this guest in a separate process with a temporary save.
                    // Present can run on a guest worker thread. Exit after the cache has been committed.
                    vk_cfg.prewarm_complete = [](bool saved) { std::_Exit(saved ? 0 : 1); };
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
