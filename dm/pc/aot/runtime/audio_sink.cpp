// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_sink.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>

#if defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <audioclient.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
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
    HANDLE stop_event = nullptr;
    HANDLE buffer_event = nullptr;
    HWAVEOUT wave_out = nullptr;
    std::array<WAVEHDR, BufferCount> headers{};
    std::array<std::array<int16_t, BufferFrames * 2>, BufferCount> pcm_buffers{};
    std::thread pump_thread;
    void wasapi(AudioService &service, std::promise<HRESULT> started);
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

#ifdef _WIN32
void AudioSink::Impl::wasapi(AudioService &service, std::promise<HRESULT> started) {
    using Microsoft::WRL::ComPtr;
    const HRESULT apartment_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(apartment_result)) {
        started.set_value(apartment_result);
        return;
    }
    struct Apartment {
        ~Apartment() { CoUninitialize(); }
    } apartment;

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> endpoint;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 capacity = 0;
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = AudioService::SampleRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 2 * sizeof(int16_t);
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

    auto initialize = [&]() -> HRESULT {
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(enumerator.GetAddressOf()));
        if (FAILED(hr)) return hr;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, endpoint.GetAddressOf());
        if (FAILED(hr)) return hr;
        hr = endpoint->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                reinterpret_cast<void **>(client.GetAddressOf()));
        if (FAILED(hr)) return hr;
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        constexpr REFERENCE_TIME buffer_duration = 200'000; // 20 ms in 100 ns units
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, buffer_duration, 0, &format, nullptr);
        if (FAILED(hr)) return hr;
        hr = client->SetEventHandle(buffer_event);
        if (FAILED(hr)) return hr;
        hr = client->GetBufferSize(&capacity);
        if (FAILED(hr)) return hr;
        hr = client->GetService(IID_PPV_ARGS(render.GetAddressOf()));
        if (FAILED(hr)) return hr;
        BYTE *data = nullptr;
        hr = render->GetBuffer(capacity, &data);
        if (FAILED(hr)) return hr;
        hr = render->ReleaseBuffer(capacity, AUDCLNT_BUFFERFLAGS_SILENT);
        if (FAILED(hr)) return hr;
        return client->Start();
    };
    const HRESULT hr = initialize();
    started.set_value(hr);
    if (FAILED(hr)) return;

    constexpr size_t preroll_frames = AudioService::SampleRate * 20 / 1000;
    const size_t max_buffered = std::max<size_t>(AudioService::MaxSinkLatencyFrames,
                                                capacity + preroll_frames);
    const HANDLE events[]{stop_event, buffer_event};
    bool primed = false;
    const bool trace = std::getenv("DM_PC_AUDIO_TRACE") != nullptr;
    auto report_at = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    uint64_t drained = 0, underrun = 0;
    if (trace) std::fprintf(stderr, "[PC audio] WASAPI endpoint buffer=%u frames\n", capacity);
    while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) break;
        if (padding >= capacity) continue;
        const UINT32 frames = capacity - padding;
        BYTE *bytes = nullptr;
        if (FAILED(render->GetBuffer(frames, &bytes))) break;
        auto *pcm = reinterpret_cast<int16_t *>(bytes);
        const bool starting = !primed;
        if (starting && service.buffered_frames() >= preroll_frames) primed = true;
        const size_t got = primed ? service.drain_pcm16({pcm, size_t(frames) * 2}, max_buffered) : 0;
        if (primed) {
            drained += got;
            underrun += frames - got;
            if (got < frames) primed = false;
        }
        if (got) {
            // Fade only at a restart or underrun to avoid a discontinuity against silence.
            const size_t ramp = std::min<size_t>(got, 32);
            for (size_t i = 0; (starting || !primed) && i < ramp; ++i) {
                if (starting)
                    for (size_t ch = 0; ch < 2; ++ch)
                        pcm[2 * i + ch] = static_cast<int16_t>(int(pcm[2 * i + ch]) * int(i) / int(ramp));
                if (!primed)
                    for (size_t ch = 0; ch < 2; ++ch) {
                        auto &sample = pcm[2 * (got - 1 - i) + ch];
                        sample = static_cast<int16_t>(int(sample) * int(i) / int(ramp));
                    }
            }
            std::memset(pcm + got * 2, 0, (frames - got) * format.nBlockAlign);
        }
        if (FAILED(render->ReleaseBuffer(frames, got ? 0 : AUDCLNT_BUFFERFLAGS_SILENT))) break;
        if (trace && std::chrono::steady_clock::now() >= report_at) {
            report_at += std::chrono::seconds(2);
            std::fprintf(stderr, "[PC audio] mixed=%llu drained=%llu underrun=%llu buffered=%zu\n",
                         static_cast<unsigned long long>(service.total_frames_mixed()),
                         static_cast<unsigned long long>(drained),
                         static_cast<unsigned long long>(underrun), service.buffered_frames());
        }
    }
    client->Stop();
}
#endif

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
    impl_->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl_->buffer_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!impl_->stop_event || !impl_->buffer_event) {
        stop();
        return false;
    }
    std::promise<HRESULT> started;
    auto result = started.get_future();
    impl_->pump_thread = std::thread([this, started = std::move(started)]() mutable {
        impl_->wasapi(service_, std::move(started));
    });
    const HRESULT status = result.get();
    if (SUCCEEDED(status)) return true;
    impl_->pump_thread.join();
    std::fprintf(stderr, "[PC audio] WASAPI initialization failed (0x%08lx), using WinMM\n",
                 static_cast<unsigned long>(status));
    ResetEvent(impl_->buffer_event);
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = AudioService::SampleRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = AudioService::SampleRate * 4;
    if (waveOutOpen(&impl_->wave_out, WAVE_MAPPER, &wf, reinterpret_cast<DWORD_PTR>(impl_->buffer_event),
                    0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        stop();
        return false;
    }
    for (uint32_t i = 0; i < BufferCount; ++i) {
        auto &hdr = impl_->headers[i];
        hdr.lpData = reinterpret_cast<LPSTR>(impl_->pcm_buffers[i].data());
        hdr.dwBufferLength = BufferFrames * 4;
        if (waveOutPrepareHeader(impl_->wave_out, &hdr, sizeof hdr) != MMSYSERR_NOERROR) {
            stop();
            return false;
        }
        std::memset(impl_->pcm_buffers[i].data(), 0, BufferFrames * 4);
        if (waveOutWrite(impl_->wave_out, &hdr, sizeof hdr) != MMSYSERR_NOERROR) {
            stop();
            return false;
        }
    }
    impl_->pump_thread = std::thread([this] {
        const bool trace = std::getenv("DM_PC_AUDIO_TRACE") != nullptr;
        auto report_at = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        uint64_t got_frames = 0, silent_frames = 0;
        const HANDLE events[]{impl_->stop_event, impl_->buffer_event};
        while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            for (uint32_t i = 0; i < BufferCount; ++i) {
                auto &hdr = impl_->headers[i];
                if (hdr.dwFlags & WHDR_DONE) {
                    auto &pcm = impl_->pcm_buffers[i];
                    const size_t got = service_.drain_pcm16(pcm);
                    got_frames += got;
                    silent_frames += BufferFrames - got;
                    if (got < BufferFrames)
                        std::memset(pcm.data() + got * 2, 0, (BufferFrames - got) * 4);
                    if (waveOutWrite(impl_->wave_out, &hdr, sizeof hdr) != MMSYSERR_NOERROR) return;
                }
            }
            if (trace && std::chrono::steady_clock::now() >= report_at) {
                report_at += std::chrono::seconds(2);
                std::fprintf(stderr, "[PC audio] mixed=%llu drained=%llu padded=%llu buffered=%zu\n",
                             static_cast<unsigned long long>(service_.total_frames_mixed()),
                             static_cast<unsigned long long>(got_frames),
                             static_cast<unsigned long long>(silent_frames), service_.buffered_frames());
            }
        }
    });
    return true;
