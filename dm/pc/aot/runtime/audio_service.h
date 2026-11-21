// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pc_aot {

// Cross-platform 48 kHz PCM16 audio output service answering nn::audio::* calls.
// Buffers are mixed into a stereo PCM16 ring buffer and released at exact 48 kHz
// wall-clock cadence (or faster in test mode when real_time_pacing == false).
class AudioService {
public:
    static constexpr uint32_t SampleRate = 48000;
    static constexpr uint32_t Pcm16Format = 2; // nn::audio::SampleFormat_PcmInt16
    static constexpr size_t RingFrames = 48000 / 2; // 500 ms stereo ring

    AudioService() = default;
    ~AudioService() = default;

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

    void set_real_time_pacing(bool enabled) { real_time_pacing_.store(enabled, std::memory_order_relaxed); }

    // Drain mixed stereo int16 PCM frames for a platform audio sink (CoreAudio / WASAPI / PulseAudio).
    size_t drain_pcm16(std::span<int16_t> stereo_out);
    uint64_t total_frames_mixed() const { return total_frames_mixed_.load(std::memory_order_relaxed); }

    // Internal helpers invoked by nn::audio HLE overrides.
    void push_pcm16(const int16_t *samples, size_t frames, uint32_t channels, float volume);
    void advance_session(AudioOutSession &session);

    std::mutex mutex;
    std::unordered_map<uint64_t, AudioOutSession> sessions;
    std::atomic<float> device_volume{1.0f};
    std::atomic<bool> device_auto_tune{false};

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
