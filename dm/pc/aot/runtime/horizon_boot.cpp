// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"
#include "plugin_host.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>

#include <stdexcept>
#include <string>
#include <thread>

namespace pc_aot {
namespace {
constexpr uint32_t InvalidHandle = 0xe401;
constexpr uint32_t TimedOut = 0xea01;
constexpr uint32_t Cancelled = 0xec01;
constexpr uint32_t InvalidEnum = 0xf001;
constexpr uint32_t SessionClosed = 0xf601;
constexpr uint32_t SyntheticResourceLimitHandle = 0x30001;
constexpr auto VsyncPeriod = std::chrono::nanoseconds(1'000'000'000 / 60);
constexpr uint64_t AliasBase = 0x1105400000;
constexpr uint64_t AliasSize = 0x1000000000;
constexpr uint64_t HeapBase = 0x2105400000;
constexpr uint64_t HeapSize = 0x400000000;
constexpr uint64_t AslrBase = 0x8000000;
constexpr uint64_t StackAreaSize = 0x80000000;
constexpr uint64_t UserExceptionCtxBase = BootTlsBase - 0x4000;

uint32_t get_info(HorizonBoot &horizon, uint64_t type, uint64_t sub, uint64_t tls, uint64_t &out_value) {
    out_value = 0;
    switch (type) {
    case 0: out_value = GuestCoreMask; return 0;
    case 1: out_value = 0; return 0; // priority mask
    case 2: out_value = AliasBase; return 0;
    case 3: out_value = AliasSize; return 0;
    case 4: out_value = HeapBase; return 0;
    case 5: out_value = HeapSize; return 0;
    case 6: case 21: case 25: out_value = horizon.app_pool; return 0;
    case 7: case 22: case 26: out_value = horizon.initial_memory + horizon.heap_size + horizon.alias_mapped_bytes; return 0;
    case 8: out_value = 0; return 0; // debugger attached
    case 9: out_value = SyntheticResourceLimitHandle; return 0; // ResourceLimit handle
    case 10: out_value = 0; return 0; // IdleTickCount
    case 11: { // entropy values stay fixed for the process and differ by sub-ID
        static const auto entropy = [] {
            std::array<uint64_t, 4> values{};
            std::random_device random;
            for (auto &value : values)
                value = (static_cast<uint64_t>(random()) << 32) | random();
            return values;
        }();
        if (sub >= entropy.size()) return InvalidEnum;
        out_value = entropy[sub];
        return 0;
    }
    case 12: out_value = AslrBase; return 0;
    case 13: out_value = (uint64_t(1) << 39) - AslrBase; return 0;
    case 14: out_value = BootStackBase; return 0;
    case 15: out_value = StackAreaSize; return 0;
    case 16: case 27: out_value = horizon.system_resource; return 0;
    case 17: out_value = std::min<uint64_t>(horizon.system_resource, 0x400000); return 0;
    case 18: case 65002: out_value = horizon.program_id; return 0;
    case 19: { // UserExceptionContextAddress
        if (!horizon.user_exception_ctx_addr) {
            if (horizon.arena.query(UserExceptionCtxBase).state == GuestArena::State::Free) {
                horizon.arena.commit(UserExceptionCtxBase, 0x1000, GuestArena::State::Normal);
            }
            horizon.user_exception_ctx_addr = UserExceptionCtxBase;
        }
        out_value = horizon.user_exception_ctx_addr;
        return 0;
    }
    case 20: out_value = tls + 0x200; return 0;
    case 23: out_value = 1; return 0; // application process
    case 24: out_value = 96; return 0; // FreeThreadCount
    case 28: out_value = 0; return 0; // no extra alias region
    case 29: case 30: case 31: case 32: out_value = 0; return 0; // no remote GPU region
    case 33: out_value = 0x1000; return 0;
    case 65000: out_value = 0; return 0; // Atmosphere IsEmummc
    case 65001: out_value = 0xFFFF8001ull; return 0; // Atmosphere MesosphereCurrentProcess (used by exlaunch)
    default: {
        static std::unordered_set<uint64_t> logged;
        if (logged.insert(type).second) {
            std::cerr << "[Horizon] GetInfo unsupported type=" << type << " sub=" << sub << " -> InvalidEnum\n";
        }
        return InvalidEnum;
    }
    }
}

void create_transfer_memory(Ctx *context, HorizonBoot &horizon) {
    const auto address = context->x[1], size = context->x[2];
    const auto owner = static_cast<uint32_t>(context->x[3]);
    if (address % 0x1000) context->x[0] = 0xcc01; // InvalidAddress
    else if (!size || size % 0x1000) context->x[0] = 0xca01; // InvalidSize
    else if (owner != 0 && owner != 1 && owner != 3) context->x[0] = 0xd801;
    else if (!address || horizon.arena.writable(address, size).empty()) context->x[0] = 0xd401;
    else if (horizon.transfer_memory.size() >= 4096 || horizon.next_transfer_handle == FirstWorkerHandle)
        context->x[0] = 0xce01; // OutOfResource
    else {
        const uint32_t handle = horizon.next_transfer_handle++;
        horizon.transfer_memory.emplace(handle, HorizonBoot::TransferMemory{address, size, owner});
        context->x[0] = 0;
        context->x[1] = handle;
    }
}

void wait_vsync(Ctx *ctx, HorizonBoot &horizon, std::unique_lock<std::mutex> &lock) {
    const auto handles = ctx->x[1];
    const auto count = static_cast<int32_t>(ctx->x[2]);
    const auto timeout = static_cast<int64_t>(ctx->x[3]);
    ctx->x[1] = UINT32_MAX;
    if (count < 0 || count > 64) {
        ctx->x[0] = 0xee01; // OutOfRange
        return;
    }
    if (count == 0) {
        lock.unlock();
        ctx->x[0] = horizon.threads.wait_cancelled_only(timeout);
        return;
    }
    const size_t size = sizeof(uint32_t) * count;
    const auto bytes = horizon.arena.readable_prefix(handles, size);
    if (bytes.size() != size) {
        ctx->x[0] = 0xe601; // InvalidPointer
        return;
    }

    if (count == 1) {
        uint32_t single = 0;
        std::memcpy(&single, bytes.data(), sizeof single);
        if (const auto ev = horizon.generic_events.find(single); ev != horizon.generic_events.end()) {
            if (ev->second->signaled) {
                if (ev->second->auto_clear) ev->second->signaled = false;
                ctx->x[0] = 0;
                ctx->x[1] = 0;
                return;
            }
            if (timeout == 0) {
                ctx->x[0] = TimedOut;
                return;
            }
            if (horizon.threads.consume_cancel()) {
                ctx->x[0] = Cancelled;
                return;
            }
            const auto ready_fn = [&] {
                const auto it = horizon.generic_events.find(single);
                return it == horizon.generic_events.end()
                    || it->second->signaled
                    || horizon.threads.has_cancel()
                    || horizon.threads.is_stopping();
            };
            if (timeout > 0) horizon.event_cv.wait_for(lock, std::chrono::nanoseconds(timeout), ready_fn);
            else horizon.event_cv.wait(lock, ready_fn);
            const auto it = horizon.generic_events.find(single);
            if (it == horizon.generic_events.end()) {
                ctx->x[0] = InvalidHandle;
                return;
            }
            if (it->second->signaled) {
                if (it->second->auto_clear) it->second->signaled = false;
                ctx->x[0] = 0;
                ctx->x[1] = 0;
                return;
            }
            if (horizon.threads.consume_cancel()) {
                ctx->x[0] = Cancelled;
                return;
            }
            if (horizon.threads.is_stopping()) {
                lock.unlock();
                horizon.threads.check_interrupt(*ctx);
                ctx->x[0] = TimedOut;
                return;
            }
            ctx->x[0] = TimedOut;
            return;
        }
        if (horizon.vsync_events.find(single) == horizon.vsync_events.end()) {
            lock.unlock();
            uint32_t tres = 0;
            if (horizon.threads.wait_handle(single, timeout, tres)) {
                ctx->x[0] = tres;
                ctx->x[1] = tres == 0 ? 0u : UINT32_MAX;
                return;
            }
            ctx->x[0] = InvalidHandle;
            return;
        }
    }

    std::array<uint32_t, 64> wait_handles{};
    for (int32_t index = 0; index < count; ++index)
        std::memcpy(&wait_handles[index], bytes.data() + index * sizeof(uint32_t), sizeof(uint32_t));

    auto ready = HorizonBoot::VsyncClock::time_point::max();
    uint32_t selected = 0;
    bool has_vsync = false;
    const auto now = HorizonBoot::VsyncClock::now();
    for (int32_t index = 0; index < count; ++index) {
        const uint32_t handle = wait_handles[index];
        if (const auto ge = horizon.generic_events.find(handle); ge != horizon.generic_events.end()) {
            if (ge->second->signaled) {
                if (ge->second->auto_clear) ge->second->signaled = false;
                ctx->x[0] = 0;
                ctx->x[1] = static_cast<uint32_t>(index);
                return;
            }
            continue;
        }
        if (const auto event = horizon.vsync_events.find(handle); event != horizon.vsync_events.end()) {
            if (event->second <= now) {
                ctx->x[0] = 0;
                ctx->x[1] = static_cast<uint32_t>(index);
                return;
            }
            has_vsync = true;
            if (event->second < ready) {
                selected = static_cast<uint32_t>(index);
                ready = event->second;
            }
            continue;
        }
        const int tstate = horizon.threads.thread_state(handle);
        if (tstate == 1) {
            ctx->x[0] = 0;
            ctx->x[1] = static_cast<uint32_t>(index);
            return;
        }
        if (tstate == 0) continue;
        ctx->x[0] = InvalidHandle;
        return;
    }

    if (timeout == 0) {
        ctx->x[0] = TimedOut;
        return;
    }
    if (horizon.threads.consume_cancel()) {
        ctx->x[0] = Cancelled;
        return;
    }

    auto scan_ready = [&]() -> int32_t {
        for (int32_t index = 0; index < count; ++index) {
            const uint32_t handle = wait_handles[index];
            if (const auto ge = horizon.generic_events.find(handle);
                ge != horizon.generic_events.end() && ge->second->signaled) {
                if (ge->second->auto_clear) ge->second->signaled = false;
                return index;
            }
            if (horizon.threads.thread_state(handle) == 1) return index;
        }
        return -1;
    };
    auto any_ready_or_cancel = [&] {
        for (int32_t index = 0; index < count; ++index) {
            const uint32_t handle = wait_handles[index];
            if (const auto ge = horizon.generic_events.find(handle);
                ge != horizon.generic_events.end() && ge->second->signaled)
                return true;
            if (horizon.threads.thread_state(handle) == 1) return true;
        }
        return horizon.threads.has_cancel() || horizon.threads.is_stopping();
    };

    constexpr int64_t MaxWaitNs = int64_t(365) * 24 * 3600 * 1'000'000'000LL;
    const bool has_timeout = timeout > 0 && timeout < MaxWaitNs;
    const auto timeout_tp = has_timeout ? now + std::chrono::nanoseconds(timeout) : HorizonBoot::VsyncClock::time_point::max();
    if (has_vsync || has_timeout) {
        const auto deadline = std::min(ready, timeout_tp);
        horizon.event_cv.wait_until(lock, deadline, any_ready_or_cancel);
    } else {
        horizon.event_cv.wait(lock, any_ready_or_cancel);
    }

    if (const int32_t idx = scan_ready(); idx >= 0) {
        ctx->x[0] = 0;
        ctx->x[1] = static_cast<uint32_t>(idx);
        return;
    }
    if (horizon.threads.consume_cancel()) {
        ctx->x[0] = Cancelled;
        return;
    }
    if (horizon.threads.is_stopping()) {
        lock.unlock();
        horizon.threads.check_interrupt(*ctx);
        ctx->x[0] = TimedOut;
        return;
    }
    if (has_vsync && HorizonBoot::VsyncClock::now() >= ready && (!has_timeout || ready <= timeout_tp)) {
        ctx->x[0] = 0;
        ctx->x[1] = selected;
        return;
    }
    ctx->x[0] = TimedOut;
}

void query_memory_at(Ctx *ctx, GuestArena &arena, uint64_t address) {
    // QueryMemory / QueryProcessMemory. The second output (page info) is returned in x1.
    struct MemoryInfo {
        uint64_t address, size;
        uint32_t state, attribute, permission, ipc_count, device_count, padding;
    };
    static_assert(sizeof(MemoryInfo) == 0x28);
    const auto region = arena.query(address);
    auto output = arena.writable(ctx->x[0], sizeof(MemoryInfo));
    if (output.empty()) {
        ctx->x[0] = (102u << 9) | 1u; // kernel InvalidAddress
        return;
    }
    const uint32_t permission = region.state == GuestArena::State::Free ? 0 : region.permission;
    const MemoryInfo info{region.address, region.size, static_cast<uint32_t>(region.state), region.attribute, permission, 0, 0, 0};
    std::memcpy(output.data(), &info, sizeof info);
    ctx->x[0] = 0;
    ctx->x[1] = 0;
}

void query_memory(Ctx *ctx, GuestArena &arena) {
    query_memory_at(ctx, arena, ctx->x[2]);
}
} // namespace

uint32_t HorizonBoot::create_vsync_event() {
    std::lock_guard lock(mutex);
    if (vsync_events.size() >= 4096 || next_vsync_handle == 0x100000) return 0;
    const uint32_t handle = next_vsync_handle++;
    vsync_events.emplace(handle, VsyncClock::now() + VsyncPeriod);
    return handle;
}

uint32_t HorizonBoot::create_event(bool initially_signaled, bool auto_clear) {
    std::lock_guard lock(mutex);
    if (generic_events.size() >= 4096 || next_event_handle == 0x140000) return 0;
    const uint32_t handle = next_event_handle++;
    generic_events.emplace(handle, std::make_shared<GenericEvent>(GenericEvent{initially_signaled, auto_clear}));
    return handle;
}

void HorizonBoot::signal_event(uint32_t handle) {
    {
        std::lock_guard lock(mutex);
        if (const auto it = generic_events.find(handle); it != generic_events.end())
            it->second->signaled = true;
    }
    event_cv.notify_all();
}

void HorizonBoot::set_nvn_api(std::string_view value) {
    auto component = [](std::string_view text) {
        uint32_t output = 0;
        const auto end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, output);
        if (result.ec != std::errc{} || result.ptr != end || output > INT32_MAX)
            throw std::runtime_error("Invalid NVN API version");
        return output;
    };
    const auto dot = value.find('.');
    if (dot == std::string_view::npos) throw std::runtime_error("Expected NVN API version major.minor");
    const auto major = component(value.substr(0, dot));
    const auto minor = component(value.substr(dot + 1));
    nvn_api_major = major;
    nvn_api_minor = minor;
}

void HorizonBoot::sync_dynamic_resolution() {
    const uint64_t display = display_buffer_addr.load(std::memory_order_acquire);
    if (!display) return;
    constexpr float kBase16x9 = 16.0f / 9.0f;
    uint32_t target_w = 1920;
    uint32_t target_h = 1080;
    if (aspect_mode.load(std::memory_order_relaxed) == 1u && backing_render_w > 1920u && backing_render_h >= 720u) {
        const float min_ar = 512.0f / static_cast<float>(backing_render_h);
        const float max_ar = static_cast<float>(backing_render_w) / 360.0f;
        const float win_ar = std::clamp(window_aspect.load(std::memory_order_relaxed), min_ar, max_ar);
        if (std::fabs(win_ar - kBase16x9) / kBase16x9 >= 0.015f) {
            const float max_ar = static_cast<float>(backing_render_w) / static_cast<float>(backing_render_h);
            if (win_ar <= max_ar) {
                target_h = backing_render_h;
                const uint32_t rounded = static_cast<uint32_t>(
                    std::lround(static_cast<double>(target_h) * static_cast<double>(win_ar) / 16.0)) * 16u;
                target_w = std::clamp(rounded, 512u, backing_render_w);
            } else {
                target_w = backing_render_w;
                const uint32_t rounded = static_cast<uint32_t>(
                    std::lround(static_cast<double>(target_w) / static_cast<double>(win_ar) / 8.0)) * 8u;
                target_h = std::clamp(rounded, 360u, backing_render_h);
            }
        }
    }
    const float target_ar = static_cast<float>(target_w) / static_cast<float>(target_h);
    const uint64_t extent = (uint64_t(target_w) << 32) | target_h;
    const uint64_t prev_extent = live_render_extent.exchange(extent, std::memory_order_relaxed);
    render_aspect.store(target_ar, std::memory_order_relaxed);

    bool applied = false;
    if (gfxmgr_instance_bss) {
        if (const auto slot = arena.readable_prefix(gfxmgr_instance_bss, sizeof(uint64_t)); slot.size() == sizeof(uint64_t)) {
            uint64_t gfxmgr = 0;
            std::memcpy(&gfxmgr, slot.data(), sizeof gfxmgr);
            if (gfxmgr) {
                if (auto sz = arena.writable(gfxmgr + 904, 8); sz.size() == 8) {
                    uint32_t cur[2]{};
                    std::memcpy(cur, sz.data(), sizeof cur);
                    if (cur[0] >= 320u && cur[0] <= 4096u && cur[1] >= 240u && cur[1] <= 2160u &&
                        (cur[0] != target_w || cur[1] != target_h)) {
                        cur[0] = target_w;
                        cur[1] = target_h;
                        std::memcpy(sz.data(), cur, sizeof cur);
                        applied = true;
                    }
                }
            }
        }
    }
    if (auto crop_mem = arena.writable(display + 82, 18); crop_mem.size() == 18) {
        int32_t crop[4]{};
        std::memcpy(crop, crop_mem.data() + 2, sizeof crop);
        if (crop[0] != 0 || crop[1] != 0 ||
            crop[2] != static_cast<int32_t>(target_w) || crop[3] != static_cast<int32_t>(target_h)) {
            crop[0] = 0;
            crop[1] = 0;
            crop[2] = static_cast<int32_t>(target_w);
            crop[3] = static_cast<int32_t>(target_h);
            std::memcpy(crop_mem.data() + 2, crop, sizeof crop);
            crop_mem[0] = 1; // mCropDirty = 1
            applied = true;
        }
    }
    if (applied || prev_extent != extent) {
        static uint32_t logged_w = 0, logged_h = 0;
        if (logged_w != target_w || logged_h != target_h) {
            logged_w = target_w;
            logged_h = target_h;
            std::cerr << "[PC Aspect] live render resolution -> " << target_w << "x" << target_h
                      << " (aspect " << target_ar << ", backing " << backing_render_w << "x" << backing_render_h << ")\n";
        }
    }
}

void HorizonBoot::read_profile(const std::filesystem::path &path, std::string_view main_build_id) {
    std::ifstream profile(path);
    if (!profile) throw std::runtime_error("Could not open the nxnative game profile");
    std::string line;
    while (std::getline(profile, line)) {
        std::istringstream fields(line);
        std::string key, value;
        if (!(fields >> key >> value)) continue;
        if (key == "build") {
            std::string version, module;
            if (!(fields >> version)) continue;
            while (fields >> module) {
                if (!std::string_view(module).starts_with("main=")) continue;
                const auto id = std::string_view(module).substr(5);
                if ((id.size() == 32 || id.size() == 64) && main_build_id.starts_with(id))
                    display_version = version;
            }
            continue;
        }
        if (key == "device_api") {
            set_nvn_api(value);
            continue;
        }
        if (key == "pc_fragment_zero_w") {
            unsigned location = 0;
            if (value.size() != 16 || value.find_first_not_of("0123456789abcdef") != std::string::npos ||
                !(fields >> location) || location >= 32)
                throw std::runtime_error("Invalid nxnative profile value for " + key);
            fragment_zero_w[value] |= uint32_t{1} << location;
            continue;
        }
        if (key == "op_mode") {
            operation_mode = value == "handheld" ? 0 : 1;
            continue;
        }
        if (key == "perf_mode") {
            performance_boost = value == "boost";
            continue;
        }
        uint64_t *destination = nullptr;
        if (key == "app_pool") destination = &app_pool;
        if (key == "mem_used") destination = &initial_memory;
        if (key == "sys_resource") destination = &system_resource;
        if (key == "program_id") destination = &program_id;
        if (!destination) continue;
        std::string_view number = value;
        int base = key == "program_id" ? 16 : 10;
        if (number.starts_with("0x")) {
            number.remove_prefix(2);
            base = 16;
        }
        const auto end = number.data() + number.size();
        const auto result = std::from_chars(number.data(), end, *destination, base);
        if (result.ec != std::errc{} || result.ptr != end)
            throw std::runtime_error("Invalid nxnative profile value for " + key);
    }
    if (!profile.eof() || initial_memory > app_pool || !app_pool)
        throw std::runtime_error("Invalid nxnative boot memory profile");
}

void HorizonBoot::yield(Ctx *ctx) {
    static_cast<HorizonBoot *>(ctx->rt)->threads.check_interrupt(*ctx);
}

void HorizonBoot::service(Ctx *ctx, uint32_t immediate) {
    if (!ctx->rt) throw std::logic_error("Missing AOT Horizon state");
    auto &horizon = *static_cast<HorizonBoot *>(ctx->rt);
    horizon.threads.check_interrupt(*ctx);
    if (horizon.threads.service(ctx, immediate)) return;
    // Calls that touch no shared state are answered before the process-wide lock: every guest
    // thread reads the tick and flushes the data cache often, and would otherwise queue on it.
    switch (immediate) {
    case 0x1e: // GetSystemTick(-> x0 ticks)
        ctx->x[0] = host_cntvct();
        return;
    case 0x2a: // FlushEntireDataCache
    case 0x2b: // FlushDataCache(addr=x0, size=x1)
        std::atomic_thread_fence(std::memory_order_seq_cst);
        ctx->x[0] = 0;
        return;
    default:
        break;
    }
    std::unique_lock lock(horizon.mutex);
    switch (immediate) {
    case 0x01: { // SetHeapSize
        constexpr uint64_t granularity = 0x200000;
        const uint64_t size = ctx->x[1];
        const uint64_t available = horizon.app_pool - horizon.initial_memory;
        ctx->x[1] = 0;
        if (size % granularity) ctx->x[0] = 0xca01; // InvalidSize
        else if (size > HeapSize) ctx->x[0] = 0xd001; // OutOfMemory
        else if (size > available) ctx->x[0] = 0x10801; // LimitReached
        else {
            horizon.arena.resize_heap(HeapBase, horizon.heap_size, size);
            horizon.heap_size = size;
            ctx->x[0] = 0;
            ctx->x[1] = HeapBase;
        }
        return;
    }
    case 0x02: { // SetMemoryPermission, including the module's GNU RELRO range
        const auto address = ctx->x[0];
        const auto size = ctx->x[1];
        const auto permission = static_cast<uint32_t>(ctx->x[2]);
        if (address % 0x1000) ctx->x[0] = 0xcc01; // InvalidAddress
        else if (!size || size % 0x1000) ctx->x[0] = 0xca01; // InvalidSize
        else if (permission != 0 && permission != 1 && permission != 3 && permission != 5)
            ctx->x[0] = 0xd801; // InvalidNewMemoryPermission
        else ctx->x[0] = horizon.arena.protect(address, size, permission) ? 0 : 0xdc01;
        return;
    }
    case 0x03: { // SetMemoryAttribute
        const auto address = ctx->x[0];
        const auto size = ctx->x[1];
        const auto mask = static_cast<uint32_t>(ctx->x[2]);
        const auto value = static_cast<uint32_t>(ctx->x[3]);
        if (address % 0x1000) ctx->x[0] = 0xcc01; // InvalidAddress
        else if (!size || size % 0x1000) ctx->x[0] = 0xca01; // InvalidSize
        else if ((mask & ~0x18u) || (value & ~mask)) ctx->x[0] = 0xe801; // InvalidCombination
        else ctx->x[0] = horizon.arena.set_attribute(address, size, mask, value) ? 0 : 0xdc01;
        return;
    }
    case 0x04: // MapMemory
    case 0x05: { // UnmapMemory
        const auto destination = ctx->x[0], source = ctx->x[1], size = ctx->x[2];
        if ((destination | source) & 0xfff) ctx->x[0] = 0xcc01;
        else if (!size || size & 0xfff) ctx->x[0] = 0xca01;
        else if (destination < BootStackBase || destination >= BootStackBase + StackAreaSize ||
                 size > BootStackBase + StackAreaSize - destination) ctx->x[0] = 0xdc01;
        else {
            const bool ok = immediate == 0x04 ? horizon.arena.map_stack(destination, source, size)
                                              : horizon.arena.unmap_stack(destination, source, size);
            ctx->x[0] = ok ? 0 : 0xd401;
        }
        return;
    }
    case 0x06:
        query_memory(ctx, horizon.arena);
        return;
    case 0x07: { // ExitProcess
        lock.unlock();
        plugins::on_exit();
        horizon.threads.stop();
        std::_Exit(0);
    }
    case 0x11: { // SignalEvent
        const uint32_t h = static_cast<uint32_t>(ctx->x[0]);
        if (const auto ge = horizon.generic_events.find(h); ge != horizon.generic_events.end()) {
            ge->second->signaled = true;
            horizon.event_cv.notify_all();
            ctx->x[0] = 0;
        } else {
            ctx->x[0] = InvalidHandle;
        }
        return;
    }
    case 0x12: // ClearEvent
    case 0x17: { // ResetSignal
        const uint32_t h = static_cast<uint32_t>(ctx->x[0]);
        if (const auto ge = horizon.generic_events.find(h); ge != horizon.generic_events.end()) {
            const bool was = ge->second->signaled;
            ge->second->signaled = false;
            ctx->x[0] = (immediate == 0x17 && !was) ? 0xfa01 : 0;
            return;
        }
        const auto event = horizon.vsync_events.find(h);
        if (event == horizon.vsync_events.end()) ctx->x[0] = InvalidHandle;
        else {
            const auto now = VsyncClock::now();
            if (event->second <= now) {
                event->second += ((now - event->second) / VsyncPeriod + 1) * VsyncPeriod;
                ctx->x[0] = 0;
            } else {
                ctx->x[0] = immediate == 0x17 ? 0xfa01 : 0; // InvalidState
            }
        }
        return;
    }
    case 0x13: // MapSharedMemory(handle=x0, addr=x1, size=x2, perm=x3)
    case 0x14: { // UnmapSharedMemory(handle=x0, addr=x1, size=x2)
        const auto addr = ctx->x[1], size = ctx->x[2];
        if (addr & 0xfff) ctx->x[0] = 0xcc01;
        else if (!size || (size & 0xfff)) ctx->x[0] = 0xca01;
        else if (immediate == 0x13 && ctx->x[3] != 1 && ctx->x[3] != 3) ctx->x[0] = 0xd801;
        else ctx->x[0] = InvalidHandle;
        return;
    }
    case 0x15:
        create_transfer_memory(ctx, horizon);
        return;
    case 0x16: { // CloseHandle
        const uint32_t h = static_cast<uint32_t>(ctx->x[0]);
        if (h == 0xFFFF8000u || h == 0xFFFF8001u || h == SyntheticResourceLimitHandle) {
            ctx->x[0] = 0;
            return;
        }
        bool closed_local = false;
        if (auto it = horizon.local_server_sessions.find(h); it != horizon.local_server_sessions.end()) {
            it->second->server_closed = true;
            horizon.local_server_sessions.erase(it);
            horizon.event_cv.notify_all();
            closed_local = true;
        }
        if (auto it = horizon.local_client_sessions.find(h); it != horizon.local_client_sessions.end()) {
            it->second->client_closed = true;
            horizon.local_client_sessions.erase(it);
            horizon.event_cv.notify_all();
            closed_local = true;
        }
        if (closed_local) {
            ctx->x[0] = 0;
            return;
        }
        const bool closed_ev = horizon.generic_events.erase(h) != 0;
        if (closed_ev) horizon.event_cv.notify_all();
        ctx->x[0] = horizon.threads.close(h)
            || horizon.transfer_memory.erase(h)
            || horizon.vsync_events.erase(h)
            || closed_ev
            || horizon.ipc.close(h) ? 0 : InvalidHandle;
        return;
    }
    case 0x18: // WaitSynchronization
        wait_vsync(ctx, horizon, lock);
        return;
    case 0x19: { // CancelSynchronization
        const uint32_t h = static_cast<uint32_t>(ctx->x[0]);
        const bool ok = horizon.threads.cancel_sync(h);
        if (ok) horizon.event_cv.notify_all();
        ctx->x[0] = ok ? 0 : InvalidHandle;
        return;
    }
    case 0x1f: { // ConnectToNamedPort
        const auto bytes = horizon.arena.readable_prefix(ctx->x[1], 12);
        const auto end = std::ranges::find(bytes, uint8_t{0});
        ctx->x[1] = 0;
        if (end == bytes.end()) {
            ctx->x[0] = bytes.size() == 12 ? 0xee01 : 0xcc01;
            return;
        }
        const std::string_view port(reinterpret_cast<const char *>(bytes.data()), end - bytes.begin());
        ctx->x[1] = horizon.ipc.connect(port);
        ctx->x[0] = ctx->x[1] ? 0 : port == "sm:" ? 0xce01 : 0xf201;
        return;
    }
    case 0x20: // SendSyncRequestLight
    case 0x23: // SendAsyncRequestWithUserBuffer
        ctx->x[0] = InvalidHandle;
        return;
    case 0x21: { // SendSyncRequest
        const uint32_t h = static_cast<uint32_t>(ctx->x[0]);
        auto msg = horizon.arena.writable(ctx->tpidrro_el0, 0x100);
        if (const auto it = horizon.local_client_sessions.find(h); it != horizon.local_client_sessions.end()) {
            auto sess = it->second;
            if (sess->server_closed || msg.size() < 0x100) {
                ctx->x[0] = sess->server_closed ? SessionClosed : 0xcc01;
                return;
            }
            std::memcpy(sess->message.data(), msg.data(), 0x100);
            sess->request_pending = true;
            sess->reply_pending = false;
            horizon.event_cv.notify_all();
            horizon.event_cv.wait(lock, [&] {
                return sess->reply_pending || sess->server_closed || horizon.threads.is_stopping();
            });
            if (sess->reply_pending) {
                std::memcpy(msg.data(), sess->message.data(), 0x100);
                sess->reply_pending = false;
                ctx->x[0] = sess->reply_result;
            } else {
                ctx->x[0] = SessionClosed;
            }
            return;
        }
        ctx->x[0] = horizon.ipc.send(h, msg);
        return;
    }
    case 0x22: { // SendSyncRequestWithUserBuffer
        const auto address = ctx->x[0], size = ctx->x[1];
        if (address % 0x1000) ctx->x[0] = 0xcc01;
        else if (!size || size % 0x1000) ctx->x[0] = 0xca01;
        else {
            const auto buffer = horizon.arena.writable(address, size);
            ctx->x[0] = buffer.empty() ? 0xcc01
                : horizon.ipc.send(static_cast<uint32_t>(ctx->x[2]), buffer);
        }
        return;
    }
    case 0x24: { // GetProcessId(-> x1 pid; handle=x1)
        const uint32_t h = static_cast<uint32_t>(ctx->x[1]);
        if (h == 0xFFFF8001u || h == 0xFFFF8000u || h == BootThreadHandle || horizon.threads.thread_state(h) >= 0) {
            ctx->x[0] = 0;
            ctx->x[1] = 0x80;
        } else {
            ctx->x[0] = InvalidHandle;
            ctx->x[1] = 0;
        }
        return;
    }
    case 0x25: { // GetThreadId(-> x1 tid; handle=x1)
        const uint32_t h = static_cast<uint32_t>(ctx->x[1]);
        if (h == 0xFFFF8000u || h == BootThreadHandle) {
            ctx->x[0] = 0;
            ctx->x[1] = BootThreadId;
        } else if (horizon.threads.thread_state(h) >= 0) {
            ctx->x[0] = 0;
            ctx->x[1] = h;
        } else {
            ctx->x[0] = InvalidHandle;
            ctx->x[1] = 0;
        }
        return;
    }
    case 0x26: { // Break
        std::ostringstream message;
        message << "[RED] Guest requested a break (reason 0x" << std::hex << ctx->x[0]
                << ", LR 0x" << ctx->x[30];
        if (ctx->x[2] == sizeof(uint32_t)) {
            const auto data = horizon.arena.readable_prefix(ctx->x[1], sizeof(uint32_t));
            if (data.size() == sizeof(uint32_t)) {
                uint32_t result;
                std::memcpy(&result, data.data(), sizeof result);
                message << ", result 0x" << result;
            }
        }
        uint64_t frame = ctx->x[29];
        for (unsigned depth = 0; frame && depth < 12; ++depth) {
            if (horizon.arena.writable(frame, 16).empty()) break;
            message << " <- 0x" << ld<uint64_t>(frame + 8);
            const auto next = ld<uint64_t>(frame);
            if (next <= frame) break;
            frame = next;
        }
        message << ')';
        if (ctx->x[0] & 0x80000000ull) {
            // Horizon BreakReason_NotificationOnlyFlag: non-fatal notification.
            std::cerr << message.str() << " [notification-only]\n";
            ctx->x[0] = 0;
            return;
        }
        throw std::runtime_error(message.str());
    }
    case 0x27: { // OutputDebugString(str=x0, size=x1)
        const size_t len = static_cast<size_t>(std::min<uint64_t>(ctx->x[1], 4096));
        if (len) {
            const auto text = horizon.arena.readable_prefix(ctx->x[0], len);
            if (!text.empty()) {
                std::cerr << "[guest dbg] "
                          << std::string_view(reinterpret_cast<const char *>(text.data()), text.size());
                if (text.back() != '\n') std::cerr << '\n';
            }
        }
        ctx->x[0] = 0;
        return;
    }
    case 0x28: // ReturnFromException
        ctx->x[0] = 0;
        return;
    case 0x29: { // GetInfo
        uint64_t value = 0;
        ctx->x[0] = get_info(horizon, ctx->x[1], ctx->x[3], ctx->tpidrro_el0, value);
        ctx->x[1] = value;
        return;
    }
    case 0x2c: // MapPhysicalMemory(addr=x0, size=x1)
    case 0x2d: // UnmapPhysicalMemory(addr=x0, size=x1)
    case 0x7c: // MapPhysicalMemoryUnsafe(addr=x0, size=x1)
    case 0x7d: { // UnmapPhysicalMemoryUnsafe(addr=x0, size=x1)
        const auto addr = ctx->x[0], size = ctx->x[1];
        const bool is_map = immediate == 0x2c || immediate == 0x7c;
        if (addr & 0xfff) ctx->x[0] = 0xcc01;
        else if (!size || (size & 0xfff)) ctx->x[0] = 0xca01;
        else if (addr < AliasBase || addr >= AliasBase + AliasSize || size > AliasBase + AliasSize - addr)
            ctx->x[0] = 0xd401;
        else {
            int64_t delta = 0;
            const bool ok = is_map ? horizon.arena.map_physical_memory(addr, size, &delta)
                                   : horizon.arena.unmap_physical_memory(addr, size, &delta);
            if (ok) {
                if (delta >= 0) horizon.alias_mapped_bytes += static_cast<uint64_t>(delta);
                else {
                    const uint64_t sub = static_cast<uint64_t>(-delta);
                    horizon.alias_mapped_bytes = horizon.alias_mapped_bytes > sub ? horizon.alias_mapped_bytes - sub : 0;
                }
            }
            ctx->x[0] = ok ? 0 : 0xd401;
        }
        return;
    }
    case 0x2e: // GetDebugFutureThreadInfo
    case 0x2f: // GetLastThreadInfo
        ctx->x[0] = InvalidEnum;
        return;
    case 0x30: // GetResourceLimitLimitValue(-> x1; handle=x1, resource=x2)
    case 0x31: { // GetResourceLimitCurrentValue(-> x1; handle=x1, resource=x2)
        const bool is_limit = immediate == 0x30;
        const uint32_t res = static_cast<uint32_t>(ctx->x[2]);
        uint64_t val = 0;
        switch (res) {
        case 0: // PhysicalMemory
            val = is_limit ? horizon.app_pool : (horizon.initial_memory + horizon.heap_size + horizon.alias_mapped_bytes);
            break;
        case 1: // ThreadCount
            val = is_limit ? 96 : 4;
            break;
        case 2: // EventCount
            val = is_limit ? 256 : horizon.generic_events.size();
            break;
        case 3: // TransferMemoryCount
            val = is_limit ? 256 : horizon.transfer_memory.size();
            break;
        case 4: // SessionCount
            val = is_limit ? 256 : (horizon.local_server_sessions.size() + 8);
            break;
        default:
            ctx->x[0] = InvalidEnum;
            ctx->x[1] = 0;
            return;
        }
        ctx->x[0] = 0;
        ctx->x[1] = val;
        return;
    }
    case 0x32: // SetThreadActivity (used by mod crash/debug inspectors)
        ctx->x[0] = 0;
        return;
    case 0x33: { // GetThreadContext3
        auto out = horizon.arena.writable(ctx->x[0], 0x320);
        if (!out.empty()) std::memset(out.data(), 0, out.size());
        ctx->x[0] = out.empty() ? 0xcc01 : 0;
        return;
    }
    case 0x36: // SynchronizePreemptionState
        ctx->x[0] = 0;
        return;
    case 0x40: { // CreateSession(-> w1 server_handle, w2 client_handle; is_light=x2, name=x3)
        if (horizon.local_server_sessions.size() >= 1024 || horizon.next_local_session_handle + 2 > 0x180000) {
            ctx->x[0] = 0xce01;
            ctx->x[1] = 0;
            ctx->x[2] = 0;
            return;
        }
        auto sess = std::make_shared<HorizonBoot::LocalSession>();
        sess->server_handle = horizon.next_local_session_handle++;
        sess->client_handle = horizon.next_local_session_handle++;
        horizon.local_server_sessions.emplace(sess->server_handle, sess);
        horizon.local_client_sessions.emplace(sess->client_handle, sess);
        ctx->x[0] = 0;
        ctx->x[1] = sess->server_handle;
        ctx->x[2] = sess->client_handle;
        return;
    }
    case 0x41: // AcceptSession
        ctx->x[0] = InvalidHandle;
        ctx->x[1] = 0;
        return;
    case 0x43: // ReplyAndReceive(-> x1 index; handles=x1, num_handles=x2, reply_target=x3, timeout=x4)
    case 0x44: { // ReplyAndReceiveWithUserBuffer
        const bool user_buf = immediate == 0x44;
        const uint64_t buf_addr = user_buf ? ctx->x[1] : ctx->tpidrro_el0;
        const size_t buf_size = user_buf ? static_cast<size_t>(std::min<uint64_t>(ctx->x[2], 0x100)) : 0x100u;
        const uint64_t handles_ptr = user_buf ? ctx->x[3] : ctx->x[1];
        const int32_t count = static_cast<int32_t>(user_buf ? ctx->x[4] : ctx->x[2]);
        const uint32_t reply_target = static_cast<uint32_t>(user_buf ? ctx->x[5] : ctx->x[3]);
        const int64_t timeout = static_cast<int64_t>(user_buf ? ctx->x[6] : ctx->x[4]);
        ctx->x[1] = UINT32_MAX;

        auto tls_buf = horizon.arena.writable(buf_addr, buf_size);
        if (reply_target != 0) {
            if (auto it = horizon.local_server_sessions.find(reply_target); it != horizon.local_server_sessions.end()) {
                auto sess = it->second;
                if (tls_buf.size() >= 0x100) std::memcpy(sess->message.data(), tls_buf.data(), 0x100);
                sess->reply_result = 0;
                sess->reply_pending = true;
                horizon.event_cv.notify_all();
            }
        }
        if (count < 0 || count > 64) {
            ctx->x[0] = 0xee01;
            return;
        }
        if (count == 0) {
            ctx->x[0] = timeout == 0 ? TimedOut : 0;
            return;
        }
        const size_t hbytes_len = static_cast<size_t>(count) * sizeof(uint32_t);
        const auto hbytes = horizon.arena.readable_prefix(handles_ptr, hbytes_len);
        if (hbytes.size() != hbytes_len) {
            ctx->x[0] = 0xe601;
            return;
        }
        std::array<uint32_t, 64> handles{};
        for (int32_t i = 0; i < count; ++i)
            std::memcpy(&handles[i], hbytes.data() + i * sizeof(uint32_t), sizeof(uint32_t));

        auto find_ready = [&]() -> int32_t {
            for (int32_t i = 0; i < count; ++i) {
                auto it = horizon.local_server_sessions.find(handles[i]);
                if (it != horizon.local_server_sessions.end() &&
                    (it->second->request_pending || it->second->client_closed))
                    return i;
            }
            return -1;
        };
        auto ready_or_stop = [&] {
            return find_ready() >= 0 || horizon.threads.has_cancel() || horizon.threads.is_stopping();
        };
        if (find_ready() < 0) {
            if (timeout == 0) {
                ctx->x[0] = TimedOut;
                return;
            }
            constexpr int64_t MaxWaitNs = int64_t(365) * 24 * 3600 * 1'000'000'000LL;
            if (timeout > 0 && timeout < MaxWaitNs)
                horizon.event_cv.wait_for(lock, std::chrono::nanoseconds(timeout), ready_or_stop);
            else
                horizon.event_cv.wait(lock, ready_or_stop);
        }
        const int32_t idx = find_ready();
        if (idx >= 0) {
            auto it = horizon.local_server_sessions.find(handles[idx]);
            auto sess = it->second;
            ctx->x[1] = static_cast<uint32_t>(idx);
            if (sess->request_pending) {
                if (tls_buf.size() >= 0x100) std::memcpy(tls_buf.data(), sess->message.data(), 0x100);
                sess->request_pending = false;
                ctx->x[0] = 0;
            } else {
                ctx->x[0] = SessionClosed;
            }
            return;
        }
        if (horizon.threads.consume_cancel()) {
            ctx->x[0] = Cancelled;
            return;
        }
        if (horizon.threads.is_stopping()) {
            lock.unlock();
            horizon.threads.check_interrupt(*ctx);
        }
        ctx->x[0] = TimedOut;
        return;
    }
    case 0x45: { // CreateEvent(-> w1 write_handle, w2 read_handle)
        if (horizon.generic_events.size() + 2 > 4096 || horizon.next_event_handle + 2 > 0x140000) {
            ctx->x[0] = 0xce01; // OutOfResource
            ctx->x[1] = 0;
            ctx->x[2] = 0;
            return;
        }
        auto state = std::make_shared<HorizonBoot::GenericEvent>();
        const uint32_t hw = horizon.next_event_handle++;
        const uint32_t hr = horizon.next_event_handle++;
        horizon.generic_events.emplace(hw, state);
        horizon.generic_events.emplace(hr, std::move(state));
        ctx->x[0] = 0;
        ctx->x[1] = hw;
        ctx->x[2] = hr;
        return;
    }
    case 0x4b: // CreateCodeMemory
    case 0x4c: // ControlCodeMemory
    case 0x56: // QueryPhysicalAddress
    case 0x65: // GetProcessList
    case 0x6f: // GetSystemInfo
        ctx->x[0] = InvalidEnum;
        ctx->x[1] = 0;
        return;
    case 0x73: { // SetProcessMemoryPermission(proc=x0, addr=x1, size=x2, perm=x3)
        const auto addr = ctx->x[1], size = ctx->x[2];
        const auto perm = static_cast<uint32_t>(ctx->x[3]);
        if (addr & 0xfff) ctx->x[0] = 0xcc01;
        else if (!size || (size & 0xfff)) ctx->x[0] = 0xca01;
        else if (perm != 0 && perm != 1 && perm != 3 && perm != 5) ctx->x[0] = 0xd801;
        else ctx->x[0] = horizon.arena.protect(addr, size, perm) ? 0 : 0xdc01;
        return;
    }
    case 0x74: // MapProcessMemory(dst=x0, process=x1, src=x2, size=x3)
    case 0x75: { // UnmapProcessMemory(dst=x0, process=x1, src=x2, size=x3)
        const auto dst = ctx->x[0], src = ctx->x[2], size = ctx->x[3];
        if ((dst | src) & 0xfff) ctx->x[0] = 0xcc01;
        else if (!size || (size & 0xfff)) ctx->x[0] = 0xca01;
        else {
            const bool ok = immediate == 0x74 ? horizon.arena.map_process_memory(dst, src, size)
                                              : horizon.arena.unmap_process_memory(dst, src, size);
            ctx->x[0] = ok ? 0 : 0xd401;
        }
        return;
    }
    case 0x76: // QueryProcessMemory(mem_info=x0, -> x1 page_info, proc=x2, addr=x3)
        query_memory_at(ctx, horizon.arena, ctx->x[3]);
        return;
    case 0x77: // MapProcessCodeMemory(proc=x0, dst=x1, src=x2, size=x3)
    case 0x78: { // UnmapProcessCodeMemory(proc=x0, dst=x1, src=x2, size=x3)
        const auto dst = ctx->x[1], src = ctx->x[2], size = ctx->x[3];
        if ((dst | src) & 0xfff) ctx->x[0] = 0xcc01;
        else if (!size || (size & 0xfff)) ctx->x[0] = 0xca01;
        else {
            const bool ok = immediate == 0x77 ? horizon.arena.map_process_memory(dst, src, size)
                                              : horizon.arena.unmap_process_memory(dst, src, size);
            ctx->x[0] = ok ? 0 : 0xd401;
        }
        return;
    }
    case 0x7e: // SetUnsafeLimit
        ctx->x[0] = 0;
        return;
    default: {
        std::ostringstream message;
        message << "Unimplemented Horizon SVC 0x" << std::hex << immediate << " from guest LR 0x" << ctx->x[30];
        for (unsigned i = 0; i < 4; ++i) message << " x" << i << "=0x" << ctx->x[i];
        uint64_t frame = ctx->x[29];
        for (unsigned depth = 0; frame && depth < 8; ++depth) {
            if (horizon.arena.writable(frame, 16).empty()) break;
            message << " lr=0x" << ld<uint64_t>(frame + 8);
            const auto next = ld<uint64_t>(frame);
            if (next <= frame) break;
            frame = next;
        }
        throw std::runtime_error(message.str());
    }
    }
}
} // namespace pc_aot
