// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_boot.h"
#include "nvn_guest.h"
#include "nvn_program.h"
#include "startup.h"
#include "../../../host/npad_state.h"

#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

class MockGpuBackend final : public pc_aot::NvnGpuBackend {
public:
    size_t pool_inits = 0;
    size_t pool_flushes = 0;
    size_t programs_loaded = 0;
    size_t submits = 0;
    size_t presents = 0;
    uint64_t last_fence = 0;
    float point_size = 0.0f;
    std::vector<uint32_t> seen_ops;
    pc_aot::NvnProgramInfo last_program{};
    pc_aot::NpadLiveState input{0x5, 16000, -8000, 4000, -2000};

    void on_memory_pool_init(uint64_t, uint64_t, uint64_t, uint32_t) override { ++pool_inits; }
    void on_memory_pool_flush(uint64_t, uint64_t) override { ++pool_flushes; }
    void on_program_set_shaders(const pc_aot::NvnProgramInfo &p) override {
        ++programs_loaded;
        last_program = p;
    }
    uint64_t submit_commands(uint64_t, uint32_t, std::span<const uint8_t> stream) override {
        ++submits;
        size_t pos = 0;
        while (pos + sizeof(op_hdr) <= stream.size()) {
            op_hdr h{};
            std::memcpy(&h, stream.data() + pos, sizeof h);
            if (h.size < sizeof h || h.size > stream.size() - pos || (h.size & 7))
                throw std::runtime_error("Corrupt canonical NVN stream in mock backend");
            seen_ops.push_back(h.op);
            if (h.op == OP_POINT_SIZE) {
                p_point_size point{};
                if (h.size < sizeof h + sizeof point) throw std::runtime_error("Missing point size payload");
                std::memcpy(&point, stream.data() + pos + sizeof h, sizeof point);
                point_size = point.size;
            }
            pos += h.size;
            if (h.op == OP_END) break;
        }
        return ++last_fence;
    }
    uint32_t wait_fence(uint64_t ticket, uint64_t) override {
        return ticket <= last_fence ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    }
    void present_texture(uint64_t, uint64_t, const pc_aot::NvnTexture &, int32_t, const NVNrectangle &) override {
        ++presents;
    }
    bool poll_input(pc_aot::NpadLiveState &out) override {
        out = input;
        return true;
    }
};

} // namespace

