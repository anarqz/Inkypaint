// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_service.h"

#include "guest_memory.h"
#include "horizon_boot.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace pc_aot {
namespace {

constexpr uint32_t ResultFail = 0x299;        // nn::audio::ResultOperationFailed
constexpr uint32_t ResultNotFound = 0x499;    // nn::audio::ResultNotFound / already acquired
constexpr char DefaultDeviceName[] = "DeviceOut";

constexpr size_t ParamDeviceOffset = 0x2c;
constexpr size_t ParamModeOffset = 0x30;
constexpr size_t ParamCopySize = 0x40;
constexpr size_t WorkPage = 0x1000;
constexpr uint64_t RenderStackSize = 0x40000; // 256 KiB per audio renderer thread
constexpr uint64_t RenderSlotStride = 0x80000;

thread_local bool t_in_audren_open = false;
thread_local AudioService::RendererSlot *t_renderer = nullptr;

struct GuestAudioOutParameter {
    int32_t sample_rate;
    uint16_t channel_count;
    uint16_t reserved;
};
static_assert(sizeof(GuestAudioOutParameter) == 8);

struct GuestAudioOutBuffer {
    uint64_t next;
    uint64_t data;
    uint64_t capacity;
    uint64_t data_size;
    uint64_t data_offset;
};
static_assert(sizeof(GuestAudioOutBuffer) == 40);

int16_t clamp_s16(int32_t v) {
    return static_cast<int16_t>(std::clamp(v, -32768, 32767));
}

size_t ar_align(size_t n, size_t alignment) {
    return (n + alignment - 1) & ~(alignment - 1);
}

// Match dm/host/hle_audren.c dm_audren_work_size: Horizon DSP service work-buffer budget.
size_t audren_service_work_size(const uint8_t *p) {
    uint32_t revision = 0;
    std::memcpy(&revision, p + 0x34, 4);
    if ((revision & 0xffffffu) != 0x564552u) std::memcpy(&revision, p + 0x38, 4);
    if ((revision & 0xffffffu) != 0x564552u || revision < 0x31564552u || revision > 0x3f564552u) return 0;
    const unsigned r = (revision >> 24) - 0x30u;
    size_t n[11]{};
    for (int i = 0; i < 11; ++i) {
        int32_t v = 0;
        std::memcpy(&v, p + i * 4, 4);
        if (v < 0) return 0;
        n[i] = static_cast<size_t>(v);
    }
    const size_t mix = n[2], sub = n[3], voices = n[4], sinks = n[5], effects = n[6], perf = n[7];
    const size_t splitters = r >= 2 ? n[9] : 0;
    const size_t dest = r >= 2 ? n[10] : 0;
    size_t size = ar_align(mix * 4, 64) + ar_align(sub * 0x400 + 0x400, 16) + ar_align((sub + 1) * 0x940, 16)
        + ar_align((sub + 1) * 4, 16) + ar_align(voices * 0x100, 16) + ar_align(voices * 0x220, 16)
        + ar_align(voices * 0xc0, 16) + ar_align(voices * 0x10, 16) + ar_align((voices + sub + 1) * 8, 16)
        + ar_align((voices + effects + 1) * 0x50, 16) + ar_align((effects + voices * 4) * 0x30, 16)
        + ar_align(effects * 0x2b0, 16) + ar_align(effects * 0x4c0, 16) + ar_align(effects * 0x10, 16)
        + ar_align(sinks * 0x170, 16) + ar_align(sinks * 0x20, 16) + ar_align(sinks * 0x2c0, 16) + 0x40;
    if (r >= 2 && splitters && dest) {
        size += ar_align(splitters * 0x20, 16) + ar_align(dest * (r >= 14 ? 0xe0 : 0x80), 16);
        if (r < 5) size += ar_align(dest * 4, 16);
    }
    size += (effects + voices * 4) * 0x20 + 0x50;
    if (r >= 12 && splitters && dest) size += ar_align(dest * (r >= 14 ? 0xe0 : 0x80), 64);
    size = ar_align(size + (r >= 9 ? effects * 0x80 : 0), 64);
    size += (sinks + sub) * 0x280 + effects * (r >= 9 ? 0x530 : 0x4b0) + sinks * 0x170 + voices * 0x100 + 0x40;
    if (perf) {
        const size_t frame = (sub + voices + sinks + effects + 1) * (r >= 5 ? 0x18 : 0x10) + (r >= 5 ? 0x990 : 0x658);
        size += ar_align(frame * (perf + 1), 64) + 0xc0;
    }
    size_t commands = 0x18000;
    if (r >= 5) {
        commands = effects * 0x540 + sub * 0x3f24 + sinks * 0x130 + dest * 0x360
            + voices * (splitters * 0x50 + (r >= 8 ? 0x284 : 0x250))
            + (voices + sub + effects + sinks + 0x65) * 0x28 + 0x2c4;
    }
    return ar_align(size + commands + 0x7e, WorkPage);
}

void write_cstr(const Ctx *ctx, uint64_t dst, size_t max_bytes, std::string_view text) {
    auto out = horizon(ctx).arena.writable(dst, max_bytes);
    if (out.empty()) return;
    std::fill(out.begin(), out.end(), uint8_t{0});
    const size_t n = std::min(text.size(), max_bytes - 1);
    std::memcpy(out.data(), text.data(), n);
}

// ---------- AudioOut HLE ----------

void init_audio_out_param(Ctx *ctx) {
    write_guest(ctx, ctx->x[0], GuestAudioOutParameter{0, 0, 0});
}

void list_audio_outs(Ctx *ctx) {
    const auto count = static_cast<int32_t>(ctx->x[1]);
    if (count <= 0 || !ctx->x[0]) {
        ctx->x[0] = 0;
        return;
    }
    write_cstr(ctx, ctx->x[0], 0x100, DefaultDeviceName);
    ctx->x[0] = 1;
}

template<bool HasEvent, bool HasName> void open_audio_out(Ctx *ctx) {
    const uint64_t handle_addr = ctx->x[0];
    const uint64_t event_addr = HasEvent ? ctx->x[1] : 0;
    const uint64_t param_addr = HasEvent ? (HasName ? ctx->x[3] : ctx->x[2]) : (HasName ? ctx->x[2] : ctx->x[1]);
    uint32_t ch = 2;
    if (param_addr) {
        const auto param = read_guest<GuestAudioOutParameter>(ctx, param_addr);
        if (param.channel_count == 1 || param.channel_count == 2 || param.channel_count == 6)
            ch = param.channel_count;
    }

    auto &host = horizon(ctx);
    {
        std::lock_guard lock(host.audio.mutex);
        AudioService::AudioOutSession sess{};
        sess.guest_addr = handle_addr;
        sess.channels = ch;
        sess.state = 1; // Stopped
        sess.volume = 1.0f;
        host.audio.sessions.insert_or_assign(handle_addr, std::move(sess));
    }

    if (event_addr && host.attach_readable_event) {
        const uint32_t ev_handle = host.create_vsync_event();
        if (ev_handle) {
            ctx->x[0] = event_addr;
            ctx->x[1] = ev_handle;
            ctx->x[2] = 1;
            ctx->x[3] = 1;
            call_indirect(ctx, host.attach_readable_event);
        }
    }
    ctx->x[0] = 0;
}

void start_audio_out(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    auto it = audio.sessions.find(ctx->x[0]);
    if (it == audio.sessions.end()) { ctx->x[0] = ResultFail; return; }
    it->second.state = 0; // Started
    it->second.timeline = std::chrono::steady_clock::now();
    ctx->x[0] = 0;
}

void stop_audio_out(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    if (auto it = audio.sessions.find(ctx->x[0]); it != audio.sessions.end())
        it->second.state = 1; // Stopped
}

void close_audio_out(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    audio.sessions.erase(ctx->x[0]);
}

void get_audio_out_state(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    const auto it = audio.sessions.find(ctx->x[0]);
    ctx->x[0] = it != audio.sessions.end() ? it->second.state : 1u;
}

void get_audio_out_buffer_count(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    auto it = audio.sessions.find(ctx->x[0]);
    if (it == audio.sessions.end()) { ctx->x[0] = 0; return; }
    audio.advance_session(it->second);
    ctx->x[0] = it->second.pending.size();
}

void get_audio_out_sample_rate(Ctx *ctx) { ctx->x[0] = AudioService::SampleRate; }

void get_audio_out_channel_count(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    const auto it = audio.sessions.find(ctx->x[0]);
    ctx->x[0] = it != audio.sessions.end() ? it->second.channels : 2u;
}

void get_audio_out_sample_format(Ctx *ctx) { ctx->x[0] = AudioService::Pcm16Format; }

void set_audio_out_volume(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    if (auto it = audio.sessions.find(ctx->x[0]); it != audio.sessions.end())
        it->second.volume = std::clamp(ctx->v[0].f[0], 0.0f, 128.0f);
}

void get_audio_out_volume(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    const auto it = audio.sessions.find(ctx->x[0]);
    ctx->v[0] = V128::f32(it != audio.sessions.end() ? it->second.volume : 1.0f);
}

void append_audio_out_buffer(Ctx *ctx) {
    const uint64_t sess_addr = ctx->x[0];
    const uint64_t buf_addr = ctx->x[1];
    const auto buf = read_guest<GuestAudioOutBuffer>(ctx, buf_addr);
    auto &host = horizon(ctx);
    auto &audio = host.audio;

    std::lock_guard lock(audio.mutex);
    auto it = audio.sessions.find(sess_addr);
    if (it == audio.sessions.end() || !buf.data || buf.data_offset > buf.capacity) {
        ctx->x[0] = 0;
        return;
    }
    auto &sess = it->second;
    const size_t frame_bytes = size_t(sess.channels) * sizeof(int16_t);
    const size_t avail = buf.data_size <= buf.capacity - buf.data_offset ? buf.data_size : 0;
    const size_t frames = frame_bytes ? avail / frame_bytes : 0;

    if (frames > 0) {
        const auto pcm_bytes = host.arena.readable_prefix(buf.data + buf.data_offset, frames * frame_bytes);
        if (pcm_bytes.size() == frames * frame_bytes) {
            std::vector<int16_t> tmp(frames * sess.channels);
            std::memcpy(tmp.data(), pcm_bytes.data(), pcm_bytes.size());
            audio.push_pcm16(tmp.data(), frames, sess.channels, sess.volume * audio.device_volume.load(std::memory_order_relaxed));
        }
    }

    const auto now = std::chrono::steady_clock::now();
    if (sess.timeline < now) sess.timeline = now;
    const auto duration = std::chrono::nanoseconds((1'000'000'000LL * static_cast<int64_t>(frames)) / AudioService::SampleRate);
    sess.timeline += duration;
    sess.pending.push_back({buf_addr, frames, sess.timeline});
    audio.advance_session(sess);
    ctx->x[0] = 1;
}

void get_released_audio_out_buffer(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard lock(audio.mutex);
    auto it = audio.sessions.find(ctx->x[0]);
    if (it == audio.sessions.end()) { ctx->x[0] = 0; return; }
    audio.advance_session(it->second);
    if (it->second.released.empty()) { ctx->x[0] = 0; return; }
    ctx->x[0] = it->second.released.front();
    it->second.released.pop_front();
}

// ---------- AudioDevice & notifications ----------

void list_device_names(Ctx *ctx) {
    const auto count = static_cast<int32_t>(ctx->x[1]);
    if (count <= 0 || !ctx->x[0]) { ctx->x[0] = 0; return; }
    write_cstr(ctx, ctx->x[0], 0x100, DefaultDeviceName);
    ctx->x[0] = 1;
}

void active_device_name(Ctx *ctx) {
    if (ctx->x[0]) write_cstr(ctx, ctx->x[0], 0x100, DefaultDeviceName);
}

void active_channels(Ctx *ctx) { ctx->x[0] = 2; }

void set_device_vol(Ctx *ctx) {
    horizon(ctx).audio.device_volume.store(std::clamp(ctx->v[0].f[0], 0.0f, 128.0f), std::memory_order_relaxed);
}
void get_device_vol(Ctx *ctx) {
    ctx->v[0] = V128::f32(horizon(ctx).audio.device_volume.load(std::memory_order_relaxed));
}
void set_auto_tune(Ctx *ctx) {
    horizon(ctx).audio.device_auto_tune.store((ctx->x[0] & 1u) != 0, std::memory_order_relaxed);
}
void get_auto_tune(Ctx *ctx) {
    ctx->x[0] = horizon(ctx).audio.device_auto_tune.load(std::memory_order_relaxed) ? 1u : 0u;
}

void acquire_device_notify(Ctx *ctx) {
    auto &host = horizon(ctx);
    if (host.audio.device_notify_acquired.exchange(true)) {
        ctx->x[0] = ResultNotFound;
        return;
    }
    const uint64_t ev_addr = ctx->x[0];
    if (ev_addr && host.attach_readable_event) {
        // Attach a passive event handle so nn::os::WaitSystemEvent never crashes on uninitialized state.
        const uint32_t ev_handle = host.create_vsync_event();
        if (ev_handle) {
            ctx->x[0] = ev_addr;
            ctx->x[1] = ev_handle;
            ctx->x[2] = 1;
            ctx->x[3] = 0; // ManualClear
            call_indirect(ctx, host.attach_readable_event);
        }
    }
    ctx->x[0] = 0;
}

void release_device_notify(Ctx *ctx) {
    horizon(ctx).audio.device_notify_acquired.store(false);
}

void acquire_input_notify(Ctx *ctx) {
    auto &host = horizon(ctx);
    if (host.audio.input_notify_acquired.exchange(true)) {
        ctx->x[0] = ResultNotFound;
        return;
    }
    ctx->x[0] = 0;
}

void acquire_device_switch_notify(Ctx *ctx) {
    (void)ctx;
}

// ---------- AudioRenderer (CPU + manual in-process mode, matching dm/host/hle_audren.c) ----------

std::chrono::nanoseconds renderer_period(const AudioService::RendererSlot &slot) {
    return std::chrono::nanoseconds(1'000'000'000LL * slot.sample_count / slot.sample_rate);
}

// The render thread identifies its own system on first use. An update can arrive first.
// Callers hold render_mutex, which also protects renderer removal.
AudioService::RendererSlot *find_renderer(AudioService &audio, uint64_t system) {
    if (!system) return nullptr;
    if (t_renderer && (!t_renderer->system || t_renderer->system == system)) {
        t_renderer->system = system;
        return t_renderer;
    }
    std::lock_guard lock(audio.mutex);
    AudioService::RendererSlot *unknown = nullptr;
    size_t unknown_count = 0;
    for (const auto &slot : audio.renderers) {
        if (slot->system == system) return slot.get();
        if (!slot->system) { unknown = slot.get(); ++unknown_count; }
    }
    if (unknown_count != 1) return nullptr;
    unknown->system = system;
    return unknown;
}

void get_audren_work_size(Ctx *ctx) {
    auto &host = horizon(ctx);
    auto &audio = host.audio;
    if (!audio.orig_work_size) { ctx->x[0] = 0x100000; return; }

    const uint64_t param_addr = ctx->x[0];
    const auto bytes = host.arena.readable_prefix(param_addr, ParamCopySize);
    if (bytes.size() < ParamCopySize) {
        call_original(ctx, audio.orig_work_size);
        return;
    }
    int32_t device = 0;
    std::memcpy(&device, bytes.data() + ParamDeviceOffset, 4);
    if (device == 0) {
        const size_t svc_size = audren_service_work_size(bytes.data());
        if (svc_size > 0) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                std::fprintf(stderr, "PC audren: GetAudioRendererWorkBufferSize DSP budget 0x%zx\n", svc_size);
            }
            ctx->x[0] = svc_size;
            return;
        }
    }
    call_original(ctx, audio.orig_work_size);
}

template<bool WithEvent>
void open_audren(Ctx *ctx) {
    auto &host = horizon(ctx);
    auto &audio = host.audio;
    const uint64_t orig = WithEvent ? audio.orig_open_ev : audio.orig_open;
    if (!orig) { ctx->x[0] = ResultFail; return; }
    if (t_in_audren_open || !audio.orig_exec_public) {
        call_original(ctx, orig);
        return;
    }

    const uint64_t handle_addr = ctx->x[0];
    const uint64_t ev_addr = WithEvent ? ctx->x[1] : 0;
    const uint64_t param_addr = WithEvent ? ctx->x[2] : ctx->x[1];
    uint64_t work_addr = WithEvent ? ctx->x[3] : ctx->x[2];
    uint64_t work_size = WithEvent ? ctx->x[4] : ctx->x[3];

    const auto orig_bytes = host.arena.readable_prefix(param_addr, ParamCopySize);
    if (orig_bytes.size() < ParamCopySize) {
        call_original(ctx, orig);
        return;
    }

    std::array<uint8_t, ParamCopySize> mod_param{};
    std::memcpy(mod_param.data(), orig_bytes.data(), ParamCopySize);
    int32_t orig_device = 0, orig_mode = 0, sample_rate = 48000, sample_count = 240;
    std::memcpy(&sample_rate, mod_param.data() + 0, 4);
    std::memcpy(&sample_count, mod_param.data() + 4, 4);
    std::memcpy(&orig_device, mod_param.data() + ParamDeviceOffset, 4);
    std::memcpy(&orig_mode, mod_param.data() + ParamModeOffset, 4);

    // Switch DSP/Auto to CPU (1) + Manual (1) so SDK runs its in-process AudioRenderSystem.
    const int32_t cpu_val = 1;
    std::memcpy(mod_param.data() + ParamDeviceOffset, &cpu_val, 4);
    std::memcpy(mod_param.data() + ParamModeOffset, &cpu_val, 4);

    // Place modified AudioRendererParameter on the guest stack.
    const uint64_t saved_sp = ctx->sp;
    const uint64_t scratch_param = (saved_sp - 0x60u) & ~uint64_t(0xfu);
    ctx->sp = scratch_param;
    auto param_dst = host.arena.writable(scratch_param, ParamCopySize);
    if (param_dst.size() != ParamCopySize) {
        ctx->sp = saved_sp;
        ctx->x[0] = ResultFail;
        return;
    }
    std::memcpy(param_dst.data(), mod_param.data(), ParamCopySize);

    // Check if the CPU backend requires a larger work buffer than the DSP budget.
    if (orig_device == 0 && audio.orig_work_size) {
        ctx->x[0] = scratch_param;
        call_original(ctx, audio.orig_work_size);
        const uint64_t cpu_need = (ctx->x[0] + WorkPage - 1) & ~uint64_t(WorkPage - 1);
        if (cpu_need > work_size) {
            std::lock_guard lock(audio.mutex);
            const uint64_t alloc_addr = audio.next_work_addr;
            host.arena.commit(alloc_addr, static_cast<size_t>(cpu_need), GuestArena::State::Normal);
            audio.next_work_addr += cpu_need + WorkPage;
            work_addr = alloc_addr;
            work_size = cpu_need;
            std::fprintf(stderr, "PC audren: allocated CPU work buffer 0x%llx + 0x%llx\n",
                         static_cast<unsigned long long>(work_addr),
                         static_cast<unsigned long long>(work_size));
        }
    }

    std::fprintf(stderr, "PC audren: OpenAudioRenderer%s %d Hz, %d samples/frame (device %d mode %d -> CPU/manual)\n",
                 WithEvent ? "" : " (no event)", sample_rate, sample_count, orig_device, orig_mode);

    ctx->x[0] = handle_addr;
    if (WithEvent) {
        ctx->x[1] = ev_addr;
        ctx->x[2] = scratch_param;
        ctx->x[3] = work_addr;
        ctx->x[4] = work_size;
    } else {
        ctx->x[1] = scratch_param;
        ctx->x[2] = work_addr;
        ctx->x[3] = work_size;
    }

    t_in_audren_open = true;
    call_original(ctx, orig);
    t_in_audren_open = false;
    ctx->sp = saved_sp;

    const uint32_t res = static_cast<uint32_t>(ctx->x[0]);
    if (res != 0) {
        std::fprintf(stderr, "[RED] PC audren: SDK OpenAudioRenderer failed 0x%x\n", res);
        return;
    }

    const uint64_t handle_obj = read_guest<uint64_t>(ctx, handle_addr);
    const uint64_t handle_state = read_guest<uint64_t>(ctx, handle_addr + 8);

    auto slot = std::make_unique<AudioService::RendererSlot>();
    slot->handle_obj = handle_obj;
    slot->handle_state = handle_state;
    slot->sample_rate = sample_rate > 0 ? sample_rate : 48000;
    slot->sample_count = sample_count > 0 ? sample_count : 240;
    slot->open.store(true, std::memory_order_relaxed);

    {
        std::lock_guard lock(audio.mutex);
        const uint64_t base = AudioService::RenderThreadArenaBase + audio.next_thread_slot * RenderSlotStride;
        ++audio.next_thread_slot;
        const uint64_t stack_base = base + 0x10000;
        const uint64_t tls_base = base;
        host.arena.commit(tls_base, 0x1000, GuestArena::State::ThreadLocal);
        host.arena.commit(stack_base, RenderStackSize, GuestArena::State::Stack);
        // The SDK's mutex code reads the current ThreadType* from TLS+0x1f8 and its handle (the lock
        // owner tag) from ThreadType+0x1b0. Give this host-created thread a minimal one.
        const uint64_t thread_obj = base + 0x2000;
        host.arena.commit(thread_obj, 0x1000, GuestArena::State::Normal);
        if (auto t = host.arena.writable(tls_base, 0x1000); t.size() == 0x1000) {
            std::memset(t.data(), 0, t.size());
            std::memcpy(t.data() + 0x1f8, &thread_obj, sizeof thread_obj);
        }
        if (auto o = host.arena.writable(thread_obj, 0x1000); o.size() == 0x1000) {
            std::memset(o.data(), 0, o.size());
            const uint32_t tag = 0xd1000u + static_cast<uint32_t>(audio.next_thread_slot);
            std::memcpy(o.data() + 0x1b0, &tag, sizeof tag);
        }
        slot->tls_base = tls_base;
        slot->stack_top = stack_base + RenderStackSize;
    }

    auto *raw_slot = slot.get();
    {
        std::lock_guard lock(audio.mutex);
        audio.renderers.push_back(std::move(slot));
    }

    // Background 5 ms render thread executing SDK's in-process AudioRenderSystem.
    raw_slot->worker = std::thread([&host, raw_slot] {
        t_renderer = raw_slot;
        Ctx rctx{};
        rctx.rt = &host;
        rctx.sp = raw_slot->stack_top;
        rctx.tpidrro_el0 = raw_slot->tls_base;
        const auto period = renderer_period(*raw_slot);
        auto next_tick = std::chrono::steady_clock::now();
        while (raw_slot->open.load(std::memory_order_relaxed)) {
            next_tick += period;
            try {
                std::lock_guard rlock(host.audio.render_mutex);
                if (!raw_slot->open.load(std::memory_order_relaxed)) break;
                if (std::chrono::steady_clock::now() >= raw_slot->render_after) {
                    rctx.x[0] = raw_slot->handle_obj;
                    rctx.x[1] = raw_slot->handle_state;
                    rctx.sp = raw_slot->stack_top;
                    call_original(&rctx, host.audio.orig_exec_public);
                }
            } catch (const std::exception &e) {
                std::fprintf(stderr, "[RED] PC audren render thread error: %s\n", e.what());
                break;
            } catch (...) {
                break; // host is shutting down (guest ExitThread)
            }
            const auto now = std::chrono::steady_clock::now();
            if (next_tick > now) std::this_thread::sleep_until(next_tick);
            else if (now - next_tick > period * 4) next_tick = now;
        }
    });
}

void close_audren(Ctx *ctx) {
    auto &host = horizon(ctx);
    auto &audio = host.audio;
    const uint64_t handle_obj = ctx->x[0];
    std::unique_ptr<AudioService::RendererSlot> closing;
    {
        std::lock_guard rlock(audio.render_mutex);
        std::lock_guard lock(audio.mutex);
        for (auto it = audio.renderers.begin(); it != audio.renderers.end(); ++it) {
            if ((*it)->handle_obj == handle_obj) {
                closing = std::move(*it);
                audio.renderers.erase(it);
                closing->open.store(false, std::memory_order_relaxed);
                break;
            }
        }
    }
    if (closing) {
        if (closing->worker.joinable()) closing->worker.join();
    }
    if (audio.orig_close) {
        std::lock_guard rlock(audio.render_mutex);
        call_original(ctx, audio.orig_close);
    }
}

void exec_audren_impl(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard rlock(audio.render_mutex);
    if (audio.orig_exec_impl) call_original(ctx, audio.orig_exec_impl);
    else ctx->x[0] = 0;
}

void capture_audren_command_list(Ctx *ctx, uint64_t sys_addr) {
    // SDK 20 AudioRenderSystem stores its generated command buffer at +0xf8 (ptr) and +0x100 (len).
    // Walk the command list after ExecuteAudioRendererRendering and pull the DeviceSink mix buffers
    // directly (matching dm/host/hle_audren.c), because ProcessCommand<DeviceSinkCommand> is inlined.
    if (!sys_addr) return;
    auto &host = horizon(ctx);
    const uint64_t cl_addr = read_guest<uint64_t>(ctx, sys_addr + 0xf8);
    const uint64_t cl_len = read_guest<uint64_t>(ctx, sys_addr + 0x100);
    if (!cl_addr || cl_len < 0x20 || cl_len > (16u << 20)) return;
    const auto cl = host.arena.readable_prefix(cl_addr, static_cast<size_t>(cl_len));
    if (cl.size() < 0x20) return;

    uint32_t ncmd = 0, sample_count = 0, sample_rate = 0;
    uint64_t mix_base = 0;
    std::memcpy(&ncmd, cl.data() + 0x04, 4);
    std::memcpy(&mix_base, cl.data() + 0x08, 8);
    std::memcpy(&sample_count, cl.data() + 0x14, 4);
    std::memcpy(&sample_rate, cl.data() + 0x18, 4);
    if (!ncmd || !mix_base || sample_count == 0 || sample_count > 1024) return;

    size_t off = 0x20;
    for (uint32_t i = 0; i < ncmd && off + 8 <= cl.size(); ++i) {
        uint32_t magic = 0;
        int16_t sz = 0;
        std::memcpy(&magic, cl.data() + off, 4);
        if (magic != 0xcafebabeu) break;
        const uint8_t enabled = cl[off + 4];
        const uint8_t id = cl[off + 5];
        std::memcpy(&sz, cl.data() + off + 6, 2);
        if (sz < 8 || off + static_cast<size_t>(sz) > cl.size()) break;
        if (enabled && sz == 0x148 && (id == 0x14 || id == 0x13)) {
            uint32_t input_count = 0;
            std::memcpy(&input_count, cl.data() + off + 0x130, 4);
            if (input_count >= 1 && input_count <= 6) {
                std::array<int16_t, 6> idx{};
                for (uint32_t j = 0; j < input_count; ++j)
                    std::memcpy(&idx[j], cl.data() + off + 0x134 + j * 2, 2);
                std::array<const int32_t *, 6> ch{};
                const size_t ch_bytes = size_t(sample_count) * sizeof(int32_t);
                bool ok = true;
                for (uint32_t j = 0; j < input_count; ++j) {
                    if (idx[j] < 0 || idx[j] >= 256) { ok = false; break; }
                    const auto span = host.arena.readable_prefix(
                        mix_base + static_cast<uint64_t>(idx[j]) * ch_bytes, ch_bytes);
                    if (span.size() != ch_bytes) { ok = false; break; }
                    ch[j] = reinterpret_cast<const int32_t *>(span.data());
                }
                if (ok) {
                    std::array<int16_t, 1024 * 2> stereo{};
                    uint32_t loud = 0;
                    const float dev_vol = host.audio.device_volume.load(std::memory_order_relaxed);
                    for (uint32_t s = 0; s < sample_count; ++s) {
                        int32_t l = 0, r = 0;
                        if (input_count >= 6) {
                            constexpr int64_t CF = 32768, CC = 23167, CL = 8224, CB = 23167;
                            const int64_t c = int64_t(ch[2][s]) * CC + int64_t(ch[3][s]) * CL;
                            l = static_cast<int32_t>((int64_t(ch[0][s]) * CF + c + int64_t(ch[4][s]) * CB) >> 15);
                            r = static_cast<int32_t>((int64_t(ch[1][s]) * CF + c + int64_t(ch[5][s]) * CB) >> 15);
                        } else if (input_count >= 2) {
                            l = ch[0][s];
                            r = ch[1][s];
                        } else {
                            l = r = ch[0][s];
                        }
                        stereo[s * 2 + 0] = clamp_s16(l);
                        stereo[s * 2 + 1] = clamp_s16(r);
                        loud |= static_cast<uint32_t>(stereo[s * 2 + 0] | stereo[s * 2 + 1]);
                    }
                    host.audio.push_pcm16(stereo.data(), sample_count, 2, dev_vol);
                    static std::atomic<uint64_t> cl_frames{0};
                    static std::atomic<uint64_t> cl_loud{0};
                    const uint64_t f = cl_frames.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (loud) cl_loud.fetch_add(1, std::memory_order_relaxed);
                    if (f == 1 || f == 200) {
                        std::fprintf(stderr, "PC audren: DeviceSink rendered %llu frames (%u ch, %u Hz, %llu non-silent)\n",
                                     static_cast<unsigned long long>(f), input_count, sample_rate,
                                     static_cast<unsigned long long>(cl_loud.load(std::memory_order_relaxed)));
                    }
                }
            }
            return;
        }
        off += static_cast<size_t>(sz);
    }
}

void exec_audren_sys(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard rlock(audio.render_mutex);
    const uint64_t sys_addr = ctx->x[0];
    if (audio.orig_exec_sys) {
        auto *slot = find_renderer(audio, sys_addr);
        call_original(ctx, audio.orig_exec_sys);
        capture_audren_command_list(ctx, sys_addr);
        if (slot && static_cast<uint32_t>(ctx->x[0]) == 0) slot->update_pending = false;
    } else {
        ctx->x[0] = 0;
    }
}

void update_audren_sys(Ctx *ctx) {
    auto &audio = horizon(ctx).audio;
    std::lock_guard rlock(audio.render_mutex);
    if (!audio.orig_sys_update) { ctx->x[0] = 0; return; }

    auto *slot = find_renderer(audio, ctx->x[0]);
    if (slot && slot->update_pending && audio.orig_exec_sys) {
        // A second update can clear an effect's new-state flag before the first render
        // consumes it. Render first, on this guest thread, with the update arguments intact.
        std::this_thread::sleep_until(slot->render_after);
        Ctx render{};
        render.x[0] = ctx->x[0];
        render.x[30] = ctx->x[30];
        render.sp = ctx->sp;
        render.tpidr_el0 = ctx->tpidr_el0;
        render.tpidrro_el0 = ctx->tpidrro_el0;
        render.fpcr = ctx->fpcr;
        render.rt = ctx->rt;
        const auto start = std::chrono::steady_clock::now();
        exec_audren_sys(&render);
        slot->render_after = start + renderer_period(*slot);
    }
    call_original(ctx, audio.orig_sys_update);
    if (slot && static_cast<uint32_t>(ctx->x[0]) == 0) slot->update_pending = true;
}

void upsampler_allocate(Ctx *ctx) {
    if (!ctx->x[0]) { ctx->x[0] = 0; return; }
    auto &audio = horizon(ctx).audio;
    if (audio.orig_upsampler_alloc) call_original(ctx, audio.orig_upsampler_alloc);
    else ctx->x[0] = 0;
}

// Intercept nn::audio::dsp::CommandListProcessor::ProcessCommand<DeviceSinkCommand>(this, cmd).
// On CPU mode the SDK leaves this as a bare `ret`; we pull the rendered int32 mix buffers directly.
void process_device_sink_command(Ctx *ctx) {
    auto &host = horizon(ctx);
    const uint64_t proc = ctx->x[0];
    const uint64_t cmd = ctx->x[1];
    if (!proc || !cmd) return;

    const uint32_t sample_count = read_guest<uint32_t>(ctx, proc + 0x20);
    const uint64_t mix_base = read_guest<uint64_t>(ctx, proc + 0x30);
    if (!mix_base || sample_count == 0 || sample_count > 1024) return;

    // DeviceSinkCommand (SDK 8-20): +0x130 input_count (u32), +0x134 inputs[6] (s16).
    uint32_t input_count = read_guest<uint32_t>(ctx, cmd + 0x130);
    size_t idx_off = 0x134;
    if (input_count == 0 || input_count > 6) {
        // SDK 21+ shifts DeviceSink body by -8 bytes.
        input_count = read_guest<uint32_t>(ctx, cmd + 0x128);
        idx_off = 0x12c;
        if (input_count == 0 || input_count > 6) return;
    }

    std::array<int16_t, 6> idx{};
    for (uint32_t j = 0; j < input_count; ++j)
        idx[j] = read_guest<int16_t>(ctx, cmd + idx_off + j * 2);

    std::array<const int32_t *, 6> ch{};
    const size_t ch_bytes = size_t(sample_count) * sizeof(int32_t);
    for (uint32_t j = 0; j < input_count; ++j) {
        if (idx[j] < 0 || idx[j] >= 256) return;
        const uint64_t addr = mix_base + static_cast<uint64_t>(idx[j]) * ch_bytes;
        const auto span = host.arena.readable_prefix(addr, ch_bytes);
        if (span.size() != ch_bytes) return;
        ch[j] = reinterpret_cast<const int32_t *>(span.data());
    }

    std::array<int16_t, 1024 * 2> stereo{};
    uint32_t loud = 0;
    const float dev_vol = host.audio.device_volume.load(std::memory_order_relaxed);
    for (uint32_t s = 0; s < sample_count; ++s) {
        int32_t l = 0, r = 0;
        if (input_count >= 6) {
            constexpr int64_t CF = 32768, CC = 23167, CL = 8224, CB = 23167;
            const int64_t c = int64_t(ch[2][s]) * CC + int64_t(ch[3][s]) * CL;
            l = static_cast<int32_t>((int64_t(ch[0][s]) * CF + c + int64_t(ch[4][s]) * CB) >> 15);
            r = static_cast<int32_t>((int64_t(ch[1][s]) * CF + c + int64_t(ch[5][s]) * CB) >> 15);
        } else if (input_count >= 2) {
            l = ch[0][s];
            r = ch[1][s];
        } else {
            l = r = ch[0][s];
        }
        stereo[s * 2 + 0] = clamp_s16(l);
        stereo[s * 2 + 1] = clamp_s16(r);
        loud |= static_cast<uint32_t>(stereo[s * 2 + 0] | stereo[s * 2 + 1]);
    }

    host.audio.push_pcm16(stereo.data(), sample_count, 2, dev_vol);

    static std::atomic<uint64_t> sink_frames{0};
    static std::atomic<uint64_t> sink_loud{0};
    const uint64_t f = sink_frames.fetch_add(1, std::memory_order_relaxed) + 1;
    if (loud) sink_loud.fetch_add(1, std::memory_order_relaxed);
    if (f == 1 || f == 200) {
        std::fprintf(stderr, "PC audren: DeviceSink rendered %llu frames (%u ch, %u samples, %llu non-silent)\n",
                     static_cast<unsigned long long>(f), input_count, sample_count,
                     static_cast<unsigned long long>(sink_loud.load(std::memory_order_relaxed)));
    }
}

void return_zero(Ctx *ctx) { ctx->x[0] = 0; }
void return_fail(Ctx *ctx) { ctx->x[0] = ResultFail; }
void noop(Ctx *) {}

struct Entry { std::string_view name; GuestFn fn; };
constexpr Entry Entries[] = {
    {"_ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE", init_audio_out_param},
    {"_ZN2nn5audio13ListAudioOutsEPNS0_12AudioOutInfoEi", list_audio_outs},
    {"_ZN2nn5audio12OpenAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventEPKcRKNS0_17AudioOutParameterE", open_audio_out<true, true>},
    {"_ZN2nn5audio12OpenAudioOutEPNS0_8AudioOutEPKcRKNS0_17AudioOutParameterE", open_audio_out<false, true>},
    {"_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventERKNS0_17AudioOutParameterE", open_audio_out<true, false>},
    {"_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE", open_audio_out<false, false>},
    {"_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE", start_audio_out},
    {"_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE", stop_audio_out},
    {"_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE", close_audio_out},
    {"_ZN2nn5audio16GetAudioOutStateEPKNS0_8AudioOutE", get_audio_out_state},
    {"_ZN2nn5audio22GetAudioOutBufferCountEPKNS0_8AudioOutE", get_audio_out_buffer_count},
    {"_ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE", get_audio_out_sample_rate},
    {"_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE", get_audio_out_channel_count},
    {"_ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE", get_audio_out_sample_format},
    {"_ZN2nn5audio17SetAudioOutVolumeEPNS0_8AudioOutEf", set_audio_out_volume},
    {"_ZN2nn5audio17GetAudioOutVolumeEPKNS0_8AudioOutE", get_audio_out_volume},
    {"_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE", append_audio_out_buffer},
    {"_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE", get_released_audio_out_buffer},
    {"_ZN2nn5audio25ListAudioOutputDeviceNameEPNS0_15AudioDeviceNameEi", list_device_names},
    {"_ZN2nn5audio30GetActiveAudioOutputDeviceNameEPNS0_15AudioDeviceNameE", active_device_name},
    {"_ZN2nn5audio19ListAudioDeviceNameEPNS0_15AudioDeviceNameEi", list_device_names},
    {"_ZN2nn5audio24GetActiveAudioDeviceNameEPNS0_15AudioDeviceNameE", active_device_name},
    {"_ZN2nn5audio41GetActiveAudioDeviceChannelCountForOutputEv", active_channels},
    {"_ZN2nn5audio21GetActiveChannelCountEv", active_channels},
    {"_ZN2nn5audio26SetAudioDeviceOutputVolumeEPKNS0_15AudioDeviceNameEf", set_device_vol},
    {"_ZN2nn5audio26GetAudioDeviceOutputVolumeEPKNS0_15AudioDeviceNameE", get_device_vol},
    {"_ZN2nn5audio40SetDeviceOutputVolumeAutoTuneModeEnabledEb", set_auto_tune},
    {"_ZN2nn5audio39IsDeviceOutputVolumeAutoTuneModeEnabledEv", get_auto_tune},
    {"_ZN2nn5audio39AcquireAudioDeviceNotificationForOutputEPNS_2os11SystemEventE", acquire_device_notify},
    {"_ZN2nn5audio36AcquireAudioOutputDeviceNotificationEPNS_2os11SystemEventE", acquire_device_notify},
    {"_ZN2nn5audio36ReleaseAudioOutputDeviceNotificationEPNS_2os11SystemEventE", release_device_notify},
    {"_ZN2nn5audio38AcquireAudioDeviceNotificationForInputEPNS_2os11SystemEventE", acquire_input_notify},
    {"_ZN2nn5audio36AcquireAudioDeviceSwitchNotificationEPNS_2os11SystemEventE", acquire_device_switch_notify},
    // AudioRenderer CPU + manual in-process execution
    {"_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE", get_audren_work_size},
    {"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm", open_audren<true>},
    {"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameterEPvm", open_audren<false>},
    {"_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE", close_audren},
    {"_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRendererRenderingEv", exec_audren_impl},
    {"_ZN2nn5audio6server17AudioRenderSystem29ExecuteAudioRendererRenderingEv", exec_audren_sys},
    {"_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm", update_audren_sys},
    {"_ZN2nn5audio6server16UpsamplerManager8AllocateEv", upsampler_allocate},
    {"_ZN2nn5audio3dsp20CommandListProcessor14ProcessCommandINS0_17DeviceSinkCommandEEEvPKT_", process_device_sink_command},
    // AudioIn stubs (no microphone capture).
    {"_ZN2nn5audio12ListAudioInsEPNS0_11AudioInInfoEi", return_zero},
    {"_ZN2nn5audio11OpenAudioInEPNS0_7AudioInEPNS_2os11SystemEventEPKcRKNS0_16AudioInParameterE", return_fail},
    {"_ZN2nn5audio11OpenAudioInEPNS0_7AudioInEPKcRKNS0_16AudioInParameterE", return_fail},
    {"_ZN2nn5audio18OpenDefaultAudioInEPNS0_7AudioInEPNS_2os11SystemEventERKNS0_16AudioInParameterE", return_fail},
    {"_ZN2nn5audio12StartAudioInEPNS0_7AudioInE", return_fail},
    {"_ZN2nn5audio11StopAudioInEPNS0_7AudioInE", noop},
    {"_ZN2nn5audio12CloseAudioInEPNS0_7AudioInE", noop},
    {"_ZN2nn5audio19AppendAudioInBufferEPNS0_7AudioInEPNS0_13AudioInBufferE", return_zero},
    {"_ZN2nn5audio24GetReleasedAudioInBufferEPNS0_7AudioInE", return_zero},
};

} // namespace

AudioService::~AudioService() {
    stop_all_renderers();
}

void AudioService::stop_all_renderers() {
    std::vector<std::unique_ptr<RendererSlot>> list;
    {
        std::lock_guard rlock(render_mutex);
        std::lock_guard lock(mutex);
        for (auto &slot : renderers) slot->open.store(false, std::memory_order_relaxed);
        list.swap(renderers);
    }
    for (auto &slot : list) {
        if (slot->worker.joinable()) slot->worker.join();
    }
}

void AudioService::push_pcm16(const int16_t *samples, size_t frames, uint32_t channels, float volume) {
    if (!samples || !frames) return;
    std::lock_guard lock(ring_mutex_);
    for (size_t i = 0; i < frames; ++i) {
        float l = 0.0f, r = 0.0f;
        if (channels == 1) {
            l = r = static_cast<float>(samples[i]);
        } else if (channels == 2) {
            l = static_cast<float>(samples[i * 2 + 0]);
            r = static_cast<float>(samples[i * 2 + 1]);
        } else if (channels == 6) {
            const float fl = static_cast<float>(samples[i * 6 + 0]);
            const float fr = static_cast<float>(samples[i * 6 + 1]);
            const float fc = static_cast<float>(samples[i * 6 + 2]);
            const float lfe = static_cast<float>(samples[i * 6 + 3]);
            const float rl = static_cast<float>(samples[i * 6 + 4]);
            const float rr = static_cast<float>(samples[i * 6 + 5]);
            l = fl + 0.7071f * fc + 0.5f * lfe + 0.7071f * rl;
            r = fr + 0.7071f * fc + 0.5f * lfe + 0.7071f * rr;
        }
        const int16_t sl = clamp_s16(static_cast<int32_t>(std::lrintf(l * volume)));
        const int16_t sr = clamp_s16(static_cast<int32_t>(std::lrintf(r * volume)));
        if (ring_count_ == RingFrames) {
            ring_read_ = (ring_read_ + 1) % RingFrames;
            --ring_count_;
        }
        ring_[ring_write_ * 2 + 0] = sl;
        ring_[ring_write_ * 2 + 1] = sr;
        ring_write_ = (ring_write_ + 1) % RingFrames;
        ++ring_count_;
    }
    total_frames_mixed_.fetch_add(frames, std::memory_order_relaxed);
}

size_t AudioService::buffered_frames() {
    std::lock_guard lock(ring_mutex_);
    return ring_count_;
}

size_t AudioService::drain_pcm16(std::span<int16_t> stereo_out, size_t max_buffered) {
    const size_t want_frames = stereo_out.size() / 2;
    if (!want_frames) return 0;
    std::lock_guard lock(ring_mutex_);
    if (ring_count_ > max_buffered) {
        ring_read_ = (ring_read_ + ring_count_ - max_buffered) % RingFrames;
        ring_count_ = max_buffered;
    }
    const size_t take = std::min(want_frames, ring_count_);
    for (size_t i = 0; i < take; ++i) {
        stereo_out[i * 2 + 0] = ring_[ring_read_ * 2 + 0];
        stereo_out[i * 2 + 1] = ring_[ring_read_ * 2 + 1];
        ring_read_ = (ring_read_ + 1) % RingFrames;
    }
    ring_count_ -= take;
    return take;
}

void AudioService::advance_session(AudioOutSession &session) {
    const bool paced = real_time_pacing_.load(std::memory_order_relaxed);
    const auto now = std::chrono::steady_clock::now();
    while (!session.pending.empty()) {
        if (paced && session.state == 0 && session.pending.front().release_at > now) break;
        if (paced && session.state != 0) break;
        session.released.push_back(session.pending.front().guest_addr);
        session.pending.pop_front();
    }
}

GuestFn AudioService::override_for(std::string_view name) {
    if (!name.starts_with("_ZN2nn5audio")) return nullptr;
    for (const auto &e : Entries)
        if (e.name == name) return e.fn;
    return nullptr;
}

} // namespace pc_aot
