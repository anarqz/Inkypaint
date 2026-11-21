// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "audio_service.h"

#include <atomic>
#include <memory>
#include <thread>

namespace pc_aot {

// Native low-latency 48 kHz stereo PCM16 speaker output draining AudioService.
// Uses AudioToolbox AudioQueue on macOS, WinMM waveOut on Windows, and optional
// runtime-loaded ALSA on Linux (silent fallback if no audio device is available).
class AudioSink {
public:
    explicit AudioSink(AudioService &service);
    ~AudioSink();

    AudioSink(const AudioSink &) = delete;
    AudioSink &operator=(const AudioSink &) = delete;

    bool start();
    void stop();
    bool running() const { return running_.load(std::memory_order_relaxed); }

private:
    AudioService &service_;
    std::atomic<bool> running_{false};
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace pc_aot