int main() {
    try {
        pc_aot::GuestArena arena(1ull << 39);
        pc_aot::HorizonBoot horizon{arena};
        MockGpuBackend backend;
        horizon.gpu_backend = &backend;
        pc_aot::GuestRuntime runtime(arena.bytes(), pc_aot::HorizonBoot::service);
        pc_aot::install_nvn_entry_points(runtime);

        Ctx ctx{};
        ctx.rt = &horizon;
        pc_aot::initialize_main_thread(arena, ctx);

        // Allocate a 16 MiB guest heap via SetHeapSize.
        ctx.x[1] = 0x1000000;
        runtime.syscall(ctx, 0x01);
        if (ctx.x[0] != 0) throw std::runtime_error("SetHeapSize failed");
        const uint64_t heap = ctx.x[1];
        const uint64_t name_buf = pc_aot::BootStackBase + 0x2000;

        auto lookup = [&](std::string_view fn) -> uint64_t {
            auto dst = arena.writable(name_buf, fn.size() + 1);
            std::memcpy(dst.data(), fn.data(), fn.size());
            dst.back() = 0;
            Ctx q{};
            q.rt = &horizon;
            q.x[0] = name_buf;
            pc_aot::nvn_bootstrap(&q);
            if (!q.x[0]) throw std::runtime_error("Missing NVN function: " + std::string(fn));
            return q.x[0];
        };

        // 1. Device + Memory Pool + Queue + Event + Program
        const uint64_t obj = heap + 0x10000;
        const uint64_t dev = obj;
        const uint64_t dev_bld = obj + 0x3000;
        const uint64_t pool_bld = obj + 0x3100;
        const uint64_t pool = obj + 0x3200;
        const uint64_t queue_bld = obj + 0x3400;
        const uint64_t queue = obj + 0x3500;
        const uint64_t sync = obj + 0x6000;
        const uint64_t prog = obj + 0x6100;
        const uint64_t ev_bld = obj + 0x6300;
        const uint64_t ev = obj + 0x6400;
        const uint64_t cmd = obj + 0x6500;
        const uint64_t tex_bld = obj + 0x6800;
        const uint64_t tex0 = obj + 0x6a00;
        const uint64_t tex1 = obj + 0x6b00;
        const uint64_t win_bld = obj + 0x6c00;
        const uint64_t win = obj + 0x6d00;
        const uint64_t pool_mem = heap + 0x100000;

        ctx.x[0] = dev_bld; runtime.call(ctx, lookup("nvnDeviceBuilderSetDefaults"));
        ctx.x[0] = dev; ctx.x[1] = dev_bld; runtime.call(ctx, lookup("nvnDeviceInitialize"));
        if (ctx.x[0] != 1) throw std::runtime_error("Device init failed");

        ctx.x[0] = pool_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDevice"));
        ctx.x[0] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDefaults"));
        ctx.x[0] = pool_bld; ctx.x[1] = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
        runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetFlags"));
        ctx.x[0] = pool_bld; ctx.x[1] = pool_mem; ctx.x[2] = 0x400000;
        runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetStorage"));
        ctx.x[0] = pool; ctx.x[1] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolInitialize"));
        if (ctx.x[0] != 1 || backend.pool_inits != 1) throw std::runtime_error("Pool init failed");

        ctx.x[0] = pool; ctx.x[1] = 0; ctx.x[2] = 0x1000;
        runtime.call(ctx, lookup("nvnMemoryPoolFlushMappedRange"));
        if (backend.pool_flushes != 1) throw std::runtime_error("Pool flush did not notify backend");

        // Event lifecycle
        ctx.x[0] = ev_bld; runtime.call(ctx, lookup("nvnEventBuilderSetDefaults"));
        ctx.x[0] = ev_bld; ctx.x[1] = pool; ctx.x[2] = 0x100;
        runtime.call(ctx, lookup("nvnEventBuilderSetStorage"));
        ctx.x[0] = ev; ctx.x[1] = ev_bld; runtime.call(ctx, lookup("nvnEventInitialize"));
        if (ctx.x[0] != 1) throw std::runtime_error("Event init failed");
        ctx.x[0] = ev; ctx.x[1] = NVN_EVENT_SIGNAL_MODE_WRITE; ctx.x[2] = 77;
        runtime.call(ctx, lookup("nvnEventSignal"));
        ctx.x[0] = ev; runtime.call(ctx, lookup("nvnEventGetValue"));
        if (ctx.x[0] != 77) throw std::runtime_error("Event GetValue mismatch");

        // Program + Maxwell shader key hashing
        const uint64_t vs_ctl = pool_mem + 0x10000;
        const uint64_t vs_code = pool_mem + 0x12000;
        const uint64_t fs_ctl = pool_mem + 0x14000;
        const uint64_t fs_code = pool_mem + 0x16000;
        st<uint32_t>(vs_ctl, 0x98761234u);
        st<uint32_t>(vs_ctl + 0x20, 0x880u);
        st<uint32_t>(vs_ctl + 0x704, 0x100u);
        st<uint32_t>(vs_code, 0x12345678u);
        st<uint32_t>(vs_code + 0x30, (1u << 10) | 1u); // Vertex SPH

        st<uint32_t>(fs_ctl, 0x98761234u);
        st<uint32_t>(fs_ctl + 0x20, 0x880u);
        st<uint32_t>(fs_ctl + 0x704, 0x100u);
        st<uint32_t>(fs_code, 0x12345678u);
        st<uint32_t>(fs_code + 0x30, (5u << 10) | 1u); // Fragment SPH

        const uint64_t sd_arr = pool_mem + 0x18000;
        st<uint64_t>(sd_arr + 0, vs_code); st<uint64_t>(sd_arr + 8, vs_ctl);
        st<uint64_t>(sd_arr + 16, fs_code); st<uint64_t>(sd_arr + 24, fs_ctl);

        ctx.x[0] = prog; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnProgramInitialize"));
        ctx.x[0] = prog; ctx.x[1] = 2; ctx.x[2] = sd_arr;
        runtime.call(ctx, lookup("nvnProgramSetShaders"));
        if (ctx.x[0] != 1 || backend.programs_loaded != 1 || backend.last_program.stage_count != 2 ||
            !backend.last_program.stages[0].has_key ||
            backend.last_program.stages[0].stage != NVN_SHADER_STAGE_VERTEX ||
            backend.last_program.stages[1].stage != NVN_SHADER_STAGE_FRAGMENT)
            throw std::runtime_error("Program shader key or stage detection failed");

        // Textures + Window
        auto make_rt = [&](uint64_t tex_addr, uint64_t pool_off) {
            ctx.x[0] = tex_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnTextureBuilderSetDevice"));
            ctx.x[0] = tex_bld; runtime.call(ctx, lookup("nvnTextureBuilderSetDefaults"));
            ctx.x[0] = tex_bld; ctx.x[1] = NVN_TEXTURE_TARGET_2D; runtime.call(ctx, lookup("nvnTextureBuilderSetTarget"));
            ctx.x[0] = tex_bld; ctx.x[1] = NVN_FORMAT_RGBA8; runtime.call(ctx, lookup("nvnTextureBuilderSetFormat"));
            ctx.x[0] = tex_bld; ctx.x[1] = 64; ctx.x[2] = 64; runtime.call(ctx, lookup("nvnTextureBuilderSetSize2D"));
            ctx.x[0] = tex_bld; ctx.x[1] = pool; ctx.x[2] = pool_off; runtime.call(ctx, lookup("nvnTextureBuilderSetStorage"));
            ctx.x[0] = tex_addr; ctx.x[1] = tex_bld; runtime.call(ctx, lookup("nvnTextureInitialize"));
            if (ctx.x[0] != 1) throw std::runtime_error("Texture init failed");
        };
        make_rt(tex0, 0x100000);
        make_rt(tex1, 0x140000);

        const uint64_t win_tex_list = pool_mem + 0x2000;
        st<uint64_t>(win_tex_list, tex0);
        st<uint64_t>(win_tex_list + 8, tex1);
        ctx.x[0] = win_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnWindowBuilderSetDevice"));
        ctx.x[0] = win_bld; runtime.call(ctx, lookup("nvnWindowBuilderSetDefaults"));
        ctx.x[0] = win_bld; ctx.x[1] = 2; ctx.x[2] = win_tex_list; runtime.call(ctx, lookup("nvnWindowBuilderSetTextures"));
        ctx.x[0] = win; ctx.x[1] = win_bld; runtime.call(ctx, lookup("nvnWindowInitialize"));
        if (ctx.x[0] != 1) throw std::runtime_error("Window init failed");

        // Queue + Sync + Command Buffer recording
        ctx.x[0] = queue_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnQueueBuilderSetDevice"));
        ctx.x[0] = queue_bld; runtime.call(ctx, lookup("nvnQueueBuilderSetDefaults"));
        ctx.x[0] = queue; ctx.x[1] = queue_bld; runtime.call(ctx, lookup("nvnQueueInitialize"));
        if (ctx.x[0] != 1) throw std::runtime_error("Queue init failed");
        ctx.x[0] = sync; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnSyncInitialize"));

        ctx.x[0] = cmd; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnCommandBufferInitialize"));
        ctx.x[0] = cmd; ctx.x[1] = pool; ctx.x[2] = 0x20000; ctx.x[3] = 0x10000;
        runtime.call(ctx, lookup("nvnCommandBufferAddCommandMemory"));
        ctx.x[0] = cmd; ctx.x[1] = pool_mem + 0x30000; ctx.x[2] = 0x4000;
        runtime.call(ctx, lookup("nvnCommandBufferAddControlMemory"));

        ctx.x[0] = cmd; runtime.call(ctx, lookup("nvnCommandBufferBeginRecording"));
        // SetRenderTargets, ClearColor, Viewport, Scissor, BindProgram, BindUBO, UpdateUB, DrawArrays, Dispatch, Barrier
        ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = win_tex_list; ctx.x[3] = 0; ctx.x[4] = 0; ctx.x[5] = 0;
        runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
        const uint64_t clear_rgba = pool_mem + 0x3000;
        st<float>(clear_rgba, 0.1f); st<float>(clear_rgba + 4, 0.2f);
        st<float>(clear_rgba + 8, 0.3f); st<float>(clear_rgba + 12, 1.0f);
        ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_rgba; ctx.x[3] = 0xf;
        runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
        ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = 0; ctx.x[3] = 64; ctx.x[4] = 64;
        runtime.call(ctx, lookup("nvnCommandBufferSetViewport"));
        ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = 0; ctx.x[3] = 64; ctx.x[4] = 64;
        runtime.call(ctx, lookup("nvnCommandBufferSetScissor"));
        ctx.x[0] = cmd; ctx.v[0].f[0] = 4.0f;
        runtime.call(ctx, lookup("nvnCommandBufferSetPointSize"));
        ctx.x[0] = cmd; ctx.x[1] = prog; ctx.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT;
        runtime.call(ctx, lookup("nvnCommandBufferBindProgram"));
        ctx.x[0] = cmd; ctx.x[1] = NVN_SHADER_STAGE_VERTEX; ctx.x[2] = 0; ctx.x[3] = pool_mem; ctx.x[4] = 256;
        runtime.call(ctx, lookup("nvnCommandBufferBindUniformBuffer"));
        ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = 0; ctx.x[3] = 3;
        runtime.call(ctx, lookup("nvnCommandBufferDrawArrays"));
        ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = 1; ctx.x[3] = 1;
        runtime.call(ctx, lookup("nvnCommandBufferDispatchCompute"));
        ctx.x[0] = cmd; ctx.x[1] = 0xff;
        runtime.call(ctx, lookup("nvnCommandBufferBarrier"));
        ctx.x[0] = cmd; runtime.call(ctx, lookup("nvnCommandBufferEndRecording"));
        const uint64_t handle = ctx.x[0];
        if (!handle) throw std::runtime_error("Command buffer returned null handle");

        // Submit + FenceSync + SyncWait + Present loop across 4 frames (exceeds 2 swapchain slots)
        const uint64_t handle_arr = pool_mem + 0x4000;
        const uint64_t idx_out = pool_mem + 0x4020;
        st<uint64_t>(handle_arr, handle);
        for (int frame = 0; frame < 4; ++frame) {
            ctx.x[0] = win; ctx.x[1] = sync; ctx.x[2] = idx_out;
            runtime.call(ctx, lookup("nvnWindowAcquireTexture"));
            if (ctx.x[0] != NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS)
                throw std::runtime_error("AcquireTexture failed on frame " + std::to_string(frame));
            const uint32_t tex_idx = ld<uint32_t>(idx_out);

            ctx.x[0] = queue; ctx.x[1] = 1; ctx.x[2] = handle_arr;
            runtime.call(ctx, lookup("nvnQueueSubmitCommands"));
            ctx.x[0] = queue; ctx.x[1] = sync; ctx.x[2] = 0; ctx.x[3] = 0;
            runtime.call(ctx, lookup("nvnQueueFenceSync"));
            ctx.x[0] = sync; ctx.x[1] = UINT64_MAX;
            runtime.call(ctx, lookup("nvnSyncWait"));
            if (ctx.x[0] != NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED)
                throw std::runtime_error("nvnSyncWait did not satisfy fence");

            ctx.x[0] = queue; ctx.x[1] = win; ctx.x[2] = tex_idx;
            runtime.call(ctx, lookup("nvnQueuePresentTexture"));
        }
        if (backend.submits != 4 || backend.presents != 4)
            throw std::runtime_error("Unexpected submit/present count");
        if (backend.point_size != 4.0f) throw std::runtime_error("NVN point size was not recorded");

        // Live HID polling through NvnGpuBackend
        const uint64_t npad_id = pool_mem + 0x4100;
        const uint64_t npad_out = pool_mem + 0x4120;
        st<uint32_t>(npad_id, 0);
        const auto get_npad = pc_aot::hid_override("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj");
        if (!get_npad) throw std::runtime_error("Missing HID override");
        ctx.x[0] = npad_out; ctx.x[1] = npad_id;
        get_npad(&ctx);
        const auto st_npad = pc_aot::read_guest<NpadState>(&ctx, npad_out);
        if (st_npad.buttons != backend.input.buttons || st_npad.lx != backend.input.lx || st_npad.ly != backend.input.ly)
            throw std::runtime_error("Live HID state did not flow from backend");

        // nn::audio AudioOut lifecycle + stereo PCM16 mixing
        horizon.audio.set_real_time_pacing(false);
        const uint64_t au_handle = pool_mem + 0x5000;
        const uint64_t au_param = pool_mem + 0x5100;
        const uint64_t au_buf = pool_mem + 0x5200;
        const uint64_t au_pcm = pool_mem + 0x5300;
        auto call_au = [&](std::string_view sym) {
            const auto fn = pc_aot::AudioService::override_for(sym);
            if (!fn) throw std::runtime_error("Missing audio override: " + std::string(sym));
            fn(&ctx);
        };
        ctx.x[0] = au_param;
        call_au("_ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE");
        ctx.x[0] = au_handle; ctx.x[1] = au_param;
        call_au("_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE");
        if (ctx.x[0] != 0) throw std::runtime_error("OpenDefaultAudioOut failed");
        ctx.x[0] = au_handle;
        call_au("_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE");
        if (ctx.x[0] != 0) throw std::runtime_error("StartAudioOut failed");

        const std::array<int16_t, 8> stereo_in{1000, -1000, 2000, -2000, 3000, -3000, 4000, -4000};
        std::memcpy(arena.writable(au_pcm, sizeof stereo_in).data(), stereo_in.data(), sizeof stereo_in);
        struct { uint64_t next, data, cap, sz, off; } abuf{0, au_pcm, sizeof stereo_in, sizeof stereo_in, 0};
        std::memcpy(arena.writable(au_buf, sizeof abuf).data(), &abuf, sizeof abuf);
        ctx.x[0] = au_handle; ctx.x[1] = au_buf;
        call_au("_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE");
        if (ctx.x[0] != 1) throw std::runtime_error("AppendAudioOutBuffer failed");

        std::array<int16_t, 8> stereo_out{};
        if (horizon.audio.drain_pcm16(stereo_out) != 4 || stereo_out != stereo_in)
            throw std::runtime_error("AudioService PCM16 ring output mismatch");
        horizon.audio.push_pcm16(stereo_in.data(), 4, 2, 1.0f);
        std::array<int16_t, 4> recent{};
        if (horizon.audio.drain_pcm16(recent, 2) != 2 ||
            !std::equal(recent.begin(), recent.end(), stereo_in.begin() + 4) ||
            horizon.audio.buffered_frames() != 0)
            throw std::runtime_error("Audio latency cap did not preserve the newest frames");
        ctx.x[0] = au_handle;
        call_au("_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE");
        if (ctx.x[0] != au_buf) throw std::runtime_error("AudioOut buffer was not released");
        ctx.x[0] = au_handle;
        call_au("_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE");
        ctx.x[0] = au_handle;
        call_au("_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE");

        // A second update must give a newly enabled effect one render to initialize.
        constexpr uint64_t audio_code = 0x90000000;
        constexpr std::string_view update_renderer = "_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm";
        constexpr std::string_view render_audio = "_ZN2nn5audio6server17AudioRenderSystem29ExecuteAudioRendererRenderingEv";
        const FnEntry audio_functions[] = {
            {0, +[](Ctx *c) {
                if (c->x[1] != 1) throw std::runtime_error("Renderer update arguments changed");
                auto &state = *reinterpret_cast<uint32_t *>(hp(c->x[0]));
                if (state == 1) throw std::runtime_error("Renderer overwrote an unprocessed effect update");
                state = 1;
                c->x[0] = 0;
            }},
            {4, +[](Ctx *c) {
                auto &state = *reinterpret_cast<uint32_t *>(hp(c->x[0]));
                if (state != 1) throw std::runtime_error("Unexpected renderer frame");
                state = 2;
                c->x[0] = 0;
            }},
        };
        uint64_t audio_base = 0;
        runtime.register_image(audio_code, 8, audio_functions, audio_base);
        horizon.audio.orig_sys_update = audio_code;
        horizon.audio.orig_exec_sys = audio_code + 4;
        horizon.audio.renderers.push_back(std::make_unique<pc_aot::AudioService::RendererSlot>());
        const uint64_t audio_system = pool_mem + 0x6000;
        for (int update = 0; update < 2; ++update) {
            ctx.x[0] = audio_system;
            ctx.x[1] = 1;
            call_au(update_renderer);
        }
        ctx.x[0] = audio_system;
        call_au(render_audio);
        ctx.x[0] = audio_system;
        ctx.x[1] = 1;
        call_au(update_renderer);

        // NEON SIMD fast-path equivalence check (vdup, vuzp1/2, vzip1/2, vtbl, clz_l)
        V128 va{}, vb{};
        for (int i = 0; i < 16; ++i) { va.b[i] = uint8_t(i); vb.b[i] = uint8_t(16 + i); }
        const V128 uz1 = vuzp1<uint32_t>(va, vb, 4);
        const V128 uz2 = vuzp2<uint32_t>(va, vb, 4);
        if (uz1.w[0] != va.w[0] || uz1.w[1] != va.w[2] || uz1.w[2] != vb.w[0] || uz1.w[3] != vb.w[2] ||
            uz2.w[0] != va.w[1] || uz2.w[1] != va.w[3] || uz2.w[2] != vb.w[1] || uz2.w[3] != vb.w[3])
            throw std::runtime_error("NEON vuzp1/vuzp2 u32 mismatch");
        const V128 zp1 = vzip1<uint16_t>(va, vb, 8);
        const V128 zp2 = vzip2<uint16_t>(va, vb, 8);
        if (zp1.h[0] != va.h[0] || zp1.h[1] != vb.h[0] || zp2.h[0] != va.h[4] || zp2.h[1] != vb.h[4])
            throw std::runtime_error("NEON vzip1/vzip2 u16 mismatch");
        V128 idx{};
        for (int i = 0; i < 16; ++i) idx.b[i] = uint8_t(i < 8 ? 15 - i : 20);
        const V128 tb = vtbl(&va, 1, idx, V128{}, 16, false);
        if (tb.b[0] != 15 || tb.b[7] != 8 || tb.b[8] != 0 || tb.b[15] != 0)
            throw std::runtime_error("NEON vtbl mismatch");
        if (clz_l<uint8_t>(0) != 8 || clz_l<uint8_t>(1) != 7 || clz_l<uint32_t>(0x80000000u) != 0)
            throw std::runtime_error("NEON clz_l mismatch");

        std::cout << "Verified full NVN, audio, HID & NEON SIMD runtime lifecycle\n";
        return 0;
    } catch (const std::exception &err) {
        std::cerr << err.what() << '\n';
        return 1;
    }
}