#elif defined(__linux__)
    // Dynamic ALSA backend (works directly on PipeWire-ALSA / PulseAudio-ALSA / ALSA).
    // On PipeWire (through its ALSA plugin) a stream's requested latency sets the quantum of the
    // whole audio graph: the 32 ms buffer this used to ask for became a 384-frame (8 ms) quantum,
    // which every other application on the desktop then ran at. A stall in the game (the memory
    // spike while Splatoon 3 boots) then made the graph miss its deadline for everyone: the
    // desktop's sound crackled, not only the game's. Ask for the desktop's usual period instead,
    // unless the user chose one, and keep three of them buffered so a short stall is absorbed.
    // The 60 ms backlog cap in AudioService still bounds what the guest can queue ahead.
    setenv("PIPEWIRE_LATENCY", "1024/48000", 0);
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
                if (pcm_set_params(impl_->pcm, 2, 3, 2, AudioService::SampleRate, 1, 64000) != 0) {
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
    if (impl_->stop_event) SetEvent(impl_->stop_event);
    if (impl_->pump_thread.joinable()) impl_->pump_thread.join();
    if (impl_->wave_out) {
        waveOutReset(impl_->wave_out);
        for (auto &hdr : impl_->headers)
            if (hdr.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(impl_->wave_out, &hdr, sizeof hdr);
        waveOutClose(impl_->wave_out);
        impl_->wave_out = nullptr;
    }
    if (impl_->stop_event) CloseHandle(impl_->stop_event);
    if (impl_->buffer_event) CloseHandle(impl_->buffer_event);
    impl_->stop_event = impl_->buffer_event = nullptr;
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
