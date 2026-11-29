// SPDX-License-Identifier: GPL-3.0-or-later
#include "startup.h"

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
constexpr auto VsyncPeriod = std::chrono::nanoseconds(1'000'000'000 / 60);
constexpr uint64_t AliasBase = 0x1105400000;
constexpr uint64_t AliasSize = 0x1000000000;
constexpr uint64_t HeapBase = 0x2105400000;
constexpr uint64_t HeapSize = 0x400000000;
constexpr uint64_t AslrBase = 0x8000000;
constexpr uint64_t StackAreaSize = 0x80000000;

uint64_t get_info(const HorizonBoot &horizon, uint64_t type, uint64_t sub, uint64_t tls) {
    switch (type) {
    case 0: return GuestCoreMask;
    case 1: return 0; // priority mask
    case 2: return AliasBase;
    case 3: return AliasSize;
    case 4: return HeapBase;
    case 5: return HeapSize;
    case 6: case 21: return horizon.app_pool;
    case 7: case 22: return horizon.initial_memory + horizon.heap_size;
    case 8: return 0; // debugger attached
    case 16: return horizon.system_resource;
    case 17: return std::min<uint64_t>(horizon.system_resource, 0x400000);
    case 18: return horizon.program_id;
    case 11: { // entropy values stay fixed for the process and differ by sub-ID
        static const auto entropy = [] {
            std::array<uint64_t, 4> values{};
            std::random_device random;
            for (auto &value : values)
                value = (static_cast<uint64_t>(random()) << 32) | random();
            return values;
        }();
        if (sub >= entropy.size()) throw std::runtime_error("Invalid Horizon entropy sub-ID");
        return entropy[sub];
    }
    case 12: return AslrBase;
    case 13: return (uint64_t(1) << 39) - AslrBase;
    case 14: return BootStackBase;
    case 15: return StackAreaSize;
    case 20: return tls + 0x200;
    case 23: return 1; // application process
    case 28: return 0; // no extra alias region
    case 29: case 30: case 31: case 32: return 0; // no remote GPU region
    case 33: return 0x1000;
    default: throw std::runtime_error("Unimplemented Horizon GetInfo type " + std::to_string(type));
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

void query_memory(Ctx *ctx, GuestArena &arena) {
    // QueryMemory. The second output (page info) is returned in x1.
    struct MemoryInfo {
        uint64_t address, size;
        uint32_t state, attribute, permission, ipc_count, device_count, padding;
    };
    static_assert(sizeof(MemoryInfo) == 0x28);
    const auto region = arena.query(ctx->x[2]);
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
    constexpr float kBase16x9 = 16.0f / 9.0f;
    uint32_t target_w = 1920;
    uint32_t target_h = 1080;
    if (aspect_mode.load(std::memory_order_relaxed) == 1u && backing_render_w > 1920u && backing_render_h >= 720u) {
        const float win_ar = std::clamp(window_aspect.load(std::memory_order_relaxed), 0.5f, 4.5f);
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
    const uint32_t prev_w = live_render_w.exchange(target_w, std::memory_order_relaxed);
    const uint32_t prev_h = live_render_h.exchange(target_h, std::memory_order_relaxed);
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
    if (const uint64_t disp = display_buffer_addr.load(std::memory_order_acquire)) {
        if (auto crop_mem = arena.writable(disp + 82, 18); crop_mem.size() == 18) {
            int32_t crop[4]{};
            std::memcpy(crop, crop_mem.data() + 2, sizeof crop);
            if (crop[0] != 0 || crop[1] != 0 ||
                crop[2] != static_cast<int32_t>(target_w) || crop[3] != static_cast<int32_t>(target_h)) {
                crop_mem[0] = 1; // mCropDirty = 1
                crop[0] = 0;
                crop[1] = 0;
                crop[2] = static_cast<int32_t>(target_w);
                crop[3] = static_cast<int32_t>(target_h);
                std::memcpy(crop_mem.data() + 2, crop, sizeof crop);
                applied = true;
            }
        }
    }
    if (applied || prev_w != target_w || prev_h != target_h) {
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
    case 0x15:
        create_transfer_memory(ctx, horizon);
        return;
    case 0x16: { // CloseHandle
        const uint32_t h = static_cast<uint32_t>(ctx->x[0]);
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
    case 0x21: // SendSyncRequest
        ctx->x[0] = horizon.ipc.send(static_cast<uint32_t>(ctx->x[0]),
            horizon.arena.writable(ctx->tpidrro_el0, 0x100));
        return;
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
        throw std::runtime_error(message.str());
    }
    case 0x29:
        ctx->x[1] = get_info(horizon, ctx->x[1], ctx->x[3], ctx->tpidrro_el0);
        ctx->x[0] = 0;
        return;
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
