// SPDX-License-Identifier: GPL-3.0-or-later
#include "../vulkan/astc.h"
#include "../vulkan/engine.h"
#include "../aot/runtime/nvn_boot.h"
#include "../aot/runtime/nvn_program.h"
#include "../aot/runtime/startup.h"

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

std::vector<uint32_t> load_spv(const char *path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto len = file.tellg();
    if (len < 20 || len % 4 != 0) throw std::runtime_error(std::string("Invalid SPIR-V: ") + path);
    std::vector<uint32_t> words(static_cast<size_t>(len) / 4);
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(words.data()), len))
        throw std::runtime_error(std::string("Read failed: ") + path);
    return words;
}

struct Vertex {
    float pos[2];
    float col[4];
};
constexpr Vertex TriangleVerts[3] = {
    {{-0.78f, 0.72f}, {1.0f, 0.25f, 0.36f, 1.0f}},
    {{0.78f, 0.72f}, {0.27f, 0.84f, 0.99f, 1.0f}},
    {{0.0f, -0.8f}, {0.97f, 0.89f, 0.27f, 1.0f}},
};
constexpr uint16_t TriangleIndices[3] = {0, 1, 2};

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc != 4) {
            std::cerr << "Usage: inkypaint-vulkan-engine-test <vert.spv> <frag.spv> <pipeline_cache.bin>\n";
            return 2;
        }
        const auto vs_words = load_spv(argv[1]);
        const auto fs_words = load_spv(argv[2]);
        const std::filesystem::path cache_path = argv[3];
        std::error_code ec;
        std::filesystem::remove(cache_path, ec);

        // 1. Verify ASTC native mapping & software void-extent decode for GTX 1080 / desktop GPUs.
        for (uint32_t f = 0x79; f <= 0x94; ++f) {
            bool srgb = false;
            if (nvk::astc_native_vk_format(f, srgb) == VK_FORMAT_UNDEFINED || srgb != (f >= 0x87))
                throw std::runtime_error("ASTC native Vulkan format mapping failed");
        }
        std::array<uint8_t, 16> void_block{};
        void_block[0] = 0xfc; void_block[1] = 0xfd; // 2D void-extent header
        // RGBA16 constant color: R=200<<8, G=100<<8, B=50<<8, A=255<<8
        void_block[9] = 200; void_block[11] = 100; void_block[13] = 50; void_block[15] = 255;
        std::array<uint8_t, 4 * 4 * 4> decoded{};
        if (!nvk::decode_astc_image_2d(void_block, 4, 4, 4, 4, false, decoded))
            throw std::runtime_error("ASTC 2D void-extent decode failed");
        for (size_t i = 0; i < 16; ++i) {
            if (decoded[i * 4 + 0] != 200 || decoded[i * 4 + 1] != 100 ||
                decoded[i * 4 + 2] != 50 || decoded[i * 4 + 3] != 255)
                throw std::runtime_error("ASTC decoded pixel mismatch");
        }

        // 2. Verify dmsh_xlate .res.json reflection annotation (c[0]/c[1]/c[2]/UBO/SSBO/bindless).
        std::vector<nvk::ReflectedBinding> refl(6);
        for (uint32_t i = 0; i < 6; ++i) refl[i].binding = i;
        const std::string_view sample_res = R"({
            "cbufs": [
                {"binding": 0, "slot": 0, "fixed": 0},
                {"binding": 1, "slot": 1, "fixed": 0},
                {"binding": 2, "slot": 2, "fixed": 0},
                {"binding": 3, "slot": 5, "fixed": 64}
            ],
            "sbufs": [
                {"binding": 4, "slot": 1, "cb_slot": 4, "cb_offset": 8, "flags": 1}
            ],
            "textures": [
                {"binding": 5, "type": 1, "cbuf_slot": 2, "handle": 10, "array": 1, "separate": false, "flags": 0}
            ]
        })";
        nvk::apply_res_json(sample_res, VK_SHADER_STAGE_FRAGMENT_BIT, refl);
        if (refl[0].kind != nvk::BindingKind::CbufDriver0 ||
            refl[1].kind != nvk::BindingKind::CbufDriver1 ||
            refl[2].kind != nvk::BindingKind::CbufDriver2 ||
            refl[3].kind != nvk::BindingKind::CbufGame || refl[3].slot != 2 ||
            refl[4].kind != nvk::BindingKind::SbufBindlessUbo || refl[4].slot != 1 || refl[4].byte_offset != 32 ||
            refl[5].kind != nvk::BindingKind::TextureCombined || refl[5].slot != 1)
            throw std::runtime_error("dmsh_xlate .res.json reflection annotation mismatch");

        // Run the full guest AOT NVN -> VulkanNvnEngine pipeline across 6 frames.
        auto run_session = [&](bool expect_cache_file) {
            pc_aot::GuestArena arena(1ull << 39);
            pc_aot::HorizonBoot horizon{arena};
            nvk::EngineConfig cfg{};
            cfg.pipeline_cache_path = cache_path;
            cfg.target_fps = 0; // unthrottled in unit test so CI stays fast
            nvk::VulkanNvnEngine engine(horizon, cfg);
            horizon.gpu_backend = &engine;

            pc_aot::GuestRuntime runtime(arena.bytes(), pc_aot::HorizonBoot::service);
            pc_aot::install_nvn_entry_points(runtime);

            Ctx ctx{};
            ctx.rt = &horizon;
            pc_aot::initialize_main_thread(arena, ctx);

            ctx.x[1] = 0x1000000;
            runtime.syscall(ctx, 0x01);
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
                if (!q.x[0]) throw std::runtime_error("Missing NVN symbol: " + std::string(fn));
                return q.x[0];
            };

            const uint64_t obj = heap + 0x10000;
            const uint64_t dev = obj, dev_bld = obj + 0x3000;
            const uint64_t pool_bld = obj + 0x3100, pool = obj + 0x3200;
            const uint64_t queue_bld = obj + 0x3400, queue = obj + 0x3500;
            const uint64_t sync = obj + 0x6000, prog = obj + 0x6100, cmd = obj + 0x6500;
            const uint64_t tex_bld = obj + 0x6800, tex0 = obj + 0x6a00, tex1 = obj + 0x6b00, tex2 = obj + 0x6c00;
            const uint64_t win_bld = obj + 0x6d00, win = obj + 0x6e00;
            const uint64_t vattr = obj + 0x7000, vstream = obj + 0x7100;
            const uint64_t pool_mem = heap + 0x100000;

            ctx.x[0] = dev_bld; runtime.call(ctx, lookup("nvnDeviceBuilderSetDefaults"));
            ctx.x[0] = dev; ctx.x[1] = dev_bld; runtime.call(ctx, lookup("nvnDeviceInitialize"));
            ctx.x[0] = dev; ctx.x[1] = NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT;
            runtime.call(ctx, lookup("nvnDeviceSetWindowOriginMode"));

            // Populate vertices, indices, and Maxwell control headers inside the memory pool.
            const uint64_t vbuf_addr = pool_mem + 0x1000;
            const uint64_t ibuf_addr = pool_mem + 0x2000;
            std::memcpy(arena.writable(vbuf_addr, sizeof TriangleVerts).data(), TriangleVerts, sizeof TriangleVerts);
            std::memcpy(arena.writable(ibuf_addr, sizeof TriangleIndices).data(), TriangleIndices, sizeof TriangleIndices);

            const uint64_t vs_ctl = pool_mem + 0x10000, vs_code = pool_mem + 0x12000;
            const uint64_t fs_ctl = pool_mem + 0x14000, fs_code = pool_mem + 0x16000;
            st<uint32_t>(vs_ctl, 0x98761234u); st<uint32_t>(vs_ctl + 0x20, 0x880u); st<uint32_t>(vs_ctl + 0x704, 0x100u);
            st<uint32_t>(vs_code, 0x12345678u); st<uint32_t>(vs_code + 0x30, (1u << 10) | 1u);
            st<uint32_t>(fs_ctl, 0x98761234u); st<uint32_t>(fs_ctl + 0x20, 0x880u); st<uint32_t>(fs_ctl + 0x704, 0x100u);
            st<uint32_t>(fs_code, 0x12345678u); st<uint32_t>(fs_code + 0x30, (5u << 10) | 1u);

            // Pre-register the exact SHA-256 keys of our synthetic Maxwell shaders with probe SPIR-V.
            std::array<uint8_t, 8> vs_key{}, fs_key{};
            pc_aot::nvn_compute_shader_key(arena.readable_prefix(vs_ctl, 0x880), arena.readable_prefix(vs_code, 0x100), vs_key);
            pc_aot::nvn_compute_shader_key(arena.readable_prefix(fs_ctl, 0x880), arena.readable_prefix(fs_code, 0x100), fs_key);
            auto to_hex = [](const std::array<uint8_t, 8> &k) {
                pc_aot::NvnShaderStageInfo s{}; s.key = k; return s.hex_key();
            };
            if (!engine.register_shader_spirv(to_hex(vs_key), VK_SHADER_STAGE_VERTEX_BIT, vs_words) ||
                !engine.register_shader_spirv(to_hex(fs_key), VK_SHADER_STAGE_FRAGMENT_BIT, fs_words))
                throw std::runtime_error("Failed to register SPIR-V shaders");

            ctx.x[0] = pool_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDevice"));
            ctx.x[0] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDefaults"));
            ctx.x[0] = pool_bld; ctx.x[1] = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetFlags"));
            ctx.x[0] = pool_bld; ctx.x[1] = pool_mem; ctx.x[2] = 0x800000;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetStorage"));
            ctx.x[0] = pool; ctx.x[1] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolInitialize"));

            const uint64_t sd_arr = pool_mem + 0x18000;
            st<uint64_t>(sd_arr + 0, vs_code); st<uint64_t>(sd_arr + 8, vs_ctl);
            st<uint64_t>(sd_arr + 16, fs_code); st<uint64_t>(sd_arr + 24, fs_ctl);
            ctx.x[0] = prog; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnProgramInitialize"));
            ctx.x[0] = prog; ctx.x[1] = 2; ctx.x[2] = sd_arr; runtime.call(ctx, lookup("nvnProgramSetShaders"));

            // Triple-buffered 320x240 RGBA8 window textures.
            auto make_rt = [&](uint64_t tex_addr, uint64_t off) {
                ctx.x[0] = tex_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnTextureBuilderSetDevice"));
                ctx.x[0] = tex_bld; runtime.call(ctx, lookup("nvnTextureBuilderSetDefaults"));
                ctx.x[0] = tex_bld; ctx.x[1] = NVN_TEXTURE_TARGET_2D; runtime.call(ctx, lookup("nvnTextureBuilderSetTarget"));
                ctx.x[0] = tex_bld; ctx.x[1] = NVN_FORMAT_RGBA8; runtime.call(ctx, lookup("nvnTextureBuilderSetFormat"));
                ctx.x[0] = tex_bld; ctx.x[1] = 320; ctx.x[2] = 240; runtime.call(ctx, lookup("nvnTextureBuilderSetSize2D"));
                ctx.x[0] = tex_bld; ctx.x[1] = pool; ctx.x[2] = off; runtime.call(ctx, lookup("nvnTextureBuilderSetStorage"));
                ctx.x[0] = tex_addr; ctx.x[1] = tex_bld; runtime.call(ctx, lookup("nvnTextureInitialize"));
            };
            make_rt(tex0, 0x200000);
            make_rt(tex1, 0x300000);
            make_rt(tex2, 0x400000);

            const uint64_t win_texs = pool_mem + 0x3000;
            st<uint64_t>(win_texs, tex0); st<uint64_t>(win_texs + 8, tex1); st<uint64_t>(win_texs + 16, tex2);
            ctx.x[0] = win_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnWindowBuilderSetDevice"));
            ctx.x[0] = win_bld; runtime.call(ctx, lookup("nvnWindowBuilderSetDefaults"));
            ctx.x[0] = win_bld; ctx.x[1] = 3; ctx.x[2] = win_texs; runtime.call(ctx, lookup("nvnWindowBuilderSetTextures"));
            ctx.x[0] = win; ctx.x[1] = win_bld; runtime.call(ctx, lookup("nvnWindowInitialize"));

            ctx.x[0] = queue_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnQueueBuilderSetDevice"));
            ctx.x[0] = queue_bld; runtime.call(ctx, lookup("nvnQueueBuilderSetDefaults"));
            ctx.x[0] = queue; ctx.x[1] = queue_bld; runtime.call(ctx, lookup("nvnQueueInitialize"));
            ctx.x[0] = sync; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnSyncInitialize"));

            // Configure vertex attributes & stream state.
            ctx.x[0] = vattr; runtime.call(ctx, lookup("nvnVertexAttribStateSetDefaults"));
            ctx.x[0] = vattr; ctx.x[1] = NVN_FORMAT_RG32F; ctx.x[2] = offsetof(Vertex, pos);
            runtime.call(ctx, lookup("nvnVertexAttribStateSetFormat"));
            ctx.x[0] = vattr; ctx.x[1] = 0; runtime.call(ctx, lookup("nvnVertexAttribStateSetStreamIndex"));

            ctx.x[0] = vattr + 4; runtime.call(ctx, lookup("nvnVertexAttribStateSetDefaults"));
            ctx.x[0] = vattr + 4; ctx.x[1] = NVN_FORMAT_RGBA32F; ctx.x[2] = offsetof(Vertex, col);
            runtime.call(ctx, lookup("nvnVertexAttribStateSetFormat"));
            ctx.x[0] = vattr + 4; ctx.x[1] = 0; runtime.call(ctx, lookup("nvnVertexAttribStateSetStreamIndex"));

            ctx.x[0] = vstream; runtime.call(ctx, lookup("nvnVertexStreamStateSetDefaults"));
            ctx.x[0] = vstream; ctx.x[1] = sizeof(Vertex); runtime.call(ctx, lookup("nvnVertexStreamStateSetStride"));

            ctx.x[0] = cmd; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnCommandBufferInitialize"));
            const uint64_t clear_rgba = pool_mem + 0x3100;
            st<float>(clear_rgba, 0.035f); st<float>(clear_rgba + 4, 0.055f);
            st<float>(clear_rgba + 8, 0.09f); st<float>(clear_rgba + 12, 1.0f);
            const uint64_t rt_slot = pool_mem + 0x3200;
            const uint64_t handle_arr = pool_mem + 0x3300;
            const uint64_t idx_out = pool_mem + 0x3320;

            for (int frame = 0; frame < 6; ++frame) {
                ctx.x[0] = win; ctx.x[1] = sync; ctx.x[2] = idx_out;
                runtime.call(ctx, lookup("nvnWindowAcquireTexture"));
                const uint32_t tex_idx = ld<uint32_t>(idx_out);
                const uint64_t target_tex = ld<uint64_t>(win_texs + tex_idx * 8);
                st<uint64_t>(rt_slot, target_tex);

                ctx.x[0] = cmd; ctx.x[1] = pool; ctx.x[2] = 0x40000; ctx.x[3] = 0x10000;
                runtime.call(ctx, lookup("nvnCommandBufferAddCommandMemory"));
                ctx.x[0] = cmd; ctx.x[1] = pool_mem + 0x50000; ctx.x[2] = 0x4000;
                runtime.call(ctx, lookup("nvnCommandBufferAddControlMemory"));

                ctx.x[0] = cmd; runtime.call(ctx, lookup("nvnCommandBufferBeginRecording"));
                ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = 0; ctx.x[5] = 0;
                runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_rgba; ctx.x[3] = 0xf;
                runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = 0; ctx.x[3] = 320; ctx.x[4] = 240;
                runtime.call(ctx, lookup("nvnCommandBufferSetViewport"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = 0; ctx.x[3] = 320; ctx.x[4] = 240;
                runtime.call(ctx, lookup("nvnCommandBufferSetScissor"));
                ctx.x[0] = cmd; ctx.x[1] = prog; ctx.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT;
                runtime.call(ctx, lookup("nvnCommandBufferBindProgram"));
                ctx.x[0] = cmd; ctx.x[1] = 2; ctx.x[2] = vattr;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexAttribState"));
                ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = vstream;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexStreamState"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = vbuf_addr; ctx.x[3] = sizeof TriangleVerts;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexBuffer"));
                ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
                ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
                runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
                ctx.x[0] = cmd; runtime.call(ctx, lookup("nvnCommandBufferEndRecording"));

                st<uint64_t>(handle_arr, ctx.x[0]);
                ctx.x[0] = queue; ctx.x[1] = 1; ctx.x[2] = handle_arr;
                runtime.call(ctx, lookup("nvnQueueSubmitCommands"));
                ctx.x[0] = queue; ctx.x[1] = sync; ctx.x[2] = 0; ctx.x[3] = 0;
                runtime.call(ctx, lookup("nvnQueueFenceSync"));
                ctx.x[0] = sync; ctx.x[1] = UINT64_MAX;
                runtime.call(ctx, lookup("nvnSyncWait"));
                if (ctx.x[0] != NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED &&
                    ctx.x[0] != NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED)
                    throw std::runtime_error("Vulkan fence wait failed");

                ctx.x[0] = queue; ctx.x[1] = win; ctx.x[2] = tex_idx;
                runtime.call(ctx, lookup("nvnQueuePresentTexture"));
            }

            std::vector<uint8_t> pixels;
            uint32_t w = 0, h = 0;
            if (!engine.readback_last_frame(pixels, w, h) || w != 320 || h != 240)
                throw std::runtime_error("Missing offscreen Vulkan engine readback");
            const uint8_t *corner = pixels.data();
            const uint8_t *center = pixels.data() + (120 * 320 + 160) * 4;
            if (corner[0] >= 16 || corner[1] >= 24 || corner[2] >= 32 || corner[3] != 255 ||
                center[0] <= 80 || center[1] <= 80 || center[3] != 255) {
                const auto st = engine.stats();
                throw std::runtime_error(
                    "Rendered Vulkan engine pixels did not match expected triangle: corner=(" +
                    std::to_string(corner[0]) + "," + std::to_string(corner[1]) + "," +
                    std::to_string(corner[2]) + "," + std::to_string(corner[3]) + ") center=(" +
                    std::to_string(center[0]) + "," + std::to_string(center[1]) + "," +
                    std::to_string(center[2]) + "," + std::to_string(center[3]) + ") draws=" +
                    std::to_string(st.draws) + " pipes=" + std::to_string(st.pipelines_compiled));
            }

            const auto st = engine.stats();
            if (st.submissions != 6 || st.presents != 6 || st.draws != 6 || st.pipelines_compiled != 1)
                throw std::runtime_error("Pipeline cache did not reuse compiled pipeline across frames");
            std::cout << "Session OK on " << engine.device_name() << ": " << st.presents
                      << " frames, " << st.pipelines_compiled << " pipeline compiled (cache_exists="
                      << expect_cache_file << ")\n";
        };

        run_session(false);
        if (!std::filesystem::exists(cache_path) || std::filesystem::file_size(cache_path) == 0)
            throw std::runtime_error("VkPipelineCache was not persisted to disk");
        run_session(true);
        return 0;
    } catch (const std::exception &err) {
        std::cerr << err.what() << '\n';
        return 1;
    }
}
