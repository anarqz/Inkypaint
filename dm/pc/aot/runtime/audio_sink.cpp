// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_sink.h"

#include <array>
#include <cstring>

#if defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#elif defined(__linux__)
#include <dlfcn.h>
#endif

namespace pc_aot {
namespace {
constexpr uint32_t BufferFrames = 512; // ~10.67 ms at 48 kHz
constexpr uint32_t BufferCount = 3;
} // namespace

struct AudioSink::Impl {
#if defined(__APPLE__)
    AudioQueueRef queue = nullptr;
    std::array<AudioQueueBufferRef, BufferCount> buffers{};
    static void callback(void *user, AudioQueueRef q, AudioQueueBufferRef buf) {
        auto *self = static_cast<AudioSink *>(user);
        auto *pcm = static_cast<int16_t *>(buf->mAudioData);
        const size_t got = self->service_.drain_pcm16({pcm, BufferFrames * 2});
        if (got < BufferFrames)
            std::memset(pcm + got * 2, 0, (BufferFrames - got) * 2 * sizeof(int16_t));
        buf->mAudioDataByteSize = BufferFrames * 2 * sizeof(int16_t);
        AudioQueueEnqueueBuffer(q, buf, 0, nullptr);
    }
#elif defined(_WIN32)
    HWAVEOUT wave_out = nullptr;
    std::array<WAVEHDR, BufferCount> headers{};
    std::array<std::array<int16_t, BufferFrames * 2>, BufferCount> pcm_buffers{};
    std::thread pump_thread;
#elif defined(__linux__)
    void *alsa_dl = nullptr;
    void *pcm = nullptr;
    using PcmOpenFn = int (*)(void **, const char *, int, int);
    using PcmCloseFn = int (*)(void *);
    using PcmSetParamsFn = int (*)(void *, int, int, unsigned int, unsigned int, int, unsigned int);
    using PcmWriteiFn = long (*)(void *, const void *, unsigned long);
    using PcmRecoverFn = int (*)(void *, int, int);
    using PcmDropFn = int (*)(void *);
    PcmCloseFn pcm_close = nullptr;
    PcmWriteiFn pcm_writei = nullptr;
    PcmRecoverFn pcm_recover = nullptr;
    PcmDropFn pcm_drop = nullptr;
    std::thread pump_thread;
#else
    std::thread pump_thread;
#endif
};

AudioSink::AudioSink(AudioService &service) : service_(service), impl_(std::make_unique<Impl>()) {}

AudioSink::~AudioSink() { stop(); }

bool AudioSink::start() {
    if (running_.exchange(true)) return true;
#if defined(__APPLE__)
    AudioStreamBasicDescription fmt{};
    fmt.mSampleRate = AudioService::SampleRate;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    fmt.mFramesPerPacket = 1;
    fmt.mChannelsPerFrame = 2;
    fmt.mBitsPerChannel = 16;
    fmt.mBytesPerPacket = 4;
    fmt.mBytesPerFrame = 4;
    if (AudioQueueNewOutput(&fmt, Impl::callback, this, nullptr, nullptr, 0, &impl_->queue) != noErr) {
        running_.store(false);
        return false;
    }
    const UInt32 bytes = BufferFrames * 4;
    for (auto &buf : impl_->buffers) {
        if (AudioQueueAllocateBuffer(impl_->queue, bytes, &buf) != noErr) {
            stop();
            return false;
        }
        std::memset(buf->mAudioData, 0, bytes);
        buf->mAudioDataByteSize = bytes;
        AudioQueueEnqueueBuffer(impl_->queue, buf, 0, nullptr);
    }
    if (AudioQueueStart(impl_->queue, nullptr) != noErr) {
        stop();
        return false;
    }
    return true;
#elif defined(_WIN32)
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = AudioService::SampleRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = AudioService::SampleRate * 4;
    if (waveOutOpen(&impl_->wave_out, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        running_.store(false);
        return false;
    }
    for (uint32_t i = 0; i < BufferCount; ++i) {
        auto &hdr = impl_->headers[i];
        hdr.lpData = reinterpret_cast<LPSTR>(impl_->pcm_buffers[i].data());
        hdr.dwBufferLength = BufferFrames * 4;
        waveOutPrepareHeader(impl_->wave_out, &hdr, sizeof hdr);
        std::memset(impl_->pcm_buffers[i].data(), 0, BufferFrames * 4);
        waveOutWrite(impl_->wave_out, &hdr, sizeof hdr);
    }
    impl_->pump_thread = std::thread([this] {
        while (running_.load(std::memory_order_relaxed)) {
            bool queued = false;
            for (uint32_t i = 0; i < BufferCount; ++i) {
                auto &hdr = impl_->headers[i];
                if (hdr.dwFlags & WHDR_DONE) {
                    auto &pcm = impl_->pcm_buffers[i];
                    const size_t got = service_.drain_pcm16(pcm);
                    if (got < BufferFrames)
                        std::memset(pcm.data() + got * 2, 0, (BufferFrames - got) * 4);
                    waveOutWrite(impl_->wave_out, &hdr, sizeof hdr);
                    queued = true;
                }
            }
            if (!queued) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    return true;
#elif defined(__linux__)
    // Dynamic ALSA backend (works directly on PipeWire-ALSA / PulseAudio-ALSA / ALSA).
    impl_->alsa_dl = dlopen("libasound.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (impl_->alsa_dl) {
        auto pcm_open = reinterpret_cast<Impl::PcmOpenFn>(dlsym(impl_->alsa_dl, "snd_pcm_open"));
        auto pcm_set_params = reinterpret_cast<Impl::PcmSetParamsFn>(dlsym(impl_->alsa_dl, "snd_pcm_set_params"));
        impl_->pcm_close = reinterpret_cast<Impl::PcmCloseFn>(dlsym(impl_->alsa_dl, "snd_pcm_close"));
        impl_->pcm_writei = reinterpret_cast<Impl::PcmWriteiFn>(dlsym(impl_->alsa_dl, "snd_pcm_writei"));
        impl_->pcm_recover = reinterpret_cast<Impl::PcmRecoverFn>(dlsym(impl_->alsa_dl, "snd_pcm_recover"));
        impl_->pcm_drop = reinterpret_cast<Impl::PcmDropFn>(dlsym(impl_->alsa_dl, "snd_pcm_drop"));
        // SND_PCM_STREAM_PLAYBACK=0, SND_PCM_FORMAT_S16_LE=2, SND_PCM_ACCESS_RW_INTERLEAVED=3
        if (pcm_open && pcm_set_params && impl_->pcm_close && impl_->pcm_writei && impl_->pcm_recover) {
            if (pcm_open(&impl_->pcm, "default", 0, 0) == 0) {
                if (pcm_set_params(impl_->pcm, 2, 3, 2, AudioService::SampleRate, 1, 32000) != 0) {
                    impl_->pcm_close(impl_->pcm);
                    impl_->pcm = nullptr;
                }
            }
        }
    }
    impl_->pump_thread = std::thread([this] {
        std::array<int16_t, BufferFrames * 2> buf{};
        while (running_.load(std::memory_order_relaxed)) {
            const size_t got = service_.drain_pcm16(buf);
            if (got < BufferFrames)
                std::memset(buf.data() + got * 2, 0, (BufferFrames - got) * 2 * sizeof(int16_t));
            if (impl_->pcm) {
                long written = impl_->pcm_writei(impl_->pcm, buf.data(), BufferFrames);
                if (written < 0) impl_->pcm_recover(impl_->pcm, static_cast<int>(written), 1);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    });
    return true;
#else
    impl_->pump_thread = std::thread([this] {
        std::array<int16_t, BufferFrames * 2> discard{};
        while (running_.load(std::memory_order_relaxed)) {
            (void)service_.drain_pcm16(discard);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    return true;
#endif
}

void AudioSink::stop() {
    if (!running_.exchange(false)) return;
#if defined(__APPLE__)
    if (impl_->queue) {
        AudioQueueStop(impl_->queue, true);
        AudioQueueDispose(impl_->queue, true);
        impl_->queue = nullptr;
    }
#elif defined(_WIN32)
    if (impl_->pump_thread.joinable()) impl_->pump_thread.join();
    if (impl_->wave_out) {
        waveOutReset(impl_->wave_out);
        for (auto &hdr : impl_->headers) waveOutUnprepareHeader(impl_->wave_out, &hdr, sizeof hdr);
        waveOutClose(impl_->wave_out);
        impl_->wave_out = nullptr;
    }
#elif defined(__linux__)
    if (impl_->pump_thread.joinable()) impl_->pump_thread.join();
    if (impl_->pcm) {
        if (impl_->pcm_drop) impl_->pcm_drop(impl_->pcm);
        if (impl_->pcm_close) impl_->pcm_close(impl_->pcm);
        impl_->pcm = nullptr;
    }
    if (impl_->alsa_dl) {
        dlclose(impl_->alsa_dl);
        impl_->alsa_dl = nullptr;
    }
#else
    if (impl_->pump_thread.joinable()) impl_->pump_thread.join();
#endif
}

} // namespace pc_aot
