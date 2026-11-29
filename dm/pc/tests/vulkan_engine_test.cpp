// SPDX-License-Identifier: GPL-3.0-or-later
#include "../vulkan/astc.h"
#include "../vulkan/engine.h"
#include "../aot/runtime/nvn_boot.h"
#include "../aot/runtime/nvn_program.h"
#include "../aot/runtime/startup.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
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
        if (argc != 5) {
            std::cerr << "Usage: inkypaint-vulkan-engine-test <vert.spv> <frag.spv> <pipeline_cache.bin> <feedback.spv>\n";
            return 2;
        }
        const auto vs_words = load_spv(argv[1]);
        const auto fs_words = load_spv(argv[2]);
        const auto feedback_words = load_spv(argv[4]);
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
        // One nonconstant block from a synthetic RGBA gradient, decoded by Arm astcenc.
        constexpr std::array<uint8_t, 16> gradient_block{
            0xad, 0x87, 0x47, 0x40, 0x00, 0x08, 0x60, 0x0a, 0x50, 0x86, 0xa5, 0xbd, 0x47, 0xc7, 0x98, 0x00,
        };
        constexpr std::array<uint8_t, 64> gradient_pixels{
            0, 0, 0, 4, 17, 0, 1, 9, 42, 1, 2, 14, 79, 2, 3, 20,
            6, 2, 3, 20, 33, 3, 4, 25, 53, 4, 6, 32, 66, 6, 8, 42,
            8, 5, 7, 38, 35, 6, 8, 44, 52, 7, 10, 50, 61, 9, 12, 61,
            8, 9, 12, 61, 26, 10, 13, 66, 43, 11, 14, 71, 61, 12, 16, 77,
        };
        if (!nvk::decode_astc_image_2d(gradient_block, 4, 4, 4, 4, false, decoded) || decoded != gradient_pixels)
            throw std::runtime_error("ASTC gradient decode mismatch");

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
        auto run_session = [&](bool expect_cache_file, bool test_feedback = false) {
            pc_aot::GuestArena arena(1ull << 39);
            pc_aot::HorizonBoot horizon{arena};
            nvk::EngineConfig cfg{};
            cfg.pipeline_cache_path = cache_path;
            cfg.async_pipelines = true;
            cfg.target_fps = 0; // unthrottled in unit test so CI stays fast
            nvk::VulkanNvnEngine engine(horizon, cfg);
            const bool has_cache_data = expect_cache_file &&
                std::filesystem::file_size(cache_path) > sizeof(VkPipelineCacheHeaderVersionOne);
            if (engine.pipeline_cache_loaded() != has_cache_data)
                throw std::runtime_error("Unexpected Vulkan pipeline cache load status");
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
                !engine.register_shader_spirv(to_hex(fs_key), VK_SHADER_STAGE_FRAGMENT_BIT,
                                              test_feedback ? feedback_words : fs_words))
                throw std::runtime_error("Failed to register SPIR-V shaders");

            ctx.x[0] = pool_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDevice"));
            ctx.x[0] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDefaults"));
            ctx.x[0] = pool_bld; ctx.x[1] = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetFlags"));
            ctx.x[0] = pool_bld; ctx.x[1] = pool_mem; ctx.x[2] = 0x800000;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetStorage"));
            ctx.x[0] = pool; ctx.x[1] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolInitialize"));
            const uint64_t alias_pool = obj + 0x7800;
            ctx.x[0] = alias_pool; ctx.x[1] = pool_bld;
            runtime.call(ctx, lookup("nvnMemoryPoolInitialize"));
            if (!ctx.x[0]) throw std::runtime_error("Could not initialize the aliased NVN memory pool");
            ctx.x[0] = alias_pool;
            runtime.call(ctx, lookup("nvnMemoryPoolFinalize"));

            const uint64_t sd_arr = pool_mem + 0x18000;
            st<uint64_t>(sd_arr + 0, vs_code); st<uint64_t>(sd_arr + 8, vs_ctl);
            st<uint64_t>(sd_arr + 16, fs_code); st<uint64_t>(sd_arr + 24, fs_ctl);
            ctx.x[0] = prog; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnProgramInitialize"));
            ctx.x[0] = prog; ctx.x[1] = 2; ctx.x[2] = sd_arr; runtime.call(ctx, lookup("nvnProgramSetShaders"));

            // Triple-buffered 320x240 RGBA8 window textures.
            constexpr uint64_t linear_offset = 0x400000;
            constexpr uint32_t linear_pitch = 1408;
            auto make_rt = [&](uint64_t tex_addr, uint64_t off) {
                ctx.x[0] = tex_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnTextureBuilderSetDevice"));
                ctx.x[0] = tex_bld; runtime.call(ctx, lookup("nvnTextureBuilderSetDefaults"));
                ctx.x[0] = tex_bld; ctx.x[1] = NVN_TEXTURE_TARGET_2D; runtime.call(ctx, lookup("nvnTextureBuilderSetTarget"));
                ctx.x[0] = tex_bld; ctx.x[1] = NVN_FORMAT_RGBA8; runtime.call(ctx, lookup("nvnTextureBuilderSetFormat"));
                ctx.x[0] = tex_bld; ctx.x[1] = 320; ctx.x[2] = 240; runtime.call(ctx, lookup("nvnTextureBuilderSetSize2D"));
                if (off == linear_offset) {
                    ctx.x[0] = tex_bld; ctx.x[1] = NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET;
                    runtime.call(ctx, lookup("nvnTextureBuilderSetFlags"));
                    ctx.x[0] = tex_bld; ctx.x[1] = linear_pitch;
                    runtime.call(ctx, lookup("nvnTextureBuilderSetStride"));
                }
                ctx.x[0] = tex_bld; ctx.x[1] = pool; ctx.x[2] = off; runtime.call(ctx, lookup("nvnTextureBuilderSetStorage"));
                ctx.x[0] = tex_addr; ctx.x[1] = tex_bld; runtime.call(ctx, lookup("nvnTextureInitialize"));
            };
            make_rt(tex0, 0x200000);
            make_rt(tex1, 0x300000);
            make_rt(tex2, linear_offset);
            const uint64_t linear_mem = pool_mem + linear_offset;
            st<uint8_t>(linear_mem + 320 * 4, 0xa5);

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
            const uint64_t texture_pool = obj + 0x7200;
            constexpr uint32_t texture_id = 256;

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
                // The probe vertex shader uses only locations 0 and 1.
                ctx.x[0] = vattr + 8; runtime.call(ctx, lookup("nvnVertexAttribStateSetDefaults"));
                ctx.x[0] = vattr + 8; ctx.x[1] = NVN_FORMAT_RGBA32F; ctx.x[2] = 4 * frame;
                runtime.call(ctx, lookup("nvnVertexAttribStateSetFormat"));
                ctx.x[0] = cmd; ctx.x[1] = 3; ctx.x[2] = vattr;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexAttribState"));
                ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = vstream;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexStreamState"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = vbuf_addr; ctx.x[3] = sizeof TriangleVerts;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexBuffer"));
                if (test_feedback) {
                    horizon.texture_descriptors[texture_pool][texture_id] = {ld<pc_aot::NvnTexture>(target_tex), {}};
                    horizon.texture_pool_gen.fetch_add(1, std::memory_order_release);
                    ctx.x[0] = cmd; ctx.x[1] = texture_pool;
                    runtime.call(ctx, lookup("nvnCommandBufferSetTexturePool"));
                    ctx.x[0] = cmd; ctx.x[1] = NVN_SHADER_STAGE_FRAGMENT; ctx.x[2] = 0; ctx.x[3] = texture_id;
                    runtime.call(ctx, lookup("nvnCommandBufferBindTexture"));
                }
                auto draw = [&] {
                    ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
                    ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
                    runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
                };
                draw();
                if (test_feedback) {
                    if (frame % 2) {
                        ctx.x[0] = cmd;
                        ctx.x[1] = NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT;
                        runtime.call(ctx, lookup("nvnCommandBufferBarrier"));
                    }
                    draw();
                }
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
                if (tex_idx == 2) {
                    const uint64_t center = linear_mem + 120 * linear_pitch + 160 * 4;
                    const auto red = ld<uint8_t>(center);
                    const auto green = ld<uint8_t>(center + 1);
                    const bool matches = !test_feedback ? red > 80 && green > 80 :
                        frame % 2 ? red == 9 && green == 14 : red == 246 && green == 241;
                    if (ld<uint8_t>(linear_mem + 3) != 255 || !matches ||
                        ld<uint8_t>(linear_mem + 320 * 4) != 0xa5)
                        throw std::runtime_error("Linear target pixels were not published at the guest pitch on fence completion");
                }

                ctx.x[0] = queue; ctx.x[1] = win; ctx.x[2] = tex_idx;
                runtime.call(ctx, lookup("nvnQueuePresentTexture"));
            }

            std::vector<uint8_t> pixels;
            uint32_t w = 0, h = 0;
            if (!engine.readback_last_frame(pixels, w, h) || w != 320 || h != 240)
                throw std::runtime_error("Missing offscreen Vulkan engine readback");
            const uint8_t *corner = pixels.data();
            const uint8_t *center = pixels.data() + (120 * 320 + 160) * 4;
            const bool shape_matches = test_feedback ? std::memcmp(center, corner, 4) == 0 :
                center[0] > 80 && center[1] > 80 && center[3] == 255;
            if (corner[0] >= 16 || corner[1] >= 24 || corner[2] >= 32 || corner[3] != 255 ||
                !shape_matches) {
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
            if (st.submissions != 6 || st.presents != 6 || st.draws != (test_feedback ? 12u : 6u) ||
                st.pipelines_compiled != 1)
                throw std::runtime_error("Async Vulkan pipeline creation did not preserve every draw and reuse the pipeline");
            if (st.feedback_copies != (test_feedback ? 9u : 0u))
                throw std::runtime_error("Attachment feedback copies did not follow NVN barriers and submissions");
            std::cout << "Session OK on " << engine.device_name() << ": " << st.presents
                      << " frames, " << st.pipelines_compiled << " pipeline compiled (cache_exists="
                      << expect_cache_file << ")\n";
            if (test_feedback && !std::getenv("DM_PC_NO_ASYNC_SUBMIT")) {
                const std::array<uint8_t, 8> invalid_stream{};
                const auto ticket = engine.submit_commands(queue, NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT, invalid_stream);
                if (engine.wait_fence(ticket, 2'000'000'000ull) != NVN_SYNC_WAIT_RESULT_FAILED)
                    throw std::runtime_error("Failed Vulkan replay appeared to have a valid fence");
                for (int attempt = 0; attempt < 2; ++attempt) {
                    bool rejected = false;
                    try {
                        engine.submit_commands(queue, NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT, invalid_stream);
                    } catch (const std::runtime_error &e) {
                        rejected = std::string_view(e.what()).find("Invalid NVN record size") != std::string_view::npos;
                    }
                    if (!rejected) throw std::runtime_error("Vulkan replay accepted work after its fatal error");
                }
            }
        };

        // An invalid cache must leave pipeline creation enabled and be replaced.
        std::ofstream(cache_path, std::ios::binary) << std::string(64, '\0');
        run_session(false);
        if (!std::filesystem::exists(cache_path) || std::filesystem::file_size(cache_path) == 0)
            throw std::runtime_error("VkPipelineCache was not persisted to disk");
        run_session(true);
        run_session(true, true);

        // 3. Verify partial color/stencil clear masks, occlusion queries + conditional rendering,
        //    and deferred UBO/SSBO binds on the real Vulkan GPU.
        {
            pc_aot::GuestArena arena(1ull << 39);
            pc_aot::HorizonBoot horizon{arena};
            nvk::EngineConfig cfg{};
            cfg.pipeline_cache_path = cache_path;
            cfg.async_pipelines = false;
            cfg.target_fps = 0;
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
            const uint64_t pool_bld = obj + 0x3100, pool = obj + 0x3200, dev_pool = obj + 0x3300;
            const uint64_t queue_bld = obj + 0x3400, queue = obj + 0x3500;
            const uint64_t sync = obj + 0x6000, prog = obj + 0x6100, cmd = obj + 0x6500;
            const uint64_t tex_bld = obj + 0x6800, color_tex = obj + 0x6a00, ds_tex = obj + 0x6b00;
            const uint64_t win_bld = obj + 0x6d00, win = obj + 0x6e00;
            const uint64_t vattr = obj + 0x7000, vstream = obj + 0x7100, ds_state = obj + 0x7200;
            const uint64_t pool_mem = heap + 0x100000;
            const uint64_t dev_pool_mem = heap + 0x900000;

            ctx.x[0] = dev_bld; runtime.call(ctx, lookup("nvnDeviceBuilderSetDefaults"));
            ctx.x[0] = dev; ctx.x[1] = dev_bld; runtime.call(ctx, lookup("nvnDeviceInitialize"));
            ctx.x[0] = dev; ctx.x[1] = NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT;
            runtime.call(ctx, lookup("nvnDeviceSetWindowOriginMode"));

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
            std::array<uint8_t, 8> vs_key{}, fs_key{};
            pc_aot::nvn_compute_shader_key(arena.readable_prefix(vs_ctl, 0x880), arena.readable_prefix(vs_code, 0x100), vs_key);
            pc_aot::nvn_compute_shader_key(arena.readable_prefix(fs_ctl, 0x880), arena.readable_prefix(fs_code, 0x100), fs_key);
            auto to_hex = [](const std::array<uint8_t, 8> &k) {
                pc_aot::NvnShaderStageInfo s{}; s.key = k; return s.hex_key();
            };
            if (!engine.register_shader_spirv(to_hex(vs_key), VK_SHADER_STAGE_VERTEX_BIT, vs_words) ||
                !engine.register_shader_spirv(to_hex(fs_key), VK_SHADER_STAGE_FRAGMENT_BIT, fs_words))
                throw std::runtime_error("Failed to register regression test SPIR-V shaders");

            ctx.x[0] = pool_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDevice"));
            ctx.x[0] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetDefaults"));
            ctx.x[0] = pool_bld; ctx.x[1] = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetFlags"));
            ctx.x[0] = pool_bld; ctx.x[1] = pool_mem; ctx.x[2] = 0x600000;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetStorage"));
            ctx.x[0] = pool; ctx.x[1] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolInitialize"));

            // Also create a CPU_NO_ACCESS (device-local) pool to verify conservative conditional rendering.
            ctx.x[0] = pool_bld; ctx.x[1] = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetFlags"));
            ctx.x[0] = pool_bld; ctx.x[1] = dev_pool_mem; ctx.x[2] = 0x100000;
            runtime.call(ctx, lookup("nvnMemoryPoolBuilderSetStorage"));
            ctx.x[0] = dev_pool; ctx.x[1] = pool_bld; runtime.call(ctx, lookup("nvnMemoryPoolInitialize"));

            const uint64_t sd_arr = pool_mem + 0x18000;
            st<uint64_t>(sd_arr + 0, vs_code); st<uint64_t>(sd_arr + 8, vs_ctl);
            st<uint64_t>(sd_arr + 16, fs_code); st<uint64_t>(sd_arr + 24, fs_ctl);
            ctx.x[0] = prog; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnProgramInitialize"));
            ctx.x[0] = prog; ctx.x[1] = 2; ctx.x[2] = sd_arr; runtime.call(ctx, lookup("nvnProgramSetShaders"));

            ctx.x[0] = tex_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnTextureBuilderSetDevice"));
            ctx.x[0] = tex_bld; runtime.call(ctx, lookup("nvnTextureBuilderSetDefaults"));
            ctx.x[0] = tex_bld; ctx.x[1] = NVN_TEXTURE_TARGET_2D; runtime.call(ctx, lookup("nvnTextureBuilderSetTarget"));
            ctx.x[0] = tex_bld; ctx.x[1] = NVN_FORMAT_RGBA8; runtime.call(ctx, lookup("nvnTextureBuilderSetFormat"));
            ctx.x[0] = tex_bld; ctx.x[1] = 64; ctx.x[2] = 64; runtime.call(ctx, lookup("nvnTextureBuilderSetSize2D"));
            ctx.x[0] = tex_bld; ctx.x[1] = pool; ctx.x[2] = 0x200000; runtime.call(ctx, lookup("nvnTextureBuilderSetStorage"));
            ctx.x[0] = color_tex; ctx.x[1] = tex_bld; runtime.call(ctx, lookup("nvnTextureInitialize"));

            ctx.x[0] = tex_bld; runtime.call(ctx, lookup("nvnTextureBuilderSetDefaults"));
            ctx.x[0] = tex_bld; ctx.x[1] = NVN_TEXTURE_TARGET_2D; runtime.call(ctx, lookup("nvnTextureBuilderSetTarget"));
            ctx.x[0] = tex_bld; ctx.x[1] = NVN_FORMAT_DEPTH32F_STENCIL8; runtime.call(ctx, lookup("nvnTextureBuilderSetFormat"));
            ctx.x[0] = tex_bld; ctx.x[1] = 64; ctx.x[2] = 64; runtime.call(ctx, lookup("nvnTextureBuilderSetSize2D"));
            ctx.x[0] = tex_bld; ctx.x[1] = pool; ctx.x[2] = 0x300000; runtime.call(ctx, lookup("nvnTextureBuilderSetStorage"));
            ctx.x[0] = ds_tex; ctx.x[1] = tex_bld; runtime.call(ctx, lookup("nvnTextureInitialize"));

            const uint64_t win_texs = pool_mem + 0x3000;
            st<uint64_t>(win_texs, color_tex);
            ctx.x[0] = win_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnWindowBuilderSetDevice"));
            ctx.x[0] = win_bld; runtime.call(ctx, lookup("nvnWindowBuilderSetDefaults"));
            ctx.x[0] = win_bld; ctx.x[1] = 1; ctx.x[2] = win_texs; runtime.call(ctx, lookup("nvnWindowBuilderSetTextures"));
            ctx.x[0] = win; ctx.x[1] = win_bld; runtime.call(ctx, lookup("nvnWindowInitialize"));

            ctx.x[0] = queue_bld; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnQueueBuilderSetDevice"));
            ctx.x[0] = queue_bld; runtime.call(ctx, lookup("nvnQueueBuilderSetDefaults"));
            ctx.x[0] = queue; ctx.x[1] = queue_bld; runtime.call(ctx, lookup("nvnQueueInitialize"));
            ctx.x[0] = sync; ctx.x[1] = dev; runtime.call(ctx, lookup("nvnSyncInitialize"));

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
            const uint64_t rt_slot = pool_mem + 0x3200;
            st<uint64_t>(rt_slot, color_tex);
            const uint64_t handle_arr = pool_mem + 0x3300;
            const uint64_t clear_a = pool_mem + 0x3400;
            const uint64_t clear_b = pool_mem + 0x3420;
            const uint64_t clear_black = pool_mem + 0x3440;
            const uint64_t counter_addr = pool_mem + 0x3500;
            const uint64_t ubo_range_addr = pool_mem + 0x3600;
            st<float>(clear_a + 0, 0.2f); st<float>(clear_a + 4, 0.4f); st<float>(clear_a + 8, 0.6f); st<float>(clear_a + 12, 1.0f);
            st<float>(clear_b + 0, 1.0f); st<float>(clear_b + 4, 0.8f); st<float>(clear_b + 8, 1.0f); st<float>(clear_b + 12, 0.0f);
            st<float>(clear_black + 0, 0.0f); st<float>(clear_black + 4, 0.0f); st<float>(clear_black + 8, 0.0f); st<float>(clear_black + 12, 1.0f);

            auto begin_cmd = [&] {
                ctx.x[0] = cmd; ctx.x[1] = pool; ctx.x[2] = 0x40000; ctx.x[3] = 0x10000;
                runtime.call(ctx, lookup("nvnCommandBufferAddCommandMemory"));
                ctx.x[0] = cmd; ctx.x[1] = pool_mem + 0x50000; ctx.x[2] = 0x4000;
                runtime.call(ctx, lookup("nvnCommandBufferAddControlMemory"));
                ctx.x[0] = cmd; runtime.call(ctx, lookup("nvnCommandBufferBeginRecording"));
                ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = ds_tex; ctx.x[5] = 0;
                runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = 0; ctx.x[3] = 64; ctx.x[4] = 64;
                runtime.call(ctx, lookup("nvnCommandBufferSetViewport"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = 0; ctx.x[3] = 64; ctx.x[4] = 64;
                runtime.call(ctx, lookup("nvnCommandBufferSetScissor"));
            };
            auto submit_and_present = [&] {
                ctx.x[0] = cmd; runtime.call(ctx, lookup("nvnCommandBufferEndRecording"));
                st<uint64_t>(handle_arr, ctx.x[0]);
                ctx.x[0] = queue; ctx.x[1] = 1; ctx.x[2] = handle_arr;
                runtime.call(ctx, lookup("nvnQueueSubmitCommands"));
                ctx.x[0] = queue; ctx.x[1] = sync; ctx.x[2] = 0; ctx.x[3] = 0;
                runtime.call(ctx, lookup("nvnQueueFenceSync"));
                ctx.x[0] = sync; ctx.x[1] = UINT64_MAX;
                runtime.call(ctx, lookup("nvnSyncWait"));
                ctx.x[0] = queue; ctx.x[1] = win; ctx.x[2] = 0;
                runtime.call(ctx, lookup("nvnQueuePresentTexture"));
            };
            auto bind_tri = [&] {
                ctx.x[0] = cmd; ctx.x[1] = prog; ctx.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT;
                runtime.call(ctx, lookup("nvnCommandBufferBindProgram"));
                ctx.x[0] = cmd; ctx.x[1] = 2; ctx.x[2] = vattr;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexAttribState"));
                ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = vstream;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexStreamState"));
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = vbuf_addr; ctx.x[3] = sizeof TriangleVerts;
                runtime.call(ctx, lookup("nvnCommandBufferBindVertexBuffer"));
            };

            // 3a. Partial color clear mask (G channel only = 0x2) + deferred UBO bind replay.
            st<uint64_t>(ubo_range_addr + 0, 0); st<uint64_t>(ubo_range_addr + 8, 0);
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = NVN_SHADER_STAGE_FRAGMENT; ctx.x[2] = 0; ctx.x[3] = 1; ctx.x[4] = ubo_range_addr;
            runtime.call(ctx, lookup("nvnCommandBufferBindUniformBuffersDeferred"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_a; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_b; ctx.x[3] = 0x2; // G only!
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            // Mutate deferred NVNbufferRange AFTER recording, BEFORE submitting.
            ctx.x[0] = cmd; runtime.call(ctx, lookup("nvnCommandBufferEndRecording"));
            const uint64_t h_partial = ctx.x[0];
            st<uint64_t>(ubo_range_addr + 0, pool_mem + 0x4000); st<uint64_t>(ubo_range_addr + 8, 256);
            st<uint64_t>(handle_arr, h_partial);
            ctx.x[0] = queue; ctx.x[1] = 1; ctx.x[2] = handle_arr; runtime.call(ctx, lookup("nvnQueueSubmitCommands"));
            ctx.x[0] = queue; ctx.x[1] = sync; ctx.x[2] = 0; ctx.x[3] = 0; runtime.call(ctx, lookup("nvnQueueFenceSync"));
            ctx.x[0] = sync; ctx.x[1] = UINT64_MAX; runtime.call(ctx, lookup("nvnSyncWait"));
            ctx.x[0] = queue; ctx.x[1] = win; ctx.x[2] = 0; runtime.call(ctx, lookup("nvnQueuePresentTexture"));

            std::vector<uint8_t> px;
            uint32_t rw = 0, rh = 0;
            if (!engine.readback_last_frame(px, rw, rh) || rw != 64 || rh != 64)
                throw std::runtime_error("Missing partial-clear readback");
            const uint8_t *p0 = px.data() + (32 * 64 + 32) * 4;
            if (std::abs(int(p0[0]) - 51) > 2 || std::abs(int(p0[1]) - 204) > 2 ||
                std::abs(int(p0[2]) - 153) > 2 || p0[3] != 255) {
                throw std::runtime_error(
                    "Partial color clear mask failed: got (" + std::to_string(p0[0]) + "," +
                    std::to_string(p0[1]) + "," + std::to_string(p0[2]) + "," + std::to_string(p0[3]) + ")");
            }

            // 3b. Partial stencil clear mask (0xff -> clear low nibble 0x0f to 0 => expect 0xf0) + occlusion query.
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            // Full depth=1.0, stencil=0xff (mask 0xff)
            ctx.x[0] = cmd; ctx.v[0].d[0] = 1.0; ctx.x[1] = 1; ctx.x[2] = 0xff; ctx.x[3] = 0xff;
            runtime.call(ctx, lookup("nvnCommandBufferClearDepthStencil"));
            // Partial stencil clear: write 0x00 with mask 0x0f => leaves 0xf0
            ctx.x[0] = cmd; ctx.v[0].d[0] = 1.0; ctx.x[1] = 0; ctx.x[2] = 0x00; ctx.x[3] = 0x0f;
            runtime.call(ctx, lookup("nvnCommandBufferClearDepthStencil"));
            // Configure stencil test == 0xf0
            ctx.x[0] = ds_state; runtime.call(ctx, lookup("nvnDepthStencilStateSetDefaults"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetStencilTestEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = NVN_FACE_FRONT_AND_BACK; ctx.x[2] = NVN_STENCIL_FUNC_EQUAL;
            runtime.call(ctx, lookup("nvnDepthStencilStateSetStencilFunc"));
            ctx.x[0] = cmd; ctx.x[1] = ds_state; runtime.call(ctx, lookup("nvnCommandBufferBindDepthStencilState"));
            ctx.x[0] = cmd; ctx.x[1] = NVN_FACE_FRONT_AND_BACK; ctx.x[2] = 0xf0;
            runtime.call(ctx, lookup("nvnCommandBufferSetStencilRef"));
            ctx.x[0] = cmd; ctx.x[1] = NVN_FACE_FRONT_AND_BACK; ctx.x[2] = 0xff;
            runtime.call(ctx, lookup("nvnCommandBufferSetStencilValueMask"));
            bind_tri();
            // Wrap draw in SAMPLES_PASSED reset/report
            ctx.x[0] = cmd; ctx.x[1] = NVN_COUNTER_TYPE_SAMPLES_PASSED;
            runtime.call(ctx, lookup("nvnCommandBufferResetCounter"));
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            ctx.x[0] = cmd; ctx.x[1] = NVN_COUNTER_TYPE_SAMPLES_PASSED; ctx.x[2] = counter_addr;
            runtime.call(ctx, lookup("nvnCommandBufferReportCounter"));
            // Second span with zero draws -> reports 0 at counter_addr + 16
            ctx.x[0] = cmd; ctx.x[1] = NVN_COUNTER_TYPE_SAMPLES_PASSED;
            runtime.call(ctx, lookup("nvnCommandBufferResetCounter"));
            ctx.x[0] = cmd; ctx.x[1] = NVN_COUNTER_TYPE_SAMPLES_PASSED; ctx.x[2] = counter_addr + 16;
            runtime.call(ctx, lookup("nvnCommandBufferReportCounter"));
            submit_and_present();

            engine.readback_last_frame(px, rw, rh);
            p0 = px.data() + (32 * 64 + 32) * 4;
            if (p0[0] < 80 || p0[1] < 80)
                throw std::runtime_error("Partial stencil clear mask did not preserve upper nibble 0xf0");
            const uint64_t occ_samples = ld<uint64_t>(counter_addr);
            const uint64_t occ_zero = ld<uint64_t>(counter_addr + 16);
            if (occ_samples < 100 || occ_zero != 0)
                throw std::runtime_error("Occlusion SAMPLES_PASSED counter mismatch: samples=" +
                                         std::to_string(occ_samples) + " zero=" + std::to_string(occ_zero));

            // 3c. Conditional rendering: RENDER_IF_NOT_EQUAL (true) renders; RENDER_IF_EQUAL (false) skips;
            //     unknown counter in CPU_NO_ACCESS pool renders conservatively.
            auto test_cond = [&](uint32_t mode, uint64_t caddr, bool expect_drawn, const char *label) {
                begin_cmd();
                ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
                runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
                ctx.x[0] = ds_state; runtime.call(ctx, lookup("nvnDepthStencilStateSetDefaults"));
                ctx.x[0] = cmd; ctx.x[1] = ds_state; runtime.call(ctx, lookup("nvnCommandBufferBindDepthStencilState"));
                bind_tri();
                ctx.x[0] = cmd; ctx.x[1] = mode; ctx.x[2] = caddr;
                runtime.call(ctx, lookup("nvnCommandBufferSetRenderEnableConditional"));
                ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
                ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
                runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
                ctx.x[0] = cmd; ctx.x[1] = 1;
                runtime.call(ctx, lookup("nvnCommandBufferSetRenderEnable"));
                submit_and_present();
                engine.readback_last_frame(px, rw, rh);
                const uint8_t *c = px.data() + (32 * 64 + 32) * 4;
                const bool drawn = (c[0] > 80 && c[1] > 80);
                if (drawn != expect_drawn)
                    throw std::runtime_error(std::string("Conditional render mismatch for ") + label);
            };
            test_cond(NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_NOT_EQUAL, counter_addr, true, "not_equal(samples!=0)");
            test_cond(NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_EQUAL, counter_addr, false, "equal(samples==0)");
            test_cond(NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_NOT_EQUAL, dev_pool_mem + 0x100, true, "unknown_device_local");

            const auto reg_st = engine.stats();
            std::cout << "Rendering regression tests OK (partial color/stencil clears, occ=" << occ_samples
                      << ", cond render, deferred UBO, pipelines=" << reg_st.pipelines_compiled << ")\n";

            // 3d. Diagnostic matrix for EDS1/2/3 + GPL + depth_minus_one + cull + blend + depth-only->color
            //     + async_skip (640x360) + real swapchain blit shader pair.
            const uint64_t poly_state = obj + 0x7300;
            const uint64_t col_state = obj + 0x7400;
            const uint64_t blend_state = obj + 0x7500;
            const uint64_t chan_state = obj + 0x7600;
            auto check_px = [&](const char *label, bool expect_nonblack) {
                engine.readback_last_frame(px, rw, rh);
                const uint8_t *c = px.data() + ((rh / 2) * rw + (rw / 2)) * 4;
                const bool nonblack = (c[0] > 40 || c[1] > 40 || c[2] > 40);
                if (nonblack != expect_nonblack)
                    throw std::runtime_error(std::string("Diag mismatch for ") + label +
                                             " center=(" + std::to_string(c[0]) + "," + std::to_string(c[1]) + "," +
                                             std::to_string(c[2]) + "," + std::to_string(c[3]) + ")");
            };

            // Case 1: Color-only (has_depth=0), cull=NONE, depth_minus_one=1 (NVN_DEPTH_MODE_NEAR_IS_MINUS_W)
            ctx.x[0] = dev; ctx.x[1] = NVN_DEPTH_MODE_NEAR_IS_MINUS_W;
            runtime.call(ctx, lookup("nvnDeviceSetDepthMode"));
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = 0; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = poly_state; runtime.call(ctx, lookup("nvnPolygonStateSetDefaults"));
            ctx.x[0] = cmd; ctx.x[1] = poly_state; runtime.call(ctx, lookup("nvnCommandBufferBindPolygonState"));
            ctx.x[0] = col_state; runtime.call(ctx, lookup("nvnColorStateSetDefaults"));
            ctx.x[0] = cmd; ctx.x[1] = col_state; runtime.call(ctx, lookup("nvnCommandBufferBindColorState"));
            ctx.x[0] = chan_state; runtime.call(ctx, lookup("nvnChannelMaskStateSetDefaults"));
            ctx.x[0] = cmd; ctx.x[1] = chan_state; runtime.call(ctx, lookup("nvnCommandBufferBindChannelMaskState"));
            bind_tri();
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            submit_and_present();
            check_px("color_only_dm1_cullNONE", true);

            // Case 2: Color-only, cull=BACK, front=CCW (TriangleVerts is CCW in screen space? Let's test both!)
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = 0; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = poly_state; runtime.call(ctx, lookup("nvnPolygonStateSetDefaults"));
            ctx.x[0] = poly_state; ctx.x[1] = NVN_FACE_BACK; runtime.call(ctx, lookup("nvnPolygonStateSetCullFace"));
            ctx.x[0] = poly_state; ctx.x[1] = NVN_FRONT_FACE_CW; runtime.call(ctx, lookup("nvnPolygonStateSetFrontFace"));
            ctx.x[0] = cmd; ctx.x[1] = poly_state; runtime.call(ctx, lookup("nvnCommandBufferBindPolygonState"));
            bind_tri();
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            submit_and_present();
            check_px("color_only_dm1_cullBACK_CW", true);

            // Case 3: Blend enabled (SRC_ALPHA, ONE_MINUS_SRC_ALPHA, ADD)
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = 0; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = poly_state; runtime.call(ctx, lookup("nvnPolygonStateSetDefaults"));
            ctx.x[0] = cmd; ctx.x[1] = poly_state; runtime.call(ctx, lookup("nvnCommandBufferBindPolygonState"));
            ctx.x[0] = col_state; runtime.call(ctx, lookup("nvnColorStateSetDefaults"));
            ctx.x[0] = col_state; ctx.x[1] = 0; ctx.x[2] = 1; runtime.call(ctx, lookup("nvnColorStateSetBlendEnable"));
            ctx.x[0] = cmd; ctx.x[1] = col_state; runtime.call(ctx, lookup("nvnCommandBufferBindColorState"));
            ctx.x[0] = blend_state; runtime.call(ctx, lookup("nvnBlendStateSetDefaults"));
            ctx.x[0] = blend_state; ctx.x[1] = 0; runtime.call(ctx, lookup("nvnBlendStateSetBlendTarget"));
            ctx.x[0] = blend_state; ctx.x[1] = NVN_BLEND_FUNC_SRC_ALPHA; ctx.x[2] = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA;
            ctx.x[3] = NVN_BLEND_FUNC_SRC_ALPHA; ctx.x[4] = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA;
            runtime.call(ctx, lookup("nvnBlendStateSetBlendFunc"));
            ctx.x[0] = blend_state; ctx.x[1] = NVN_BLEND_EQUATION_ADD; ctx.x[2] = NVN_BLEND_EQUATION_ADD;
            runtime.call(ctx, lookup("nvnBlendStateSetBlendEquation"));
            ctx.x[0] = cmd; ctx.x[1] = blend_state; runtime.call(ctx, lookup("nvnCommandBufferBindBlendState"));
            bind_tri();
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            submit_and_present();
            check_px("color_only_blend_en", true);

            // Case 4: Depth-only pass (nc=0, has_depth=1) followed by color pass (nc=1, has_depth=1, dt=1, df=LEQUAL)
            const float one_f = 1.0f;
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = 0; ctx.x[3] = 0; ctx.x[4] = ds_tex; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; std::memcpy(&ctx.v[0], &one_f, 4); ctx.x[1] = 1; ctx.x[2] = 0; ctx.x[3] = 0xff;
            runtime.call(ctx, lookup("nvnCommandBufferClearDepthStencil"));
            ctx.x[0] = ds_state; runtime.call(ctx, lookup("nvnDepthStencilStateSetDefaults"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthTestEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthWriteEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = NVN_DEPTH_FUNC_LEQUAL; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthFunc"));
            ctx.x[0] = cmd; ctx.x[1] = ds_state; runtime.call(ctx, lookup("nvnCommandBufferBindDepthStencilState"));
            bind_tri();
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            // Now switch to color+depth pass
            ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = ds_tex; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = col_state; runtime.call(ctx, lookup("nvnColorStateSetDefaults"));
            ctx.x[0] = cmd; ctx.x[1] = col_state; runtime.call(ctx, lookup("nvnCommandBufferBindColorState"));
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            submit_and_present();
            check_px("depth_only_then_color_depth_lequal", true);

            // Case 4b: Single color+depth pass (no depth-only pass), dt=1, dw=1, df=LEQUAL, depth cleared to 1.0
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = ds_tex; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = cmd; std::memcpy(&ctx.v[0], &one_f, 4); ctx.x[1] = 1; ctx.x[2] = 0; ctx.x[3] = 0xff;
            runtime.call(ctx, lookup("nvnCommandBufferClearDepthStencil"));
            ctx.x[0] = ds_state; runtime.call(ctx, lookup("nvnDepthStencilStateSetDefaults"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthTestEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthWriteEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = NVN_DEPTH_FUNC_LEQUAL; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthFunc"));
            ctx.x[0] = cmd; ctx.x[1] = ds_state; runtime.call(ctx, lookup("nvnCommandBufferBindDepthStencilState"));
            bind_tri();
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            submit_and_present();
            check_px("single_color_depth_lequal_dm1", true);

            // Case 4c: Same as 4b, but df=ALWAYS (still dt=1)
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = ds_tex; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = cmd; std::memcpy(&ctx.v[0], &one_f, 4); ctx.x[1] = 1; ctx.x[2] = 0; ctx.x[3] = 0xff;
            runtime.call(ctx, lookup("nvnCommandBufferClearDepthStencil"));
            ctx.x[0] = ds_state; runtime.call(ctx, lookup("nvnDepthStencilStateSetDefaults"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthTestEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthWriteEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = NVN_DEPTH_FUNC_ALWAYS; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthFunc"));
            ctx.x[0] = cmd; ctx.x[1] = ds_state; runtime.call(ctx, lookup("nvnCommandBufferBindDepthStencilState"));
            bind_tri();
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            submit_and_present();
            check_px("single_color_depth_always_dm1", true);

            // Case 4d: Same as 4b, but NVN_DEPTH_MODE_NEAR_IS_ZERO (dm1=0)
            ctx.x[0] = dev; ctx.x[1] = NVN_DEPTH_MODE_NEAR_IS_ZERO;
            runtime.call(ctx, lookup("nvnDeviceSetDepthMode"));
            begin_cmd();
            ctx.x[0] = cmd; ctx.x[1] = 1; ctx.x[2] = rt_slot; ctx.x[3] = 0; ctx.x[4] = ds_tex; ctx.x[5] = 0;
            runtime.call(ctx, lookup("nvnCommandBufferSetRenderTargets"));
            ctx.x[0] = cmd; ctx.x[1] = 0; ctx.x[2] = clear_black; ctx.x[3] = 0xf;
            runtime.call(ctx, lookup("nvnCommandBufferClearColor"));
            ctx.x[0] = cmd; std::memcpy(&ctx.v[0], &one_f, 4); ctx.x[1] = 1; ctx.x[2] = 0; ctx.x[3] = 0xff;
            runtime.call(ctx, lookup("nvnCommandBufferClearDepthStencil"));
            ctx.x[0] = ds_state; runtime.call(ctx, lookup("nvnDepthStencilStateSetDefaults"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthTestEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = 1; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthWriteEnable"));
            ctx.x[0] = ds_state; ctx.x[1] = NVN_DEPTH_FUNC_LEQUAL; runtime.call(ctx, lookup("nvnDepthStencilStateSetDepthFunc"));
            ctx.x[0] = cmd; ctx.x[1] = ds_state; runtime.call(ctx, lookup("nvnCommandBufferBindDepthStencilState"));
            bind_tri();
            ctx.x[0] = cmd; ctx.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; ctx.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
            ctx.x[3] = 3; ctx.x[4] = ibuf_addr;
            runtime.call(ctx, lookup("nvnCommandBufferDrawElements"));
            submit_and_present();
            check_px("single_color_depth_lequal_dm0", true);
        }

        // Case 5: Async skip session with 640x360 target (can_skip_async = true after 2 presents)
        {
            auto to_hex = [](const std::array<uint8_t, 8> &k) {
                pc_aot::NvnShaderStageInfo s{}; s.key = k; return s.hex_key();
            };
            std::vector<uint8_t> px;
            uint32_t rw = 0, rh = 0;
                pc_aot::GuestArena a2(1ull << 39);
                pc_aot::HorizonBoot h2{a2};
                nvk::EngineConfig c2{};
                c2.async_pipelines = true;
                c2.target_fps = 0;
                nvk::VulkanNvnEngine e2(h2, c2);
                h2.gpu_backend = &e2;
                pc_aot::GuestRuntime rt2(a2.bytes(), pc_aot::HorizonBoot::service);
                pc_aot::install_nvn_entry_points(rt2);
                Ctx x2{}; x2.rt = &h2;
                pc_aot::initialize_main_thread(a2, x2);
                x2.x[1] = 0x1000000; rt2.syscall(x2, 0x01);
                const uint64_t hp2 = x2.x[1];
                const uint64_t nb2 = pc_aot::BootStackBase + 0x2000;
                auto lk2 = [&](std::string_view fn) -> uint64_t {
                    auto dst = a2.writable(nb2, fn.size() + 1);
                    std::memcpy(dst.data(), fn.data(), fn.size()); dst.back() = 0;
                    Ctx q{}; q.rt = &h2; q.x[0] = nb2; pc_aot::nvn_bootstrap(&q); return q.x[0];
                };
                auto st2 = [&](uint64_t a, auto v) { std::memcpy(a2.writable(a, sizeof v).data(), &v, sizeof v); };
                const uint64_t o2 = hp2 + 0x10000;
                const uint64_t d2 = o2, db2 = o2 + 0x3000, pb2 = o2 + 0x3100, p2 = o2 + 0x3200;
                const uint64_t qb2 = o2 + 0x3400, q2 = o2 + 0x3500, s2 = o2 + 0x6000, pr2 = o2 + 0x6100;
                const uint64_t cb2 = o2 + 0x6500, tb2 = o2 + 0x6800, t2 = o2 + 0x6a00, wb2 = o2 + 0x6d00, w2 = o2 + 0x6e00;
                const uint64_t va2 = o2 + 0x7000, vs2 = o2 + 0x7100, pm2 = hp2 + 0x100000;
                x2.x[0] = db2; rt2.call(x2, lk2("nvnDeviceBuilderSetDefaults"));
                x2.x[0] = d2; x2.x[1] = db2; rt2.call(x2, lk2("nvnDeviceInitialize"));
                x2.x[0] = d2; x2.x[1] = NVN_DEPTH_MODE_NEAR_IS_MINUS_W; rt2.call(x2, lk2("nvnDeviceSetDepthMode"));
                std::memcpy(a2.writable(pm2 + 0x1000, sizeof TriangleVerts).data(), TriangleVerts, sizeof TriangleVerts);
                std::memcpy(a2.writable(pm2 + 0x2000, sizeof TriangleIndices).data(), TriangleIndices, sizeof TriangleIndices);
                st2(pm2 + 0x10000, 0x98761234u); st2(pm2 + 0x10020, 0x880u); st2(pm2 + 0x10704, 0x100u);
                st2(pm2 + 0x12000, 0x12345678u); st2(pm2 + 0x12030, (1u << 10) | 1u);
                st2(pm2 + 0x14000, 0x98761234u); st2(pm2 + 0x14020, 0x880u); st2(pm2 + 0x14704, 0x100u);
                st2(pm2 + 0x16000, 0x12345678u); st2(pm2 + 0x16030, (5u << 10) | 1u);
                std::array<uint8_t, 8> vk2{}, fk2{};
                pc_aot::nvn_compute_shader_key(a2.readable_prefix(pm2 + 0x10000, 0x880), a2.readable_prefix(pm2 + 0x12000, 0x100), vk2);
                pc_aot::nvn_compute_shader_key(a2.readable_prefix(pm2 + 0x14000, 0x880), a2.readable_prefix(pm2 + 0x16000, 0x100), fk2);
                e2.register_shader_spirv(to_hex(vk2), VK_SHADER_STAGE_VERTEX_BIT, vs_words);
                e2.register_shader_spirv(to_hex(fk2), VK_SHADER_STAGE_FRAGMENT_BIT, fs_words);
                x2.x[0] = pb2; x2.x[1] = d2; rt2.call(x2, lk2("nvnMemoryPoolBuilderSetDevice"));
                x2.x[0] = pb2; rt2.call(x2, lk2("nvnMemoryPoolBuilderSetDefaults"));
                x2.x[0] = pb2; x2.x[1] = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED; rt2.call(x2, lk2("nvnMemoryPoolBuilderSetFlags"));
                x2.x[0] = pb2; x2.x[1] = pm2; x2.x[2] = 0x600000; rt2.call(x2, lk2("nvnMemoryPoolBuilderSetStorage"));
                x2.x[0] = p2; x2.x[1] = pb2; rt2.call(x2, lk2("nvnMemoryPoolInitialize"));
                st2(pm2 + 0x18000, pm2 + 0x12000); st2(pm2 + 0x18008, pm2 + 0x10000);
                st2(pm2 + 0x18010, pm2 + 0x16000); st2(pm2 + 0x18018, pm2 + 0x14000);
                x2.x[0] = pr2; x2.x[1] = d2; rt2.call(x2, lk2("nvnProgramInitialize"));
                x2.x[0] = pr2; x2.x[1] = 2; x2.x[2] = pm2 + 0x18000; rt2.call(x2, lk2("nvnProgramSetShaders"));
                x2.x[0] = tb2; x2.x[1] = d2; rt2.call(x2, lk2("nvnTextureBuilderSetDevice"));
                x2.x[0] = tb2; rt2.call(x2, lk2("nvnTextureBuilderSetDefaults"));
                x2.x[0] = tb2; x2.x[1] = NVN_TEXTURE_TARGET_2D; rt2.call(x2, lk2("nvnTextureBuilderSetTarget"));
                x2.x[0] = tb2; x2.x[1] = NVN_FORMAT_RGBA8; rt2.call(x2, lk2("nvnTextureBuilderSetFormat"));
                x2.x[0] = tb2; x2.x[1] = 640; x2.x[2] = 360; rt2.call(x2, lk2("nvnTextureBuilderSetSize2D"));
                x2.x[0] = tb2; x2.x[1] = p2; x2.x[2] = 0x200000; rt2.call(x2, lk2("nvnTextureBuilderSetStorage"));
                x2.x[0] = t2; x2.x[1] = tb2; rt2.call(x2, lk2("nvnTextureInitialize"));
                st2(pm2 + 0x3000, t2); st2(pm2 + 0x3200, t2);
                x2.x[0] = wb2; x2.x[1] = d2; rt2.call(x2, lk2("nvnWindowBuilderSetDevice"));
                x2.x[0] = wb2; rt2.call(x2, lk2("nvnWindowBuilderSetDefaults"));
                x2.x[0] = wb2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3000; rt2.call(x2, lk2("nvnWindowBuilderSetTextures"));
                x2.x[0] = w2; x2.x[1] = wb2; rt2.call(x2, lk2("nvnWindowInitialize"));
                x2.x[0] = qb2; x2.x[1] = d2; rt2.call(x2, lk2("nvnQueueBuilderSetDevice"));
                x2.x[0] = qb2; rt2.call(x2, lk2("nvnQueueBuilderSetDefaults"));
                x2.x[0] = q2; x2.x[1] = qb2; rt2.call(x2, lk2("nvnQueueInitialize"));
                x2.x[0] = s2; x2.x[1] = d2; rt2.call(x2, lk2("nvnSyncInitialize"));
                x2.x[0] = va2; rt2.call(x2, lk2("nvnVertexAttribStateSetDefaults"));
                x2.x[0] = va2; x2.x[1] = NVN_FORMAT_RG32F; x2.x[2] = offsetof(Vertex, pos); rt2.call(x2, lk2("nvnVertexAttribStateSetFormat"));
                x2.x[0] = va2; x2.x[1] = 0; rt2.call(x2, lk2("nvnVertexAttribStateSetStreamIndex"));
                x2.x[0] = va2 + 4; rt2.call(x2, lk2("nvnVertexAttribStateSetDefaults"));
                x2.x[0] = va2 + 4; x2.x[1] = NVN_FORMAT_RGBA32F; x2.x[2] = offsetof(Vertex, col); rt2.call(x2, lk2("nvnVertexAttribStateSetFormat"));
                x2.x[0] = va2 + 4; x2.x[1] = 0; rt2.call(x2, lk2("nvnVertexAttribStateSetStreamIndex"));
                x2.x[0] = vs2; rt2.call(x2, lk2("nvnVertexStreamStateSetDefaults"));
                x2.x[0] = vs2; x2.x[1] = sizeof(Vertex); rt2.call(x2, lk2("nvnVertexStreamStateSetStride"));
                x2.x[0] = cb2; x2.x[1] = d2; rt2.call(x2, lk2("nvnCommandBufferInitialize"));
                st2(pm2 + 0x3440, 0.0f); st2(pm2 + 0x3444, 0.0f); st2(pm2 + 0x3448, 0.0f); st2(pm2 + 0x344c, 1.0f);
                for (int fr = 0; fr < 8; ++fr) {
                    x2.x[0] = cb2; x2.x[1] = p2; x2.x[2] = 0x40000; x2.x[3] = 0x10000; rt2.call(x2, lk2("nvnCommandBufferAddCommandMemory"));
                    x2.x[0] = cb2; x2.x[1] = pm2 + 0x50000; x2.x[2] = 0x4000; rt2.call(x2, lk2("nvnCommandBufferAddControlMemory"));
                    x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferBeginRecording"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3200; x2.x[3] = 0; x2.x[4] = 0; x2.x[5] = 0; rt2.call(x2, lk2("nvnCommandBufferSetRenderTargets"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetViewport"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetScissor"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x3440; x2.x[3] = 0xf; rt2.call(x2, lk2("nvnCommandBufferClearColor"));
                    if (fr >= 2) {
                        x2.x[0] = cb2; x2.x[1] = pr2; x2.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT; rt2.call(x2, lk2("nvnCommandBufferBindProgram"));
                        x2.x[0] = cb2; x2.x[1] = 2; x2.x[2] = va2; rt2.call(x2, lk2("nvnCommandBufferBindVertexAttribState"));
                        x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = vs2; rt2.call(x2, lk2("nvnCommandBufferBindVertexStreamState"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x1000; x2.x[3] = sizeof TriangleVerts; rt2.call(x2, lk2("nvnCommandBufferBindVertexBuffer"));
                        x2.x[0] = cb2; x2.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; x2.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
                        x2.x[3] = 3; x2.x[4] = pm2 + 0x2000; rt2.call(x2, lk2("nvnCommandBufferDrawElements"));
                    }
                    x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferEndRecording"));
                    st2(pm2 + 0x3300, x2.x[0]);
                    x2.x[0] = q2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3300; rt2.call(x2, lk2("nvnQueueSubmitCommands"));
                    x2.x[0] = q2; x2.x[1] = s2; x2.x[2] = 0; x2.x[3] = 0; rt2.call(x2, lk2("nvnQueueFenceSync"));
                    x2.x[0] = s2; x2.x[1] = UINT64_MAX; rt2.call(x2, lk2("nvnSyncWait"));
                    x2.x[0] = q2; x2.x[1] = w2; x2.x[2] = 0; rt2.call(x2, lk2("nvnQueuePresentTexture"));
                    if (fr < 7) std::this_thread::sleep_for(std::chrono::milliseconds(15));
                }
                e2.readback_last_frame(px, rw, rh);
                const uint8_t *c = px.data() + ((rh / 2) * rw + (rw / 2)) * 4;
                std::cout << "  [diag] async_640x360_fr7 center=(" << int(c[0]) << "," << int(c[1]) << ","
                          << int(c[2]) << "," << int(c[3]) << ")\n";
                if (c[0] < 40 && c[1] < 40 && c[2] < 40)
                    throw std::runtime_error("Diag mismatch for async_640x360_fr7");

                // Case 6: Test REAL Splatoon 3 swapchain blit shaders (48c18ae612b2a45b VS + dd3d1e0ebf732428 FS)
                const std::filesystem::path spv_dir =
                    "C:/Users/lizzy/Inkypaint/the game files/0100C2500FC20000-work/pc-spv-light";
                if (std::filesystem::exists(spv_dir / "48c18ae612b2a45b.spv") &&
                    std::filesystem::exists(spv_dir / "dd3d1e0ebf732428.spv")) {
                    auto read_txt = [](const std::filesystem::path &p) {
                        std::ifstream f(p, std::ios::binary);
                        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                    };
                    auto s3_vs = load_spv((spv_dir / "48c18ae612b2a45b.spv").string().c_str());
                    auto s3_fs = load_spv((spv_dir / "dd3d1e0ebf732428.spv").string().c_str());
                    auto s3_vs_res = read_txt(spv_dir / "48c18ae612b2a45b.res.json");
                    auto s3_fs_res = read_txt(spv_dir / "dd3d1e0ebf732428.res.json");
                    st2(pm2 + 0x20000, 0x98761234u); st2(pm2 + 0x20020, 0x880u); st2(pm2 + 0x20704, 0x100u);
                    st2(pm2 + 0x22000, 0x12345678u); st2(pm2 + 0x22030, (1u << 10) | 2u);
                    st2(pm2 + 0x24000, 0x98761234u); st2(pm2 + 0x24020, 0x880u); st2(pm2 + 0x24704, 0x100u);
                    st2(pm2 + 0x26000, 0x12345678u); st2(pm2 + 0x26030, (5u << 10) | 2u);
                    std::array<uint8_t, 8> svk{}, sfk{};
                    pc_aot::nvn_compute_shader_key(a2.readable_prefix(pm2 + 0x20000, 0x880), a2.readable_prefix(pm2 + 0x22000, 0x100), svk);
                    pc_aot::nvn_compute_shader_key(a2.readable_prefix(pm2 + 0x24000, 0x880), a2.readable_prefix(pm2 + 0x26000, 0x100), sfk);
                    if (!e2.register_shader_spirv(to_hex(svk), VK_SHADER_STAGE_VERTEX_BIT, s3_vs, s3_vs_res) ||
                        !e2.register_shader_spirv(to_hex(sfk), VK_SHADER_STAGE_FRAGMENT_BIT, s3_fs, s3_fs_res))
                        throw std::runtime_error("Failed to register real S3 blit shaders");

                    // Create a solid green 64x64 RGBA8 source texture + texture pool + sampler pool
                    const uint64_t src_tex = o2 + 0x7200, tp = o2 + 0x7400, sp = o2 + 0x7600, sb = o2 + 0x7800, pr3 = o2 + 0x7a00;
                    const uint64_t poly2 = o2 + 0x7c00;
                    const uint64_t src_mem_off = 0x300000;
                    {
                        auto dst = a2.writable(pm2 + src_mem_off, 64 * 64 * 4);
                        for (size_t i = 0; i < 64 * 64; ++i) {
                            dst[i * 4 + 0] = 30; dst[i * 4 + 1] = 240; dst[i * 4 + 2] = 60; dst[i * 4 + 3] = 255;
                        }
                    }
                    x2.x[0] = tb2; x2.x[1] = d2; rt2.call(x2, lk2("nvnTextureBuilderSetDevice"));
                    x2.x[0] = tb2; rt2.call(x2, lk2("nvnTextureBuilderSetDefaults"));
                    x2.x[0] = tb2; x2.x[1] = NVN_TEXTURE_TARGET_2D; rt2.call(x2, lk2("nvnTextureBuilderSetTarget"));
                    x2.x[0] = tb2; x2.x[1] = NVN_FORMAT_RGBA8; rt2.call(x2, lk2("nvnTextureBuilderSetFormat"));
                    x2.x[0] = tb2; x2.x[1] = 64; x2.x[2] = 64; rt2.call(x2, lk2("nvnTextureBuilderSetSize2D"));
                    x2.x[0] = tb2; x2.x[1] = NVN_TEXTURE_FLAGS_LINEAR; rt2.call(x2, lk2("nvnTextureBuilderSetFlags"));
                    x2.x[0] = tb2; x2.x[1] = 64 * 4; rt2.call(x2, lk2("nvnTextureBuilderSetStride"));
                    x2.x[0] = tb2; x2.x[1] = p2; x2.x[2] = src_mem_off; rt2.call(x2, lk2("nvnTextureBuilderSetStorage"));
                    x2.x[0] = src_tex; x2.x[1] = tb2; rt2.call(x2, lk2("nvnTextureInitialize"));

                    x2.x[0] = tp; x2.x[1] = p2; x2.x[2] = 0x380000; x2.x[3] = 64; rt2.call(x2, lk2("nvnTexturePoolInitialize"));
                    x2.x[0] = tp; x2.x[1] = 1; x2.x[2] = src_tex; x2.x[3] = 0; rt2.call(x2, lk2("nvnTexturePoolRegisterTexture"));
                    x2.x[0] = sp; x2.x[1] = p2; x2.x[2] = 0x390000; x2.x[3] = 64; rt2.call(x2, lk2("nvnSamplerPoolInitialize"));
                    x2.x[0] = sb; x2.x[1] = d2; rt2.call(x2, lk2("nvnSamplerBuilderSetDevice"));
                    x2.x[0] = sb; rt2.call(x2, lk2("nvnSamplerBuilderSetDefaults"));
                    x2.x[0] = sp; x2.x[1] = 1; x2.x[2] = sb; rt2.call(x2, lk2("nvnSamplerPoolRegisterSamplerBuilder"));
                    x2.x[0] = d2; x2.x[1] = 1; x2.x[2] = 1; rt2.call(x2, lk2("nvnDeviceGetTextureHandle"));
                    const uint64_t th = x2.x[0];

                    // Program with real S3 blit shaders
                    st2(pm2 + 0x28000, pm2 + 0x22000); st2(pm2 + 0x28008, pm2 + 0x20000);
                    st2(pm2 + 0x28010, pm2 + 0x26000); st2(pm2 + 0x28018, pm2 + 0x24000);
                    x2.x[0] = pr3; x2.x[1] = d2; rt2.call(x2, lk2("nvnProgramInitialize"));
                    x2.x[0] = pr3; x2.x[1] = 2; x2.x[2] = pm2 + 0x28000; rt2.call(x2, lk2("nvnProgramSetShaders"));

                    // Full-screen quad vertices (CCW in NVN clip space +Y up) — test z = -0.5f under depth_minus_one=1!
                    const float qv[6 * 4] = {
                        -1.f, -1.f, -0.5f, 1.f,  1.f, -1.f, -0.5f, 1.f,  1.f,  1.f, -0.5f, 1.f,
                        -1.f, -1.f, -0.5f, 1.f,  1.f,  1.f, -0.5f, 1.f, -1.f,  1.f, -0.5f, 1.f,
                    };
                    std::memcpy(a2.writable(pm2 + 0x29000, sizeof qv).data(), qv, sizeof qv);
                    // vp_c3: row 0 = unused, rows 1..4 = identity 4x4 (row1=x, row2=y, row3=z, row4=w)
                    float vc3[20]{};
                    vc3[4 + 0] = 1.f; vc3[8 + 1] = 1.f; vc3[12 + 2] = 1.f; vc3[16 + 3] = 1.f;
                    std::memcpy(a2.writable(pm2 + 0x2a000, sizeof vc3).data(), vc3, sizeof vc3);
                    const float translations[] = {4.f, 0.f};
                    const uint64_t update_data = pm2 + 0x2a100;
                    std::memcpy(a2.writable(update_data, sizeof translations).data(),
                                translations, sizeof translations);

                    const uint64_t va3 = o2 + 0x7d00, vs3 = o2 + 0x7e00;
                    x2.x[0] = va3; rt2.call(x2, lk2("nvnVertexAttribStateSetDefaults"));
                    x2.x[0] = va3; x2.x[1] = NVN_FORMAT_RGBA32F; x2.x[2] = 0; rt2.call(x2, lk2("nvnVertexAttribStateSetFormat"));
                    x2.x[0] = va3; x2.x[1] = 0; rt2.call(x2, lk2("nvnVertexAttribStateSetStreamIndex"));
                    x2.x[0] = vs3; rt2.call(x2, lk2("nvnVertexStreamStateSetDefaults"));
                    x2.x[0] = vs3; x2.x[1] = 16; rt2.call(x2, lk2("nvnVertexStreamStateSetStride"));

                    for (int fr = 0; fr < 5; ++fr) {
                        x2.x[0] = cb2; x2.x[1] = p2; x2.x[2] = 0x40000; x2.x[3] = 0x10000; rt2.call(x2, lk2("nvnCommandBufferAddCommandMemory"));
                        x2.x[0] = cb2; x2.x[1] = pm2 + 0x50000; x2.x[2] = 0x4000; rt2.call(x2, lk2("nvnCommandBufferAddControlMemory"));
                        x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferBeginRecording"));
                        x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3200; x2.x[3] = 0; x2.x[4] = 0; x2.x[5] = 0; rt2.call(x2, lk2("nvnCommandBufferSetRenderTargets"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetViewport"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetScissor"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x3440; x2.x[3] = 0xf; rt2.call(x2, lk2("nvnCommandBufferClearColor"));
                        x2.x[0] = cb2; x2.x[1] = tp; rt2.call(x2, lk2("nvnCommandBufferSetTexturePool"));
                        x2.x[0] = cb2; x2.x[1] = sp; rt2.call(x2, lk2("nvnCommandBufferSetSamplerPool"));
                        x2.x[0] = poly2; rt2.call(x2, lk2("nvnPolygonStateSetDefaults"));
                        x2.x[0] = poly2; x2.x[1] = NVN_FACE_BACK; rt2.call(x2, lk2("nvnPolygonStateSetCullFace"));
                        x2.x[0] = poly2; x2.x[1] = NVN_FRONT_FACE_CCW; rt2.call(x2, lk2("nvnPolygonStateSetFrontFace"));
                        x2.x[0] = cb2; x2.x[1] = poly2; rt2.call(x2, lk2("nvnCommandBufferBindPolygonState"));
                        x2.x[0] = cb2; x2.x[1] = pr3; x2.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT; rt2.call(x2, lk2("nvnCommandBufferBindProgram"));
                        x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_VERTEX; x2.x[2] = 0; x2.x[3] = pm2 + 0x2a000; x2.x[4] = 256; rt2.call(x2, lk2("nvnCommandBufferBindUniformBuffer"));
                        x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_FRAGMENT; x2.x[2] = 0; x2.x[3] = th; rt2.call(x2, lk2("nvnCommandBufferBindTexture"));
                        x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = va3; rt2.call(x2, lk2("nvnCommandBufferBindVertexAttribState"));
                        x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = vs3; rt2.call(x2, lk2("nvnCommandBufferBindVertexStreamState"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x29000; x2.x[3] = sizeof qv; rt2.call(x2, lk2("nvnCommandBufferBindVertexBuffer"));
                        x2.x[0] = cb2; x2.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; x2.x[2] = 0; x2.x[3] = 6; rt2.call(x2, lk2("nvnCommandBufferDrawArrays"));
                        if (fr == 4) {
                            // The earlier draw must see the original transform. The overlapping
                            // updates must write the translated value and then restore it in order.
                            for (size_t i = 0; i < std::size(translations); ++i) {
                                x2.x[0] = cb2; x2.x[1] = pm2 + 0x2a000; x2.x[2] = 256;
                                x2.x[3] = 7 * sizeof(float); x2.x[4] = sizeof(float);
                                x2.x[5] = update_data + i * sizeof(float);
                                rt2.call(x2, lk2("nvnCommandBufferUpdateUniformBuffer"));
                            }
                        }
                        x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferEndRecording"));
                        st2(pm2 + 0x3300, x2.x[0]);
                        x2.x[0] = q2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3300; rt2.call(x2, lk2("nvnQueueSubmitCommands"));
                        x2.x[0] = q2; x2.x[1] = s2; x2.x[2] = 0; x2.x[3] = 0; rt2.call(x2, lk2("nvnQueueFenceSync"));
                        x2.x[0] = s2; x2.x[1] = UINT64_MAX; rt2.call(x2, lk2("nvnSyncWait"));
                        x2.x[0] = q2; x2.x[1] = w2; x2.x[2] = 0; rt2.call(x2, lk2("nvnQueuePresentTexture"));
                        std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    }
                    e2.readback_last_frame(px, rw, rh);
                    const uint8_t *sc = px.data() + ((rh / 2) * rw + (rw / 2)) * 4;
                    if (sc[1] < 200)
                        throw std::runtime_error("A later uniform update changed an earlier draw");
                    std::cout << "  [diag] real_S3_blit(cull=BACK,CCW,real_cache) center=(" << int(sc[0]) << "," << int(sc[1]) << ","
                              << int(sc[2]) << "," << int(sc[3]) << ")\n";
                    // Also test TRIANGLE_STRIP with EDS1 dynamic topology on same pipeline!
                    const float qstrip[4 * 4] = {
                        -1.f, -1.f, 0.f, 1.f,  1.f, -1.f, 0.f, 1.f,
                        -1.f,  1.f, 0.f, 1.f,  1.f,  1.f, 0.f, 1.f,
                    };
                    std::memcpy(a2.writable(pm2 + 0x29000, sizeof qstrip).data(), qstrip, sizeof qstrip);
                    x2.x[0] = cb2; x2.x[1] = p2; x2.x[2] = 0x40000; x2.x[3] = 0x10000; rt2.call(x2, lk2("nvnCommandBufferAddCommandMemory"));
                    x2.x[0] = cb2; x2.x[1] = pm2 + 0x50000; x2.x[2] = 0x4000; rt2.call(x2, lk2("nvnCommandBufferAddControlMemory"));
                    x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferBeginRecording"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3200; x2.x[3] = 0; x2.x[4] = 0; x2.x[5] = 0; rt2.call(x2, lk2("nvnCommandBufferSetRenderTargets"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetViewport"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetScissor"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x3440; x2.x[3] = 0xf; rt2.call(x2, lk2("nvnCommandBufferClearColor"));
                    x2.x[0] = cb2; x2.x[1] = tp; rt2.call(x2, lk2("nvnCommandBufferSetTexturePool"));
                    x2.x[0] = cb2; x2.x[1] = sp; rt2.call(x2, lk2("nvnCommandBufferSetSamplerPool"));
                    x2.x[0] = cb2; x2.x[1] = poly2; rt2.call(x2, lk2("nvnCommandBufferBindPolygonState"));
                    x2.x[0] = cb2; x2.x[1] = pr3; x2.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT; rt2.call(x2, lk2("nvnCommandBufferBindProgram"));
                    x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_VERTEX; x2.x[2] = 0; x2.x[3] = pm2 + 0x2a000; x2.x[4] = 256; rt2.call(x2, lk2("nvnCommandBufferBindUniformBuffer"));
                    x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_FRAGMENT; x2.x[2] = 0; x2.x[3] = th; rt2.call(x2, lk2("nvnCommandBufferBindTexture"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = va3; rt2.call(x2, lk2("nvnCommandBufferBindVertexAttribState"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = vs3; rt2.call(x2, lk2("nvnCommandBufferBindVertexStreamState"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x29000; x2.x[3] = sizeof qstrip; rt2.call(x2, lk2("nvnCommandBufferBindVertexBuffer"));
                    x2.x[0] = cb2; x2.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP; x2.x[2] = 0; x2.x[3] = 4; rt2.call(x2, lk2("nvnCommandBufferDrawArrays"));
                    x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferEndRecording"));
                    st2(pm2 + 0x3300, x2.x[0]);
                    x2.x[0] = q2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3300; rt2.call(x2, lk2("nvnQueueSubmitCommands"));
                    x2.x[0] = q2; x2.x[1] = s2; x2.x[2] = 0; x2.x[3] = 0; rt2.call(x2, lk2("nvnQueueFenceSync"));
                    x2.x[0] = s2; x2.x[1] = UINT64_MAX; rt2.call(x2, lk2("nvnSyncWait"));
                    x2.x[0] = q2; x2.x[1] = w2; x2.x[2] = 0; rt2.call(x2, lk2("nvnQueuePresentTexture"));
                    e2.readback_last_frame(px, rw, rh);
                    const uint8_t *ss = px.data() + ((rh / 2) * rw + (rw / 2)) * 4;
                    std::cout << "  [diag] real_S3_blit(TRIANGLE_STRIP) center=(" << int(ss[0]) << "," << int(ss[1]) << ","
                              << int(ss[2]) << "," << int(ss[3]) << ")\n";
                    if (sc[1] < 150 || ss[1] < 150)
                        throw std::runtime_error("Diag mismatch for real_S3_blit");

                    // Case 7: TWO DIFFERENT GPL pipelines bound in the SAME render pass (tests whether
                    // Intel Arc GPL+EDS3 clobbers dynamic state across vkCmdBindPipeline when dyn_valid_=true!)
                    x2.x[0] = cb2; x2.x[1] = p2; x2.x[2] = 0x40000; x2.x[3] = 0x10000; rt2.call(x2, lk2("nvnCommandBufferAddCommandMemory"));
                    x2.x[0] = cb2; x2.x[1] = pm2 + 0x50000; x2.x[2] = 0x4000; rt2.call(x2, lk2("nvnCommandBufferAddControlMemory"));
                    x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferBeginRecording"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3200; x2.x[3] = 0; x2.x[4] = 0; x2.x[5] = 0; rt2.call(x2, lk2("nvnCommandBufferSetRenderTargets"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetViewport"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetScissor"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x3440; x2.x[3] = 0xf; rt2.call(x2, lk2("nvnCommandBufferClearColor"));
                    x2.x[0] = cb2; x2.x[1] = tp; rt2.call(x2, lk2("nvnCommandBufferSetTexturePool"));
                    x2.x[0] = cb2; x2.x[1] = sp; rt2.call(x2, lk2("nvnCommandBufferSetSamplerPool"));
                    // Draw 1: Pipe A (pr2 = probe triangle, cull=NONE)
                    x2.x[0] = poly2; rt2.call(x2, lk2("nvnPolygonStateSetDefaults"));
                    x2.x[0] = cb2; x2.x[1] = poly2; rt2.call(x2, lk2("nvnCommandBufferBindPolygonState"));
                    x2.x[0] = cb2; x2.x[1] = pr2; x2.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT; rt2.call(x2, lk2("nvnCommandBufferBindProgram"));
                    x2.x[0] = cb2; x2.x[1] = 2; x2.x[2] = va2; rt2.call(x2, lk2("nvnCommandBufferBindVertexAttribState"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = vs2; rt2.call(x2, lk2("nvnCommandBufferBindVertexStreamState"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x1000; x2.x[3] = sizeof TriangleVerts; rt2.call(x2, lk2("nvnCommandBufferBindVertexBuffer"));
                    x2.x[0] = cb2; x2.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; x2.x[2] = NVN_INDEX_TYPE_UNSIGNED_SHORT;
                    x2.x[3] = 3; x2.x[4] = pm2 + 0x2000; rt2.call(x2, lk2("nvnCommandBufferDrawElements"));
                    // Draw 2: Pipe B (pr3 = real S3 blit, SAME render pass, SAME colorWriteMask/blend/cull!)
                    x2.x[0] = cb2; x2.x[1] = pr3; x2.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT; rt2.call(x2, lk2("nvnCommandBufferBindProgram"));
                    x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_VERTEX; x2.x[2] = 0; x2.x[3] = pm2 + 0x2a000; x2.x[4] = 256; rt2.call(x2, lk2("nvnCommandBufferBindUniformBuffer"));
                    x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_FRAGMENT; x2.x[2] = 0; x2.x[3] = th; rt2.call(x2, lk2("nvnCommandBufferBindTexture"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = va3; rt2.call(x2, lk2("nvnCommandBufferBindVertexAttribState"));
                    x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = vs3; rt2.call(x2, lk2("nvnCommandBufferBindVertexStreamState"));
                    x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x29000; x2.x[3] = sizeof qstrip; rt2.call(x2, lk2("nvnCommandBufferBindVertexBuffer"));
                    x2.x[0] = cb2; x2.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP; x2.x[2] = 0; x2.x[3] = 4; rt2.call(x2, lk2("nvnCommandBufferDrawArrays"));
                    x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferEndRecording"));
                    st2(pm2 + 0x3300, x2.x[0]);
                    x2.x[0] = q2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3300; rt2.call(x2, lk2("nvnQueueSubmitCommands"));
                    x2.x[0] = q2; x2.x[1] = s2; x2.x[2] = 0; x2.x[3] = 0; rt2.call(x2, lk2("nvnQueueFenceSync"));
                    x2.x[0] = s2; x2.x[1] = UINT64_MAX; rt2.call(x2, lk2("nvnSyncWait"));
                    x2.x[0] = q2; x2.x[1] = w2; x2.x[2] = 0; rt2.call(x2, lk2("nvnQueuePresentTexture"));
                    e2.readback_last_frame(px, rw, rh);
                    const uint8_t *s7 = px.data() + ((rh / 2) * rw + (rw / 2)) * 4;
                    std::cout << "  [diag] two_gpl_pipes_same_rp center=(" << int(s7[0]) << "," << int(s7[1]) << ","
                              << int(s7[2]) << "," << int(s7[3]) << ")\n";
                    if (s7[1] < 150)
                        throw std::runtime_error("Diag mismatch for two_gpl_pipes_same_rp");

                    // Case 8: Exhaustive functional audit of EVERY active EDS1/EDS2/EDS3 dynamic state on real GPU
                    // to guarantee none of them are silently ignored by the driver (like DepthClipNegativeOneToOne was).
                    const uint64_t col2 = o2 + 0x7f00, bl2 = o2 + 0x7f20, ch2 = o2 + 0x7f40;
                    // Fill source texture with (40, 240, 80, 128) (alpha = 0.5) for blend & write-mask verification
                    {
                        auto dst = a2.writable(pm2 + src_mem_off, 64 * 64 * 4);
                        for (size_t i = 0; i < 64 * 64; ++i) {
                            dst[i * 4 + 0] = 40; dst[i * 4 + 1] = 240; dst[i * 4 + 2] = 80; dst[i * 4 + 3] = 128;
                        }
                    }
                    auto draw_quad_state = [&](float z_val, uint32_t cull_f, uint32_t depth_clamp, uint32_t rast_disc,
                                               uint32_t blend_en, uint32_t logic_op, uint32_t ch_mask) -> std::array<uint8_t, 4> {
                        const float qz[6 * 4] = {
                            -1.f, -1.f, z_val, 1.f,  1.f, -1.f, z_val, 1.f,  1.f,  1.f, z_val, 1.f,
                            -1.f, -1.f, z_val, 1.f,  1.f,  1.f, z_val, 1.f, -1.f,  1.f, z_val, 1.f,
                        };
                        std::memcpy(a2.writable(pm2 + 0x29000, sizeof qz).data(), qz, sizeof qz);
                        x2.x[0] = cb2; x2.x[1] = p2; x2.x[2] = 0x40000; x2.x[3] = 0x10000; rt2.call(x2, lk2("nvnCommandBufferAddCommandMemory"));
                        x2.x[0] = cb2; x2.x[1] = pm2 + 0x50000; x2.x[2] = 0x4000; rt2.call(x2, lk2("nvnCommandBufferAddControlMemory"));
                        x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferBeginRecording"));
                        x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3200; x2.x[3] = 0; x2.x[4] = 0; x2.x[5] = 0; rt2.call(x2, lk2("nvnCommandBufferSetRenderTargets"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetViewport"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = 0; x2.x[3] = 640; x2.x[4] = 360; rt2.call(x2, lk2("nvnCommandBufferSetScissor"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x3440; x2.x[3] = 0xf; rt2.call(x2, lk2("nvnCommandBufferClearColor"));
                        x2.x[0] = cb2; x2.x[1] = tp; rt2.call(x2, lk2("nvnCommandBufferSetTexturePool"));
                        x2.x[0] = cb2; x2.x[1] = sp; rt2.call(x2, lk2("nvnCommandBufferSetSamplerPool"));
                        x2.x[0] = poly2; rt2.call(x2, lk2("nvnPolygonStateSetDefaults"));
                        x2.x[0] = poly2; x2.x[1] = cull_f; rt2.call(x2, lk2("nvnPolygonStateSetCullFace"));
                        x2.x[0] = poly2; x2.x[1] = NVN_FRONT_FACE_CCW; rt2.call(x2, lk2("nvnPolygonStateSetFrontFace"));
                        x2.x[0] = cb2; x2.x[1] = poly2; rt2.call(x2, lk2("nvnCommandBufferBindPolygonState"));
                        x2.x[0] = cb2; x2.x[1] = depth_clamp; rt2.call(x2, lk2("nvnCommandBufferSetDepthClamp"));
                        x2.x[0] = cb2; x2.x[1] = rast_disc; rt2.call(x2, lk2("nvnCommandBufferSetRasterizerDiscard"));
                        x2.x[0] = col2; rt2.call(x2, lk2("nvnColorStateSetDefaults"));
                        x2.x[0] = col2; x2.x[1] = 0; x2.x[2] = blend_en; rt2.call(x2, lk2("nvnColorStateSetBlendEnable"));
                        x2.x[0] = col2; x2.x[1] = logic_op; rt2.call(x2, lk2("nvnColorStateSetLogicOp"));
                        x2.x[0] = cb2; x2.x[1] = col2; rt2.call(x2, lk2("nvnCommandBufferBindColorState"));
                        x2.x[0] = bl2; rt2.call(x2, lk2("nvnBlendStateSetDefaults"));
                        x2.x[0] = bl2; x2.x[1] = 0; rt2.call(x2, lk2("nvnBlendStateSetBlendTarget"));
                        x2.x[0] = bl2; x2.x[1] = NVN_BLEND_FUNC_SRC_ALPHA; x2.x[2] = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA;
                        x2.x[3] = NVN_BLEND_FUNC_ONE; x2.x[4] = NVN_BLEND_FUNC_ZERO; rt2.call(x2, lk2("nvnBlendStateSetBlendFunc"));
                        x2.x[0] = bl2; x2.x[1] = NVN_BLEND_EQUATION_ADD; x2.x[2] = NVN_BLEND_EQUATION_ADD; rt2.call(x2, lk2("nvnBlendStateSetBlendEquation"));
                        x2.x[0] = cb2; x2.x[1] = bl2; rt2.call(x2, lk2("nvnCommandBufferBindBlendState"));
                        x2.x[0] = ch2; rt2.call(x2, lk2("nvnChannelMaskStateSetDefaults"));
                        x2.x[0] = ch2; x2.x[1] = 0; x2.x[2] = (ch_mask & 1); x2.x[3] = (ch_mask >> 1) & 1;
                        x2.x[4] = (ch_mask >> 2) & 1; x2.x[5] = (ch_mask >> 3) & 1; rt2.call(x2, lk2("nvnChannelMaskStateSetChannelMask"));
                        x2.x[0] = cb2; x2.x[1] = ch2; rt2.call(x2, lk2("nvnCommandBufferBindChannelMaskState"));
                        x2.x[0] = cb2; x2.x[1] = pr3; x2.x[2] = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT; rt2.call(x2, lk2("nvnCommandBufferBindProgram"));
                        x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_VERTEX; x2.x[2] = 0; x2.x[3] = pm2 + 0x2a000; x2.x[4] = 256; rt2.call(x2, lk2("nvnCommandBufferBindUniformBuffer"));
                        x2.x[0] = cb2; x2.x[1] = NVN_SHADER_STAGE_FRAGMENT; x2.x[2] = 0; x2.x[3] = th; rt2.call(x2, lk2("nvnCommandBufferBindTexture"));
                        x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = va3; rt2.call(x2, lk2("nvnCommandBufferBindVertexAttribState"));
                        x2.x[0] = cb2; x2.x[1] = 1; x2.x[2] = vs3; rt2.call(x2, lk2("nvnCommandBufferBindVertexStreamState"));
                        x2.x[0] = cb2; x2.x[1] = 0; x2.x[2] = pm2 + 0x29000; x2.x[3] = sizeof qz; rt2.call(x2, lk2("nvnCommandBufferBindVertexBuffer"));
                        x2.x[0] = cb2; x2.x[1] = NVN_DRAW_PRIMITIVE_TRIANGLES; x2.x[2] = 0; x2.x[3] = 6; rt2.call(x2, lk2("nvnCommandBufferDrawArrays"));
                        x2.x[0] = cb2; rt2.call(x2, lk2("nvnCommandBufferEndRecording"));
                        st2(pm2 + 0x3300, x2.x[0]);
                        x2.x[0] = q2; x2.x[1] = 1; x2.x[2] = pm2 + 0x3300; rt2.call(x2, lk2("nvnQueueSubmitCommands"));
                        x2.x[0] = q2; x2.x[1] = s2; x2.x[2] = 0; x2.x[3] = 0; rt2.call(x2, lk2("nvnQueueFenceSync"));
                        x2.x[0] = s2; x2.x[1] = UINT64_MAX; rt2.call(x2, lk2("nvnSyncWait"));
                        x2.x[0] = q2; x2.x[1] = w2; x2.x[2] = 0; rt2.call(x2, lk2("nvnQueuePresentTexture"));
                        e2.readback_last_frame(px, rw, rh);
                        const uint8_t *p = px.data() + ((rh / 2) * rw + (rw / 2)) * 4;
                        return {p[0], p[1], p[2], p[3]};
                    };
                    const auto p_cull_front = draw_quad_state(-0.5f, NVN_FACE_FRONT, 0, 0, 0, NVN_LOGIC_OP_COPY, 0xf);
                    const auto p_rast_disc  = draw_quad_state(-0.5f, NVN_FACE_BACK,  0, 1, 0, NVN_LOGIC_OP_COPY, 0xf);
                    const auto p_logic_clr  = draw_quad_state(-0.5f, NVN_FACE_BACK,  0, 0, 0, NVN_LOGIC_OP_CLEAR, 0xf);
                    const auto p_noclamp    = draw_quad_state(-1.5f, NVN_FACE_BACK,  0, 0, 0, NVN_LOGIC_OP_COPY, 0xf);
                    const auto p_clamp      = draw_quad_state(-1.5f, NVN_FACE_BACK,  1, 0, 0, NVN_LOGIC_OP_COPY, 0xf);
                    const auto p_blend      = draw_quad_state(-0.5f, NVN_FACE_BACK,  0, 0, 1, NVN_LOGIC_OP_COPY, 0xf);
                    const auto p_gmask      = draw_quad_state(-0.5f, NVN_FACE_BACK,  0, 0, 0, NVN_LOGIC_OP_COPY, 0x2);
                    const auto p_restore    = draw_quad_state(-0.5f, NVN_FACE_BACK,  0, 0, 0, NVN_LOGIC_OP_COPY, 0xf);
                    auto fmt_rgba = [](std::array<uint8_t, 4> a) {
                        return "(" + std::to_string(a[0]) + "," + std::to_string(a[1]) + "," + std::to_string(a[2]) + "," + std::to_string(a[3]) + ")";
                    };
                    std::cout << "  [eds-audit] cullFront=" << fmt_rgba(p_cull_front)
                              << " rastDisc=" << fmt_rgba(p_rast_disc)
                              << " logicClr=" << fmt_rgba(p_logic_clr)
                              << " z-1.5/noClamp=" << fmt_rgba(p_noclamp)
                              << " z-1.5/clamp=" << fmt_rgba(p_clamp)
                              << " blend0.5=" << fmt_rgba(p_blend)
                              << " gMask=" << fmt_rgba(p_gmask)
                              << " restore=" << fmt_rgba(p_restore) << "\n";
                    if (p_cull_front[1] != 0) throw std::runtime_error("EDS1 cullFront broken: " + fmt_rgba(p_cull_front));
                    if (p_rast_disc[1] != 0) throw std::runtime_error("EDS2 rasterizerDiscard broken: " + fmt_rgba(p_rast_disc));
                    if (p_logic_clr[1] != 0) throw std::runtime_error("EDS2/3 logicOpClear broken: " + fmt_rgba(p_logic_clr));
                    if (p_noclamp[1] != 0) throw std::runtime_error("EDS3 depthClip(z=-1.5,clamp=0) broken: " + fmt_rgba(p_noclamp));
                    if (p_clamp[1] < 200) throw std::runtime_error("EDS3 depthClamp(z=-1.5,clamp=1) broken: " + fmt_rgba(p_clamp));
                    if (p_blend[1] < 95 || p_blend[1] > 145) throw std::runtime_error("EDS3 blend(alpha=0.5) broken: " + fmt_rgba(p_blend));
                    if (p_gmask[0] != 0 || p_gmask[1] < 200 || p_gmask[2] != 0) throw std::runtime_error("EDS3 colorWriteMask(0x2) broken: " + fmt_rgba(p_gmask));
                    if (p_restore[0] < 30 || p_restore[1] < 200 || p_restore[2] < 60) throw std::runtime_error("EDS3 restore broken: " + fmt_rgba(p_restore));
                }
        }
        return 0;
    } catch (const std::exception &err) {
        std::cerr << err.what() << '\n';
        return 1;
    }
}
