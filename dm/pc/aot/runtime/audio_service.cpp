// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_service.h"

#include "guest_memory.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pc_aot {
namespace {

constexpr uint32_t ResultFail = 0x299; // nn::audio::ResultOperationFailed
constexpr char DefaultDeviceName[] = "DeviceOut";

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

void write_cstr(const Ctx *ctx, uint64_t dst, size_t max_bytes, std::string_view text) {
    auto out = horizon(ctx).arena.writable(dst, max_bytes);
    if (out.empty()) return;
    std::fill(out.begin(), out.end(), uint8_t{0});
    const size_t n = std::min(text.size(), max_bytes - 1);
    std::memcpy(out.data(), text.data(), n);
}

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
            // Switch 5.1 -> stereo Q15 downmix (matches hle_audio.c).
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

size_t AudioService::drain_pcm16(std::span<int16_t> stereo_out) {
    const size_t want_frames = stereo_out.size() / 2;
    if (!want_frames) return 0;
    std::lock_guard lock(ring_mutex_);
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
