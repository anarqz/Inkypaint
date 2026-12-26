// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace pc_aot {

// Cross-platform 48 kHz PCM16 audio output & AudioRenderer service answering nn::audio::* calls.
// AudioOut buffers and AudioRenderer DeviceSink frames are mixed into a stereo PCM16 ring buffer
// and drained by AudioSink (CoreAudio / WinMM / Linux ALSA-PipeWire).
class AudioService {
public:
    static constexpr uint32_t SampleRate = 48000;
    static constexpr uint32_t Pcm16Format = 2; // nn::audio::SampleFormat_PcmInt16
    static constexpr size_t RingFrames = 48000 / 2; // 500 ms stereo ring
    // The most mixed audio a sink may leave queued. When the guest stalls (loading at boot) and
    // then mixes ahead to catch up, the ring fills; the sink drains at the same rate the guest
    // mixes, so a backlog left in the ring stays for the rest of the session as fixed latency.
    // Each drain drops whatever is queued beyond this, as the WinMM sink always did (60 ms).
    static constexpr size_t MaxSinkLatencyFrames = SampleRate * 60 / 1000;
    static constexpr uint64_t WorkBufferBase = 0x3900000000ull;
    static constexpr uint64_t RenderThreadArenaBase = 0x3a00000000ull;

    AudioService() = default;
    ~AudioService();

    struct QueuedBuffer {
        uint64_t guest_addr = 0;
        uint64_t frames = 0;
        std::chrono::steady_clock::time_point release_at{};
    };

    struct AudioOutSession {
        uint64_t guest_addr = 0;
        uint32_t channels = 2;
        uint32_t state = 1; // 0=started, 1=stopped (nn::audio::AudioOutState)
        float volume = 1.0f;
        std::chrono::steady_clock::time_point timeline{};
        std::deque<QueuedBuffer> pending;
        std::deque<uint64_t> released;
    };

    struct RendererSlot {
        uint64_t handle_obj = 0;
        uint64_t handle_state = 0;
        int32_t sample_rate = 48000;
        int32_t sample_count = 240;
        uint64_t stack_top = 0;
        uint64_t tls_base = 0;
        // Protected by render_mutex.
        uint64_t system = 0;
        bool update_pending = false;
        std::chrono::steady_clock::time_point render_after{};
        std::atomic<bool> open{false};
        std::atomic<uint64_t> frames{0};
        std::atomic<uint64_t> nonsilent{0};
        std::thread worker;
    };

    void set_real_time_pacing(bool enabled) { real_time_pacing_.store(enabled, std::memory_order_relaxed); }
    void stop_all_renderers();

    // Drain mixed stereo int16 PCM frames for a platform audio sink (CoreAudio / WinMM / ALSA).
    size_t drain_pcm16(std::span<int16_t> stereo_out, size_t max_buffered = MaxSinkLatencyFrames);
    size_t buffered_frames();
    uint64_t total_frames_mixed() const { return total_frames_mixed_.load(std::memory_order_relaxed); }

    // Internal helpers invoked by nn::audio HLE overrides.
    void push_pcm16(const int16_t *samples, size_t frames, uint32_t channels, float volume);
    void advance_session(AudioOutSession &session);

    std::mutex mutex;
    std::recursive_mutex render_mutex;
    std::unordered_map<uint64_t, AudioOutSession> sessions;
    std::vector<std::unique_ptr<RendererSlot>> renderers;
    uint64_t next_work_addr = WorkBufferBase;
    uint64_t next_thread_slot = 0;
    std::atomic<float> device_volume{1.0f};
    std::atomic<bool> device_auto_tune{false};
    std::atomic<bool> device_notify_acquired{false};
    std::atomic<bool> input_notify_acquired{false};

    // Original SDK function addresses filled from startup-overrides.tsv / startup-imports.tsv.
    uint64_t orig_work_size = 0;
    uint64_t orig_open_ev = 0;
    uint64_t orig_open = 0;
    uint64_t orig_close = 0;
    uint64_t orig_exec_public = 0;
    uint64_t orig_exec_impl = 0;
    uint64_t orig_exec_sys = 0;
    uint64_t orig_sys_update = 0;
    uint64_t orig_upsampler_alloc = 0;

    static GuestFn override_for(std::string_view name);

private:
    std::atomic<bool> real_time_pacing_{true};
    std::atomic<uint64_t> total_frames_mixed_{0};
    std::mutex ring_mutex_;
    std::vector<int16_t> ring_ = std::vector<int16_t>(RingFrames * 2, 0);
    size_t ring_read_ = 0;
    size_t ring_write_ = 0;
    size_t ring_count_ = 0;
};

} // namespace pc_aot
