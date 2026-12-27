// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include "plugin_host.h"

#include "aspect_viewport.h"
#include "astc.h"
#include "dmsh_abi.h"
#include "kbm_input.h"
#include "sdl3_gamepad.h"
#include "stick_calibration.h"
#include "ui_icons.h"
#include "game_status.h"
#include "nvn.h"
#include "nvn_program.h"
extern "C" {
#include "nvn_deswizzle.h"
}

#ifdef INKYPAINT_PC_WINDOW
#ifndef INKYPAINT_PC_MAC_WINDOW
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#endif
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#if defined(__clang__) || defined(__GNUC__)
#include <cpuid.h>
#endif
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef INKYPAINT_PC_WINDOW
#include <objbase.h>
#include <wincodec.h>
#endif
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW) && defined(INKYPAINT_HAS_LIBJPEG)
#include <cstdio>
#include <jpeglib.h>
#endif
#endif

namespace nvk {
namespace {

constexpr VkBufferUsageFlags PoolBufferUsage =
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
    VK_BUFFER_USAGE_TRANSFER_DST_BIT;

void vk_check(VkResult res, const char *what, bool *device_lost = nullptr) {
    if (res == VK_ERROR_DEVICE_LOST && device_lost) *device_lost = true;
    if (res != VK_SUCCESS)
        throw std::runtime_error(std::string(what) + " failed (VkResult " + std::to_string(res) + ")");
}

VkShaderStageFlagBits nvn_stage_to_vk(uint32_t s) {
    switch (s) {
    case NVN_SHADER_STAGE_VERTEX: return VK_SHADER_STAGE_VERTEX_BIT;
    case NVN_SHADER_STAGE_FRAGMENT: return VK_SHADER_STAGE_FRAGMENT_BIT;
    case NVN_SHADER_STAGE_GEOMETRY: return VK_SHADER_STAGE_GEOMETRY_BIT;
    case NVN_SHADER_STAGE_TESS_CONTROL: return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    case NVN_SHADER_STAGE_TESS_EVALUATION: return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
    case NVN_SHADER_STAGE_COMPUTE: return VK_SHADER_STAGE_COMPUTE_BIT;
    default: return VK_SHADER_STAGE_VERTEX_BIT;
    }
}

uint32_t vk_stage_to_nvn(VkShaderStageFlags flags) {
    if (flags & VK_SHADER_STAGE_COMPUTE_BIT) return NVN_SHADER_STAGE_COMPUTE;
    if (flags & VK_SHADER_STAGE_FRAGMENT_BIT) return NVN_SHADER_STAGE_FRAGMENT;
    if (flags & VK_SHADER_STAGE_GEOMETRY_BIT) return NVN_SHADER_STAGE_GEOMETRY;
    if (flags & VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT) return NVN_SHADER_STAGE_TESS_CONTROL;
    if (flags & VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) return NVN_SHADER_STAGE_TESS_EVALUATION;
    return NVN_SHADER_STAGE_VERTEX;
}

inline uint64_t mix64(uint64_t h, uint64_t v) noexcept {
    h ^= v;
    h *= 1099511628211ull;
    return h;
}

struct ClearPushConstants {
    float rgba[4];
    float depth;
};

std::vector<uint32_t> build_clear_vs_spirv() {
    // Compiled from GLSL 450 with glslangValidator (minimal gl_PerVertex without Clip/CullDistance):
    //   out gl_PerVertex { vec4 gl_Position; };
    //   layout(push_constant) uniform PC { vec4 color; float depth; } pc;
    //   void main() { gl_Position = vec4(float((gl_VertexIndex & 1) << 2) - 1.0,
    //                                    float((gl_VertexIndex & 2) << 1) - 1.0, pc.depth, 1.0); }
    return {
        0x07230203u, 0x00010000u, 0x0008000bu, 0x0000002au, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
        0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
        0x0007000fu, 0x00000000u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000bu, 0x0000001du, 0x00030003u,
        0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00030005u, 0x00000008u,
        0x00000078u, 0x00060005u, 0x0000000bu, 0x565f6c67u, 0x65747265u, 0x646e4978u, 0x00007865u, 0x00030005u,
        0x00000014u, 0x00000079u, 0x00060005u, 0x0000001bu, 0x505f6c67u, 0x65567265u, 0x78657472u, 0x00000000u,
        0x00060006u, 0x0000001bu, 0x00000000u, 0x505f6c67u, 0x7469736fu, 0x006e6f69u, 0x00030005u, 0x0000001du,
        0x00000000u, 0x00030005u, 0x00000021u, 0x00004350u, 0x00050006u, 0x00000021u, 0x00000000u, 0x6f6c6f63u,
        0x00000072u, 0x00050006u, 0x00000021u, 0x00000001u, 0x74706564u, 0x00000068u, 0x00030005u, 0x00000023u,
        0x00006370u, 0x00040047u, 0x0000000bu, 0x0000000bu, 0x0000002au, 0x00030047u, 0x0000001bu, 0x00000002u,
        0x00050048u, 0x0000001bu, 0x00000000u, 0x0000000bu, 0x00000000u, 0x00030047u, 0x00000021u, 0x00000002u,
        0x00050048u, 0x00000021u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x00000021u, 0x00000001u,
        0x00000023u, 0x00000010u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
        0x00000006u, 0x00000020u, 0x00040020u, 0x00000007u, 0x00000007u, 0x00000006u, 0x00040015u, 0x00000009u,
        0x00000020u, 0x00000001u, 0x00040020u, 0x0000000au, 0x00000001u, 0x00000009u, 0x0004003bu, 0x0000000au,
        0x0000000bu, 0x00000001u, 0x0004002bu, 0x00000009u, 0x0000000du, 0x00000001u, 0x0004002bu, 0x00000009u,
        0x0000000fu, 0x00000002u, 0x0004002bu, 0x00000006u, 0x00000012u, 0x3f800000u, 0x00040017u, 0x0000001au,
        0x00000006u, 0x00000004u, 0x0003001eu, 0x0000001bu, 0x0000001au, 0x00040020u, 0x0000001cu, 0x00000003u,
        0x0000001bu, 0x0004003bu, 0x0000001cu, 0x0000001du, 0x00000003u, 0x0004002bu, 0x00000009u, 0x0000001eu,
        0x00000000u, 0x0004001eu, 0x00000021u, 0x0000001au, 0x00000006u, 0x00040020u, 0x00000022u, 0x00000009u,
        0x00000021u, 0x0004003bu, 0x00000022u, 0x00000023u, 0x00000009u, 0x00040020u, 0x00000024u, 0x00000009u,
        0x00000006u, 0x00040020u, 0x00000028u, 0x00000003u, 0x0000001au, 0x00050036u, 0x00000002u, 0x00000004u,
        0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000007u, 0x00000008u, 0x00000007u,
        0x0004003bu, 0x00000007u, 0x00000014u, 0x00000007u, 0x0004003du, 0x00000009u, 0x0000000cu, 0x0000000bu,
        0x000500c7u, 0x00000009u, 0x0000000eu, 0x0000000cu, 0x0000000du, 0x000500c4u, 0x00000009u, 0x00000010u,
        0x0000000eu, 0x0000000fu, 0x0004006fu, 0x00000006u, 0x00000011u, 0x00000010u, 0x00050083u, 0x00000006u,
        0x00000013u, 0x00000011u, 0x00000012u, 0x0003003eu, 0x00000008u, 0x00000013u, 0x0004003du, 0x00000009u,
        0x00000015u, 0x0000000bu, 0x000500c7u, 0x00000009u, 0x00000016u, 0x00000015u, 0x0000000fu, 0x000500c4u,
        0x00000009u, 0x00000017u, 0x00000016u, 0x0000000du, 0x0004006fu, 0x00000006u, 0x00000018u, 0x00000017u,
        0x00050083u, 0x00000006u, 0x00000019u, 0x00000018u, 0x00000012u, 0x0003003eu, 0x00000014u, 0x00000019u,
        0x0004003du, 0x00000006u, 0x0000001fu, 0x00000008u, 0x0004003du, 0x00000006u, 0x00000020u, 0x00000014u,
        0x00050041u, 0x00000024u, 0x00000025u, 0x00000023u, 0x0000000du, 0x0004003du, 0x00000006u, 0x00000026u,
        0x00000025u, 0x00070050u, 0x0000001au, 0x00000027u, 0x0000001fu, 0x00000020u, 0x00000026u, 0x00000012u,
        0x00050041u, 0x00000028u, 0x00000029u, 0x0000001du, 0x0000001eu, 0x0003003eu, 0x00000029u, 0x00000027u,
        0x000100fdu, 0x00010038u,
    };
}

std::vector<uint32_t> build_clear_fs_spirv(uint32_t location) {
    return {
        0x07230203u, 0x00010000u, 0x0008000bu, 0x00000012u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
        0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
        0x0006000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x00030010u, 0x00000004u,
        0x00000007u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u,
        0x00050005u, 0x00000009u, 0x4374756fu, 0x726f6c6fu, 0x00000000u, 0x00030005u, 0x0000000au, 0x00004350u,
        0x00050006u, 0x0000000au, 0x00000000u, 0x6f6c6f63u, 0x00000072u, 0x00050006u, 0x0000000au, 0x00000001u,
        0x74706564u, 0x00000068u, 0x00030005u, 0x0000000cu, 0x00006370u, 0x00040047u, 0x00000009u, 0x0000001eu,
        location,    0x00030047u, 0x0000000au, 0x00000002u, 0x00050048u, 0x0000000au, 0x00000000u, 0x00000023u,
        0x00000000u, 0x00050048u, 0x0000000au, 0x00000001u, 0x00000023u, 0x00000010u, 0x00020013u, 0x00000002u,
        0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u,
        0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003bu, 0x00000008u,
        0x00000009u, 0x00000003u, 0x0004001eu, 0x0000000au, 0x00000007u, 0x00000006u, 0x00040020u, 0x0000000bu,
        0x00000009u, 0x0000000au, 0x0004003bu, 0x0000000bu, 0x0000000cu, 0x00000009u, 0x00040015u, 0x0000000du,
        0x00000020u, 0x00000001u, 0x0004002bu, 0x0000000du, 0x0000000eu, 0x00000000u, 0x00040020u, 0x0000000fu,
        0x00000009u, 0x00000007u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u,
        0x00000005u, 0x00050041u, 0x0000000fu, 0x00000010u, 0x0000000cu, 0x0000000eu, 0x0004003du, 0x00000007u,
        0x00000011u, 0x00000010u, 0x0003003eu, 0x00000009u, 0x00000011u, 0x000100fdu, 0x00010038u,
    };
}

constexpr uint16_t kIdentitySwizzle = 2u | (3u << 3) | (4u << 6) | (5u << 9);

uint32_t integer_color_output(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        return 1;
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32A32_SINT:
    case VK_FORMAT_A2B10G10R10_SINT_PACK32:
        return 2;
    default:
        return 0;
    }
}

VkComponentSwizzle nvn_swizzle_to_vk(uint8_t s) {
    switch (s & 7u) {
    case 0: return VK_COMPONENT_SWIZZLE_ZERO;
    case 1: return VK_COMPONENT_SWIZZLE_ONE;
    case 2: return VK_COMPONENT_SWIZZLE_R;
    case 3: return VK_COMPONENT_SWIZZLE_G;
    case 4: return VK_COMPONENT_SWIZZLE_B;
    case 5: return VK_COMPONENT_SWIZZLE_A;
    default: return VK_COMPONENT_SWIZZLE_IDENTITY;
    }
}

VkComponentMapping make_component_mapping(uint16_t packed_swz, bool noalpha) {
    const uint16_t swz = packed_swz & 0xfffu;
    if (swz == kIdentitySwizzle && !noalpha) return {};
    VkComponentMapping m{};
    m.r = nvn_swizzle_to_vk(static_cast<uint8_t>((swz >> 0) & 7u));
    m.g = nvn_swizzle_to_vk(static_cast<uint8_t>((swz >> 3) & 7u));
    m.b = nvn_swizzle_to_vk(static_cast<uint8_t>((swz >> 6) & 7u));
    m.a = nvn_swizzle_to_vk(static_cast<uint8_t>((swz >> 9) & 7u));
    if (noalpha) {
        if (m.r == VK_COMPONENT_SWIZZLE_A) m.r = VK_COMPONENT_SWIZZLE_ONE;
        if (m.g == VK_COMPONENT_SWIZZLE_A) m.g = VK_COMPONENT_SWIZZLE_ONE;
        if (m.b == VK_COMPONENT_SWIZZLE_A) m.b = VK_COMPONENT_SWIZZLE_ONE;
        if (m.a == VK_COMPONENT_SWIZZLE_A || m.a == VK_COMPONENT_SWIZZLE_IDENTITY) m.a = VK_COMPONENT_SWIZZLE_ONE;
    }
    return m;
}

VkImageType nvn_target_to_image_type(uint32_t target) {
    switch (target) {
    case NVN_TEXTURE_TARGET_1D:
    case NVN_TEXTURE_TARGET_1D_ARRAY: return VK_IMAGE_TYPE_1D;
    case NVN_TEXTURE_TARGET_3D: return VK_IMAGE_TYPE_3D;
    default: return VK_IMAGE_TYPE_2D;
    }
}

VkImageViewType nvn_target_to_view_type(uint32_t target) {
    switch (target) {
    case NVN_TEXTURE_TARGET_1D: return VK_IMAGE_VIEW_TYPE_1D;
    case NVN_TEXTURE_TARGET_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    case NVN_TEXTURE_TARGET_2D_ARRAY:
    case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case NVN_TEXTURE_TARGET_CUBEMAP: return VK_IMAGE_VIEW_TYPE_CUBE;
    case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

} // namespace

namespace {
// Opt-in draw-recording phase timer (DM_PC_REC_PROF=1): its destructor adds the elapsed
// milliseconds of one phase to the engine's accumulator, and it costs nothing when off.
struct RecPhase {
    using Clock = std::chrono::steady_clock;
    bool on = false;
    Clock::time_point t0{};
    double *acc = nullptr;
    RecPhase(bool enabled, double *dst) : on(enabled), acc(dst) {
        if (on) t0 = Clock::now();
    }
    void stop() {
        if (on && acc) {
            *acc += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            acc = nullptr;
        }
    }
    ~RecPhase() { stop(); }
};
const char *rec_op_name(uint32_t op) {
    switch (op) {
    case OP_DRAW: return "draw";
    case OP_DRAW_IDX: return "draw_idx";
    case OP_MULTI_DRAW: return "multi_draw";
    case OP_DRAW_TEX: return "draw_tex";
    case OP_BIND_TEX: return "tex";
    case OP_BIND_TEX1: return "tex1";
    case OP_BIND_SAMP: return "samp";
    case OP_BIND_UBO: return "ubo";
    case OP_BIND_UBO_SMALL: return "ubo_small";
    case OP_BIND_SSBO: return "ssbo";
    case OP_BIND_IMG: return "img";
    case OP_BIND_STATE: return "state";
    case OP_BIND_VATTR: return "vattr";
    case OP_BIND_VSTREAM: return "vstream";
    case OP_BIND_VBUF: return "vbuf";
    case OP_BIND_VBUF1: return "vbuf1";
    case OP_BIND_PROGRAM: return "program";
    case OP_BARRIER: return "barrier";
    case OP_SET_RT: return "set_rt";
    case OP_UPDATE_UB: return "update_ub";
    case OP_SET_TEX_POOL: return "tex_pool";
    case OP_SET_SAMP_POOL: return "samp_pool";
    case OP_VIEWPORTS: return "viewport";
    case OP_SCISSOR: return "scissor";
    case OP_STENCIL: return "stencil";
    case OP_POLY_OFFSET: return "poly_offset";
    case OP_DISPATCH: return "dispatch";
    case OP_COPY_B2T: return "b2t";
    case OP_COPY_T2B: return "t2b";
    case OP_COPY_T2T: return "t2t";
    case OP_COPY_B2B: return "b2b";
    case OP_CLEAR_COLOR: return "clear_color";
    case OP_CLEAR_DS: return "clear_ds";
    case OP_CLEAR_TEX: return "clear_tex";
    case OP_CLEAR_BUF: return "clear_buf";
    case OP_REPORT_COUNTER: return "report";
    case OP_RESET_COUNTER: return "reset";
    case OP_RENDER_COND: return "render_cond";
    case OP_PRIM_RESTART: return "prim_restart";
    case OP_DEPTH_RANGE: return "depth_range";
    default: return "other";
    }
}
} // namespace

VulkanNvnEngine::VulkanNvnEngine(pc_aot::HorizonBoot &horizon, EngineConfig config)
    : horizon_(horizon), config_(std::move(config)) {
    if (const char *sub = std::getenv("DM_PC_SUB_RT_TEX"); sub && *sub)
        rt_sub_addr = std::strtoull(sub, nullptr, 0);
    pc_nvn_pipeline_defaults(&pipeline_state_);
    const char *skip_env = std::getenv("DM_PC_SKIP_MISSING_SHADERS");
    if (skip_env && *skip_env)
        skip_missing_shaders_ = std::strcmp(skip_env, "0") != 0;
    else
        skip_missing_shaders_ = !config_.shader_dir.empty();
    if (const char *dp = std::getenv("DM_PC_DUMP_FRAME"); dp && *dp)
        dump_frame_path_ = dp;
    if (const char *df = std::getenv("DM_PC_DUMP_FRAMES"); df && *df) {
        const char *p = df;
        while (*p) {
            char *end = nullptr;
            unsigned long long v = std::strtoull(p, &end, 10);
            if (end == p) { ++p; continue; }
            if (v) dump_frames_.push_back(v);
            p = end;
            while (*p == ',' || *p == ' ') ++p;
        }
    } else {
        dump_frames_ = {2000, 2300, 2600, 2900};
    }
    if (const char *pd = std::getenv("DM_PC_PASSDUMP"); pd && *pd)
        passdump_frame_ = std::strtoull(pd, nullptr, 10);
    if (const char *pd = std::getenv("DM_PC_PASSDUMP_SUBMIT"); pd && *pd)
        passdump_submit_ = std::strtoull(pd, nullptr, 10);
    if (const char *rp = std::getenv("DM_PC_REC_PROF"); rp && *rp) {
        rec_prof_on_ = std::strcmp(rp, "0") != 0;
        rec_prof_stride_ = std::strcmp(rp, "1") == 0 ? 1u : rec_prof_stride_;
    }
    const char *ds = std::getenv("DM_PC_DRAW_SUMMARY");
    draw_summary_ = ds && *ds && std::strcmp(ds, "0") != 0;
    const char *tm = std::getenv("DM_PC_TEXMISS_LOG");
    tex_miss_log_ = tm && *tm && std::strcmp(tm, "0") != 0;
    if (const char *sf = std::getenv("DM_PC_STOP_FRAME"); sf && *sf)
        stop_frame_ = std::strtoull(sf, nullptr, 10);
    if (const char *sc = std::getenv("DM_PC_INPUT_SCRIPT"); sc && *sc) {
        // Format: start-end:hex_buttons[:lx:ly:rx:ry],...
        std::string_view sv(sc);
        while (!sv.empty()) {
            const size_t comma = sv.find(',');
            std::string_view item = comma == std::string_view::npos ? sv : sv.substr(0, comma);
            sv = comma == std::string_view::npos ? std::string_view{} : sv.substr(comma + 1);
            ScriptInput si{};
            unsigned long long s_start = 0, s_end = 0, s_buttons = 0;
            if (std::sscanf(std::string(item).c_str(), "%llu-%llu:%llx:%d:%d:%d:%d",
                            &s_start, &s_end, &s_buttons, &si.lx, &si.ly, &si.rx, &si.ry) >= 3) {
                si.start = static_cast<uint64_t>(s_start);
                si.end = static_cast<uint64_t>(s_end);
                si.buttons = static_cast<uint64_t>(s_buttons);
                input_script_.push_back(si);
            }
        }
    }
    if (const char *as = std::getenv("DM_PC_ASYNC_SKIP"); as && *as)
        async_skip_draws_ = std::strcmp(as, "0") != 0;
    if (const char *pw = std::getenv("DM_PC_PIPELINE_WAIT_MS"); pw && *pw) {
        const long v = std::strtol(pw, nullptr, 10);
        if (v >= 0 && v <= 60000) async_pipeline_wait_ms_ = static_cast<uint32_t>(v);
    }
    if (const char *ns = std::getenv("DM_PC_NO_SPLIT_SUBMIT"); ns && *ns && std::strcmp(ns, "0") != 0)
        split_submit_enabled_ = false;
    if (const char *draws = std::getenv("DM_PC_SPLIT_DRAWS"); draws && *draws) {
        const unsigned long count = std::strtoul(draws, nullptr, 10);
        if (count >= 64 && count <= 640) split_draws_ = static_cast<uint32_t>(count);
    }
    if (const char *mp = std::getenv("DM_PC_MAX_SPLIT_PARTS"); mp && *mp) {
        const unsigned long count = std::strtoul(mp, nullptr, 10);
        if (count >= 1 && count <= MaxSubmitParts) max_submit_parts_ = static_cast<uint32_t>(count);
    }
    if (const char *fi = std::getenv("DM_PC_FORCE_HOST_IMPORT"); fi && *fi && std::strcmp(fi, "0") != 0)
        force_host_import_ = true;
    if (const char *lo = std::getenv("DM_PC_LOG_OCC"); lo && *lo)
        occ_trace_start_ = std::strtoull(lo, nullptr, 10);
    if (const char *lr = std::getenv("DM_PC_LOG_READBACK"); lr && *lr)
        readback_trace_start_ = std::strtoull(lr, nullptr, 10);
    perf_overlay_enabled_.store(config_.perf_overlay, std::memory_order_relaxed);
    horizon_.aspect_mode.store(config_.aspect_mode, std::memory_order_relaxed);
    if (config_.windowed && config_.aspect_mode == 1 && !config_.shader_dir.empty()) {
        std::ifstream map(config_.shader_dir.parent_path() / "shader-map.tsv");
        for (std::string line; std::getline(map, line);) {
            const std::string_view row(line);
            // Splatoon 3 stores authored layout shaders and its built-in layout/font shaders
            // in separate packages. The map ties both packages to the translated shader keys.
            if (!row.starts_with("vs_layout.bin\t") && !row.starts_with("vs_main.bin\t")) continue;
            const auto vertex = row.find("\tvertex\t");
            if (vertex == std::string_view::npos) continue;
            const auto key = row.substr(vertex + 8, 16);
            if (key.size() == 16 && key.find_first_not_of("0123456789abcdef") == std::string_view::npos)
                screen_ui_shaders_.emplace(key);
        }
        std::cerr << "[PC Aspect] " << screen_ui_shaders_.size() << " screen UI vertex shaders\n";
    }
    window_thread_id_ = std::this_thread::get_id();
    init_vulkan();
#ifdef _WIN32
    if (config_.target_fps)
        present_timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                TIMER_MODIFY_STATE | SYNCHRONIZE);
#endif
    if (!config_.prewarm_frames && !std::getenv("DM_PC_NO_ASYNC_SUBMIT")) {
#ifdef INKYPAINT_PC_WINDOW
        if (swapchain_ && !std::getenv("DM_PC_NO_ASYNC_PRESENT")) start_present_worker();
#endif
        async_submit_enabled_ = true;
        submit_worker_ = std::thread([this] {
            for (;;) {
                PendingSubmit job;
                {
                    std::unique_lock qlock(submit_q_mutex_);
                    const auto ready = [this] { return submit_worker_stop_ || !submit_queue_.empty(); };
                    if (pending_host_events_.load(std::memory_order_acquire)) {
                        // A guest can poll a mapped event value directly while the queue is idle.
                        if (!submit_q_cv_.wait_for(qlock, std::chrono::milliseconds(1), ready)) {
                            qlock.unlock();
                            std::lock_guard lock(mutex_);
                            poll_completed_fences();
                            continue;
                        }
                    } else {
                        submit_q_cv_.wait(qlock, ready);
                    }
                    if (submit_worker_stop_ && submit_queue_.empty()) return;
                    job = std::move(submit_queue_.front());
                    submit_queue_.pop_front();
                }
                try {
                    std::unique_lock lock(mutex_);
                    if (job.is_present) {
                        execute_present_locked(lock, job.present_tex, job.present_crop,
                                               job.present_fb_w, job.present_fb_h,
                                               job.paced_frame_ms, job.paced_max_ms);
                    } else {
                        execute_submit_locked(lock, job.ticket, job.origin_mode, job.stream);
                    }
                } catch (...) {
                    const auto error = std::current_exception();
                    {
                        std::lock_guard qlock(submit_q_mutex_);
                        submit_error_ = error;
                        submit_failed_.store(true, std::memory_order_release);
                        submit_worker_stop_ = true;
                        submit_queue_.clear();
                        queued_presents_ = 0;
                    }
                    {
                        std::lock_guard plock(pipeline_work_mutex_);
                        pipeline_workers_stop_ = true;
                    }
                    pipeline_work_ready_.notify_all();
                    submit_done_cv_.notify_all();
                    try {
                        std::rethrow_exception(error);
                    } catch (const std::exception &e) {
                        std::cerr << "[RED] PC Vulkan replay stopped: " << e.what() << '\n';
                    } catch (...) {
                        std::cerr << "[RED] PC Vulkan replay stopped after an unknown failure\n";
                    }
                    return;
                }
                {
                    std::lock_guard qlock(submit_q_mutex_);
                    if (job.is_present) {
                        if (queued_presents_ > 0) --queued_presents_;
                    } else {
                        submitted_ticket_.store(job.ticket, std::memory_order_release);
                        job.stream.clear();
                        if (submit_buf_pool_.size() < 8)
                            submit_buf_pool_.push_back(std::move(job.stream));
                    }
                }
                submit_done_cv_.notify_all();
            }
        });
    }
    if (!config_.prewarm_frames && (config_.async_pipelines || !config_.pipeline_cache_path.empty())) {
        const uint32_t hw = std::thread::hardware_concurrency();
        uint32_t worker_count = 1u;
        if (config_.async_pipelines && !amd_serial_pipeline_builds_) {
            if (amd_proprietary_driver_)
                worker_count = std::clamp(hw > 2 ? (hw * 3u) / 4u : 2u, 2u, 8u);
            else
                worker_count = std::clamp(hw > 2 ? hw - 2 : 2u, 2u, 12u);
        }
        if (const char *pw = std::getenv("DM_PC_PIPE_WORKERS"); pw && *pw) {
            const unsigned long v = std::strtoul(pw, nullptr, 10);
            if (v >= 1 && v <= 16) worker_count = static_cast<uint32_t>(v);
        }
        pipeline_workers_.reserve(worker_count);
        for (uint32_t wi = 0; wi < worker_count; ++wi) {
            pipeline_workers_.emplace_back([this]() {
                for (;;) {
                    std::packaged_task<void()> work;
                    {
                        std::unique_lock lock(pipeline_work_mutex_);
                        pipeline_work_ready_.wait(lock, [this] {
                            return pipeline_workers_stop_ || !pipeline_work_.empty();
                        });
                        if (pipeline_workers_stop_) return;
                        work = std::move(pipeline_work_.front());
                        pipeline_work_.pop_front();
                    }
                    work();
                }
            });
        }
    }
}

VkFormatProperties VulkanNvnEngine::cached_format_props(VkFormat fmt) {
    if (const auto it = format_props_cache_.find(fmt); it != format_props_cache_.end())
        return it->second;
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(gpu_, fmt, &fp);
    format_props_cache_.emplace(fmt, fp);
    return fp;
}

VulkanNvnEngine::~VulkanNvnEngine() {
    shader_pack_cancel_ = true;
    if (shader_pack_thread_.joinable()) shader_pack_thread_.join();
    destroy_vulkan();
#ifdef _WIN32
    if (present_timer_) CloseHandle(present_timer_);
#endif
}

bool VulkanNvnEngine::enter_pipeline_driver(std::unique_lock<std::mutex> &lock, VkPipelineCreateFlags flags) {
    if (!amd_serial_pipeline_builds_) return true;
    // Longshot #1309: keep compiler calls serialized without blocking cache-only probes.
    if (flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)
        return lock.try_lock();
    lock.lock();
    return true;
}

bool VulkanNvnEngine::enqueue_pipeline_work(std::packaged_task<void()> work, bool high_priority) {
    std::lock_guard lock(pipeline_work_mutex_);
    if (pipeline_work_.size() >= 4096) return false;
    if (high_priority)
        pipeline_work_.push_front(std::move(work));
    else
        pipeline_work_.push_back(std::move(work));
    pipeline_work_ready_.notify_one();
    return true;
}

void VulkanNvnEngine::record_pipeline_creation(std::chrono::steady_clock::duration elapsed,
                                                VkPipelineCreationFeedback feedback, bool cache_only) {
    ++stats_.pipelines_compiled;
    stats_.pipeline_create_ms += std::chrono::duration<double, std::milli>(elapsed).count();
    const bool feedback_valid = (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) != 0;
    const bool app_cache_hit = feedback_valid &&
        (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) != 0;
    if (feedback_valid) {
        ++stats_.pipeline_feedback;
        if (app_cache_hit) ++stats_.pipeline_cache_hits;
    }
    if (!app_cache_hit && (feedback_valid || !cache_only || !shader_lib_.pipeline_cache_loaded()))
        ++pipeline_cache_changes_;
}

void VulkanNvnEngine::init_vulkan() {
    std::vector<const char *> inst_exts;
#ifdef INKYPAINT_PC_WINDOW
    if (config_.windowed) {
#ifdef INKYPAINT_PC_MAC_WINDOW
        mac_window_ = std::make_unique<MacWindow>(config_.window_width, config_.window_height, config_.window_title);
        uint32_t count = 0;
        const char *const *exts = MacWindow::required_extensions(count);
        if (exts && count) inst_exts.assign(exts, exts + count);
#else
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
        glfwInitVulkanLoader(vkGetInstanceProcAddr);
#endif
        if (!glfwInit()) throw std::runtime_error("Could not initialize GLFW");
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        // A window larger than the screen it opens on runs off its edges (a 1080p window on a
        // Steam Deck's 1280x800 desktop), and gamescope, which shows the game's window scaled to
        // its output, letterboxes one of another shape (Game Mode). Such a window opens at the
        // screen's work area, maximized, so the swapchain takes the screen's own shape and the
        // Dynamic aspect mode renders for it; a window that fits keeps the size asked for.
        int win_w = static_cast<int>(config_.window_width);
        int win_h = static_cast<int>(config_.window_height);
        bool win_fit = false;
        if (GLFWmonitor *monitor = glfwGetPrimaryMonitor()) {
            int area_x = 0, area_y = 0, area_w = 0, area_h = 0;
            glfwGetMonitorWorkarea(monitor, &area_x, &area_y, &area_w, &area_h);
            if (area_w > 0 && area_h > 0 && (win_w > area_w || win_h > area_h)) {
                std::cerr << "[PC Vulkan] window " << win_w << 'x' << win_h << " is larger than the screen's "
                          << area_w << 'x' << area_h << " work area: opening it maximized\n";
                win_w = area_w;
                win_h = area_h;
                win_fit = true;
            }
        }
        glfwWindowHint(GLFW_MAXIMIZED, win_fit ? GLFW_TRUE : GLFW_FALSE);
        glfw_window_ = glfwCreateWindow(win_w, win_h, config_.window_title.c_str(), nullptr, nullptr);
        if (!glfw_window_) {
            glfwTerminate();
            throw std::runtime_error("Could not create GLFW Vulkan window");
        }
        glfwSetWindowUserPointer(glfw_window_, this);
        glfwSetWindowCloseCallback(glfw_window_, [](GLFWwindow *w) {
            glfwSetWindowShouldClose(w, GLFW_TRUE);
            if (auto *self = static_cast<VulkanNvnEngine *>(glfwGetWindowUserPointer(w)))
                self->handle_window_close_if_requested();
        });
        glfwSetWindowFocusCallback(glfw_window_, [](GLFWwindow *w, int focused) {
            auto *self = static_cast<VulkanNvnEngine *>(glfwGetWindowUserPointer(w));
            if (!self) return;
            if (!focused) {
                pc_aot::global_kbm_input().release_all();
                self->set_mouse_captured(false);
                self->mouse_was_captured_before_menu_ = false;
            }
        });
        glfwSetKeyCallback(glfw_window_, [](GLFWwindow *w, int key, int /*scancode*/, int action, int mods) {
            auto *self = static_cast<VulkanNvnEngine *>(glfwGetWindowUserPointer(w));
            if (!self) return;
            auto &overlay = self->game_overlay_;
            if (overlay.visible()) {
                // While the overlay is open every key is the launcher's, repeats included
                // (held Backspace or arrows in its text fields); the game sees none.
                const bool press = action != GLFW_RELEASE;
                if (press && action == GLFW_PRESS && key == GLFW_KEY_TAB && (mods & GLFW_MOD_SHIFT)) {
                    self->set_game_overlay_open(false);
                    return;
                }
                if (press && action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
                    self->set_game_overlay_open(false);
                    return;
                }
                // Fullscreen (F11, Alt+Enter) and Alt+F4 keep working below; they return
                // before the game's keyboard handling.
                const bool alt = (mods & GLFW_MOD_ALT) != 0;
                const bool window_key = key == GLFW_KEY_F11 ||
                    (alt && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER || key == GLFW_KEY_F4));
                if (!window_key) {
                    overlay.push_key(key, press, mods);
                    return;
                }
            } else if (action == GLFW_PRESS && key == GLFW_KEY_TAB && (mods & GLFW_MOD_SHIFT) &&
                       overlay.launcher_alive()) {
                self->set_game_overlay_open(true);
                return;
            }
            if (action == GLFW_REPEAT) return;
            const bool down = (action == GLFW_PRESS);
            // Alt+Enter / F11 fullscreen and Alt+F4 close stay handled without leaking into guest input.
            const bool alt_held = (mods & GLFW_MOD_ALT) != 0;
            if (down && (key == GLFW_KEY_F11 || (alt_held && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)))) {
                self->toggle_fullscreen();
                return;
            }
            if (down && alt_held && key == GLFW_KEY_F4) {
                glfwSetWindowShouldClose(w, GLFW_TRUE);
                return;
            }
            // Escape while mouse is captured releases the cursor cleanly.
            if (down && key == GLFW_KEY_ESCAPE && self->mouse_captured_) {
                self->set_mouse_captured(false);
                self->mouse_was_captured_before_menu_ = false;
                return;
            }
            // Escape with the mouse free (and the overlay closed: it took the key above) asks the
            // launcher whether to close the game; without the launcher the key goes on as usual.
            if (down && key == GLFW_KEY_ESCAPE && self->game_overlay_.launcher_alive() &&
                pc_aot::request_launcher_quit())
                return;
            auto &kbm = pc_aot::global_kbm_input();
            if (kbm.on_key(key, down)) {
                const bool want = !self->mouse_captured_ && kbm.mouse_takeable();
                self->set_mouse_captured(want);
                self->mouse_was_captured_before_menu_ = want;
            }
        });
        glfwSetCharCallback(glfw_window_, [](GLFWwindow *w, unsigned int codepoint) {
            auto *self = static_cast<VulkanNvnEngine *>(glfwGetWindowUserPointer(w));
            if (self && self->game_overlay_.visible()) self->game_overlay_.push_char(codepoint);
        });
        glfwSetMouseButtonCallback(glfw_window_, [](GLFWwindow *w, int button, int action, int /*mods*/) {
            auto *self = static_cast<VulkanNvnEngine *>(glfwGetWindowUserPointer(w));
            if (!self) return;
            const bool down = (action == GLFW_PRESS);
            if (self->game_overlay_.visible()) {
                double cx = 0.0, cy = 0.0;
                glfwGetCursorPos(w, &cx, &cy);
                float ox = 0.0f, oy = 0.0f;
                self->overlay_cursor_px(cx, cy, ox, oy);
                self->game_overlay_.push_mouse_button(button, down, ox, oy);
                return;
            }
            auto &kbm = pc_aot::global_kbm_input();
            if (!self->mouse_captured_ && down && button == GLFW_MOUSE_BUTTON_LEFT &&
                glfwGetWindowAttrib(w, GLFW_FOCUSED) && kbm.mouse_takeable()) {
                // First click inside the focused game window captures the mouse without firing ZR.
                kbm.activate_kbm();
                self->set_mouse_captured(true);
                self->mouse_was_captured_before_menu_ = true;
                return;
            }
            // The free mouse's left button is also a finger on the game's touch screen.
            if (button == GLFW_MOUSE_BUTTON_LEFT) kbm.note_touch_button(down && !self->mouse_captured_);
            if (!self->mouse_captured_ && kbm.settings().mouse_in_menus && kbm.menu_active() &&
                button == GLFW_MOUSE_BUTTON_LEFT) {
                kbm.on_menu_click(down);
                return;
            }
            if (kbm.on_mouse_button(button, down)) {
                const bool want = !self->mouse_captured_ && kbm.mouse_takeable();
                self->set_mouse_captured(want);
                self->mouse_was_captured_before_menu_ = want;
            }
        });
        glfwSetCursorPosCallback(glfw_window_, [](GLFWwindow *w, double xpos, double ypos) {
            auto *self = static_cast<VulkanNvnEngine *>(glfwGetWindowUserPointer(w));
            if (!self) return;
            if (self->game_overlay_.visible()) {
                float ox = 0.0f, oy = 0.0f;
                self->overlay_cursor_px(xpos, ypos, ox, oy);
                self->game_overlay_.push_mouse_move(ox, oy);
                return;
            }
            auto &kbm = pc_aot::global_kbm_input();
            if (self->mouse_captured_) {
                if (self->has_last_cursor_) {
                    const float dx = static_cast<float>(xpos - self->last_cursor_x_);
                    const float dy = static_cast<float>(ypos - self->last_cursor_y_);
                    if (dx != 0.0f || dy != 0.0f) kbm.on_mouse_moved(dx, dy);
                }
                self->last_cursor_x_ = xpos;
                self->last_cursor_y_ = ypos;
                self->has_last_cursor_ = true;
            } else {
                int ww = 0, wh = 0;
                glfwGetWindowSize(w, &ww, &wh);
                if (ww > 0 && wh > 0) {
                    kbm.set_pointer_pos(static_cast<float>(xpos / double(ww)),
                                        static_cast<float>(ypos / double(wh)), true);
                }
            }
        });
        glfwSetScrollCallback(glfw_window_, [](GLFWwindow *w, double /*xoffset*/, double yoffset) {
            auto *self = static_cast<VulkanNvnEngine *>(glfwGetWindowUserPointer(w));
            if (!self) return;
            if (self->game_overlay_.visible()) {
                double cx = 0.0, cy = 0.0;
                glfwGetCursorPos(w, &cx, &cy);
                float ox = 0.0f, oy = 0.0f;
                self->overlay_cursor_px(cx, cy, ox, oy);
                self->game_overlay_.push_wheel(static_cast<float>(yoffset), ox, oy);
                return;
            }
            pc_aot::global_kbm_input().on_wheel(static_cast<float>(yoffset));
        });
        apply_window_icon();
        saved_win_w_ = win_w;
        saved_win_h_ = win_h;
        glfwGetWindowPos(glfw_window_, &saved_win_x_, &saved_win_y_);
        if (config_.fullscreen) toggle_fullscreen();
        uint32_t count = 0;
        const char **exts = glfwGetRequiredInstanceExtensions(&count);
        if (exts && count) inst_exts.assign(exts, exts + count);
#endif
    }
#endif

    // Longshot's register-spilling heuristic (the override the app has always run with). It bounds
    // how eagerly Mesa spills for large shaders. Turning it off for RADV was measured to break
    // swimming in ink in Splatoon 3, so it stays on for every driver unless DM_PC_NO_SPILLING_RATE
    // asks for the driver default.
#ifndef _WIN32
    {
        const char *off = std::getenv("DM_PC_NO_SPILLING_RATE");
        if (!(off && *off && std::strcmp(off, "0") != 0)) setenv("shader_spilling_rate", "2", 0);
    }
#endif

    uint32_t ext_count = 0;
    vk_check(vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr), "enumerate instance extensions");
    std::vector<VkExtensionProperties> avail_exts(ext_count);
    if (ext_count)
        vk_check(vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, avail_exts.data()), "read instance extensions");

    const bool has_portability = std::any_of(avail_exts.begin(), avail_exts.end(), [](const auto &e) {
        return std::strcmp(e.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0;
    });
#if defined(VK_EXT_DEVICE_FAULT_EXTENSION_NAME) && defined(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)
    const bool fault_bindings = !std::getenv("DM_PC_NO_FAULT_BINDINGS") &&
        std::any_of(avail_exts.begin(), avail_exts.end(), [](const auto &e) {
            return std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
        });
    if (fault_bindings) inst_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
#endif

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Inkypaint";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (has_portability) {
        ici.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        if (std::none_of(inst_exts.begin(), inst_exts.end(), [](const char *n) {
            return std::strcmp(n, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0;
        })) inst_exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    }
    ici.enabledExtensionCount = static_cast<uint32_t>(inst_exts.size());
    ici.ppEnabledExtensionNames = inst_exts.data();
    vk_check(vkCreateInstance(&ici, nullptr, &instance_), "vkCreateInstance");

#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
    if (mac_window_)
        vk_check(mac_window_->create_surface(instance_, &surface_), "vkCreateMetalSurfaceEXT");
#else
    if (glfw_window_)
        vk_check(glfwCreateWindowSurface(instance_, glfw_window_, nullptr, &surface_), "glfwCreateWindowSurface");
#endif
#endif

    uint32_t dev_count = 0;
    vk_check(vkEnumeratePhysicalDevices(instance_, &dev_count, nullptr), "count physical devices");
    if (!dev_count) throw std::runtime_error("No Vulkan physical devices available");
    std::vector<VkPhysicalDevice> gpus(dev_count);
    vk_check(vkEnumeratePhysicalDevices(instance_, &dev_count, gpus.data()), "enumerate physical devices");

    // Prefer discrete GPUs (e.g. GTX 1080) over integrated/software devices.
    std::vector<const char *> enabled_dev_exts;
#if defined(VK_EXT_DEVICE_FAULT_EXTENSION_NAME) && defined(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)
    bool address_binding_supported = false;
#endif
    int best_score = -1;
    VkPhysicalDeviceDriverProperties driver_props{};
    uint32_t device_id = 0;
    uint32_t driver_version = 0;
    bool static_alpha_to_coverage = false;
    bool bitwise_nan_guard = false;
    bool gather_subpixel_offset = false;
    bool float_controls_f32 = false;
    for (auto candidate : gpus) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(candidate, &props);
        if (props.apiVersion < VK_API_VERSION_1_1) continue;

        uint32_t de_count = 0;
        vkEnumerateDeviceExtensionProperties(candidate, nullptr, &de_count, nullptr);
        std::vector<VkExtensionProperties> dexts(de_count);
        if (de_count) vkEnumerateDeviceExtensionProperties(candidate, nullptr, &de_count, dexts.data());
        auto has_ext = [&](const char *name) {
            return std::any_of(dexts.begin(), dexts.end(), [=](const auto &e) {
                return std::strcmp(e.extensionName, name) == 0;
            });
        };
#ifdef INKYPAINT_PC_WINDOW
        if (surface_ && !has_ext(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
#endif
        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &qcount, qprops.data());
        uint32_t chosen_q = UINT32_MAX;
        for (uint32_t i = 0; i < qcount; ++i) {
            if ((qprops[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) !=
                (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
                continue;
#ifdef INKYPAINT_PC_WINDOW
            if (surface_) {
                VkBool32 sup = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface_, &sup);
                if (!sup) continue;
            }
#endif
            chosen_q = i;
            break;
        }
        if (chosen_q == UINT32_MAX) continue;

        int score = 10;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 100;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 50;
        if (score > best_score) {
            best_score = score;
            gpu_ = candidate;
            queue_family_ = chosen_q;
            device_name_ = props.deviceName;
            is_discrete_gpu_ = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
            vendor_id_ = props.vendorID;
            device_id = props.deviceID;
            driver_version = props.driverVersion;
            driver_props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
            if (props.apiVersion >= VK_API_VERSION_1_2 || has_ext(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME)) {
                VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver_props};
                vkGetPhysicalDeviceProperties2(candidate, &properties);
            }
            const bool amd_workarounds = props.vendorID == 0x1002 && !std::getenv("DM_PC_AMD_FULL");
            const bool amd_proprietary = amd_workarounds && driver_props.driverID == VK_DRIVER_ID_AMD_PROPRIETARY;
            amd_proprietary_driver_ = amd_proprietary;
            is_radv_ = driver_props.driverID == VK_DRIVER_ID_MESA_RADV;
            const char *no_pool_tex = std::getenv("DM_PC_NO_POOL_TEXTURE_MEMORY");
            pool_texture_memory_ = is_radv_ &&
                                   !(no_pool_tex && *no_pool_tex && std::strcmp(no_pool_tex, "0") != 0);
            // On Linux RADV, every vkQueueSubmit validates process userptr BOs in amdgpu_cs.
            // A single early kick-off split gives full CPU/GPU overlap without multiplying kernel CS cost
            // or repeatedly wiping recorded pipeline/descriptor/vertex state mid-frame.
            if (is_radv_ && !std::getenv("DM_PC_MAX_SPLIT_PARTS") && !std::getenv("DM_PC_SPLIT_DRAWS"))
                max_submit_parts_ = 2;
            const char *no_gather = std::getenv("DM_PC_NO_GATHER_OFFSET");
            gather_subpixel_offset = amd_workarounds &&
                !(no_gather && *no_gather && std::strcmp(no_gather, "0") != 0) &&
                (amd_proprietary || driver_props.driverID == VK_DRIVER_ID_AMD_OPEN_SOURCE ||
                 driver_props.driverID == VK_DRIVER_ID_MESA_RADV);
            // Longshot #2821 / #1309: Polaris and Vega need static A2C and serialized pipeline builds.
            // Integrated Vega (Raven/Picasso, Renoir, Cezanne, Lucienne, Barcelo) has the same
            // GCN5 driver: a Picasso APU crashed inside amdvlk64 building pipelines in parallel.
            const bool vega_apu = device_id == 0x15ddu || device_id == 0x15d8u || device_id == 0x1636u ||
                device_id == 0x1638u || device_id == 0x164cu || device_id == 0x15e7u;
            const bool polaris_or_vega = (device_id & 0xffc0u) == 0x67c0u || device_id == 0x6fdfu ||
                (device_id & 0xffe0u) == 0x6860u || (device_id & 0xffe0u) == 0x69a0u ||
                (device_id & 0xfff0u) == 0x66a0u || vega_apu;
            amd_serial_pipeline_builds_ = amd_proprietary && polaris_or_vega;
            if (const char *sp = std::getenv("DM_PC_AMD_SERIAL_PIPES"); sp && *sp)
                amd_serial_pipeline_builds_ = (std::strcmp(sp, "0") != 0);
            // Longshot's NaN workaround targets the older compiler, identified by driverInfo.
            bitwise_nan_guard = amd_proprietary &&
                std::strstr(driver_props.driverInfo, "proprietary shader compiler");
#ifdef _WIN32
            // AMD's Windows driver needs three targeted workarounds (draw-based depth/stencil clears
            // for amdvlk64.dll+0x3852d3, staged uncompressed RTs for BC mip draws, and per-layer BC
            // uploads for odd mip sizes). Keep host-pointer imports, VRAM mirrors, and robustness2
            // enabled unless DM_PC_AMD_SAFE_MODE=1 requests the legacy conservative mode.
            const char *amd_safe = std::getenv("DM_PC_AMD_SAFE_MODE");
            amd_windows_ = amd_workarounds && amd_safe && *amd_safe && std::strcmp(amd_safe, "0") != 0;
            amd_clear_draw_ = amd_workarounds;
            amd_split_bc_uploads_ = amd_proprietary || (amd_workarounds && !driver_props.driverID);
            // AMD's proprietary Windows driver miscalculates mip offsets when rendering directly
            // into compressed BC images through VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT
            // color attachments, writing megabytes past the image allocation (GPU page fault).
            // Stage those draws through an uncompressed integer color attachment and copy back.
            amd_staged_block_rt_ = amd_split_bc_uploads_;
            static_alpha_to_coverage = amd_split_bc_uploads_ && polaris_or_vega;
#endif
            max_anisotropy_ = props.limits.maxSamplerAnisotropy;
            max_lod_bias_ = std::max(1.0f, props.limits.maxSamplerLodBias);
            timestamp_period_ns_ = props.limits.timestampPeriod;
            max_vertex_bindings_ = std::min<uint32_t>(props.limits.maxVertexInputBindings, 16);
            max_vertex_attr_offset_ = props.limits.maxVertexInputAttributeOffset;
            max_vertex_stride_ = props.limits.maxVertexInputBindingStride;
            min_ubo_align_ = std::max<VkDeviceSize>(props.limits.minUniformBufferOffsetAlignment, 1u);
            max_ubo_range_ = std::max<VkDeviceSize>(props.limits.maxUniformBufferRange, 16384u);
            min_ssbo_align_ = std::max<VkDeviceSize>(props.limits.minStorageBufferOffsetAlignment, 1u);
            max_ssbo_range_ = std::max<VkDeviceSize>(props.limits.maxStorageBufferRange, 134217728u);
            max_dynamic_ubos_ = std::getenv("DM_PC_NO_DYN_UBO")
                ? 0u : std::min<uint32_t>(props.limits.maxDescriptorSetUniformBuffersDynamic, 16u);
            enabled_dev_exts.clear();
            float_controls_f32 = false;
            // The engine declares Vulkan 1.1, so shader float controls need the device extension.
            // NVIDIA's compiler already preserves NaN/Inf without SignedZeroInfNanPreserve
            // (see shader_lib.cpp), so skip extra strict-FP SPIR-V decoration on NVIDIA unless forced.
            const bool want_float_controls = !bitwise_nan_guard && !std::getenv("DM_PC_NO_FLOAT_CONTROLS") &&
                (props.vendorID != 0x10de || std::getenv("DM_PC_FORCE_FLOAT_CONTROLS"));
            if (want_float_controls && has_ext(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME)) {
                VkPhysicalDeviceFloatControlsProperties controls{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES};
                VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &controls};
                vkGetPhysicalDeviceProperties2(candidate, &properties);
                float_controls_f32 = controls.shaderSignedZeroInfNanPreserveFloat32 == VK_TRUE;
                if (float_controls_f32)
                    enabled_dev_exts.push_back(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME);
            }
            supports_memory_budget_ = false;
#ifdef VK_EXT_MEMORY_BUDGET_EXTENSION_NAME
            supports_memory_budget_ = has_ext(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            if (supports_memory_budget_) enabled_dev_exts.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
#endif
#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
            // Breadcrumbs are only asked for with DM_PC_GPU_MARKERS, so the extension rides along
            // whenever it exists and costs nothing otherwise.
            if (has_ext(VK_AMD_BUFFER_MARKER_EXTENSION_NAME) && std::getenv("DM_PC_GPU_MARKERS"))
                enabled_dev_exts.push_back(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
#endif
            supports_robustness2_ = false;
#ifdef VK_EXT_ROBUSTNESS_2_EXTENSION_NAME
            if (!std::getenv("DM_PC_NO_ROBUST") && (!amd_windows_ || std::getenv("DM_PC_FORCE_ROBUST")) &&
                has_ext(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
                supports_robustness2_ = true;
            }
#endif
            supports_device_fault_ = false;
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
            if (has_ext(VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
                supports_device_fault_ = true;
            }
#ifdef VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME
            address_binding_supported = supports_device_fault_ && fault_bindings &&
                has_ext(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
            if (address_binding_supported)
                enabled_dev_exts.push_back(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
#endif
#endif
            supports_pipeline_feedback_ = has_ext(VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME);
            if (supports_pipeline_feedback_)
                enabled_dev_exts.push_back(VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME);
            supports_pipeline_cache_control_ = has_ext(VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME);
            if (supports_pipeline_cache_control_)
                enabled_dev_exts.push_back(VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME);
            supports_attachment_feedback_ = !std::getenv("DM_PC_NO_ATTACHMENT_FEEDBACK") &&
                has_ext(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
            if (supports_attachment_feedback_)
                enabled_dev_exts.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
            supports_attachment_store_none_ = false;
#ifdef VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME
            if (has_ext(VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME);
                supports_attachment_store_none_ = true;
            }
#endif
#ifdef VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME
            if (!supports_attachment_store_none_ && has_ext(VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME);
                supports_attachment_store_none_ = true;
            }
#endif
            // Fast-linked VK_EXT_graphics_pipeline_library shader libraries miscompile or
            // corrupt shader interfaces/outputs on Intel Arc Windows, AMD RADV Linux
            // (purple ink/rock corruption), and AMD Windows RX 5700 XT (cold prewarm crash).
            // NVIDIA's GPL fast-linking is reliable and dramatically reduces shader compile
            // time, so keep it enabled by default on NVIDIA and opt-in on other vendors.
            const char *force_gpl = std::getenv("DM_PC_FORCE_PIPELINE_LIBRARIES");
            const bool want_gpl = force_gpl
                ? (*force_gpl && std::strcmp(force_gpl, "0") != 0)
                : (props.vendorID == 0x10de || driver_props.driverID == VK_DRIVER_ID_MESA_RADV);
            supports_graphics_libraries_ = want_gpl && !std::getenv("DM_PC_NO_PIPELINE_LIBRARIES") &&
                has_ext(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && has_ext(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
            if (supports_graphics_libraries_) {
                VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT library_props{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
                VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &library_props};
                vkGetPhysicalDeviceProperties2(candidate, &properties);
                supports_graphics_libraries_ = library_props.graphicsPipelineLibraryFastLinking == VK_TRUE &&
                    // Without independent interpolation decoration the two linked stages must agree on
                    // interpolation decorations the dmsh translator does not promise, so a linked
                    // pipeline can interpolate a varying with the wrong function (vkd3d-proton keeps
                    // the extension off without it for the same reason).
                    library_props.graphicsPipelineLibraryIndependentInterpolationDecoration == VK_TRUE;
                if (supports_graphics_libraries_) {
                    enabled_dev_exts.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
                    enabled_dev_exts.push_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
                }
            }
#ifdef INKYPAINT_PC_WINDOW
            if (surface_) enabled_dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
#endif
            if (has_ext("VK_KHR_portability_subset")) enabled_dev_exts.push_back("VK_KHR_portability_subset");
            if (has_ext(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME))
                enabled_dev_exts.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
            if (has_ext(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME))
                enabled_dev_exts.push_back(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
#ifdef VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME
            supports_depth_clip_control_ = false;
            if (has_ext(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
                supports_depth_clip_control_ = true;
            }
#endif
#ifdef VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME
            supports_depth_bias_control_ = false;
            if (has_ext(VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME);
                supports_depth_bias_control_ = true;
            }
#endif
            dyn_caps_ = {};
            if (!std::getenv("DM_PC_NO_EDS")) {
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME
                if (has_ext(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)) {
                    enabled_dev_exts.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
                    dyn_caps_.eds1 = true;
                }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME
                if (has_ext(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME)) {
                    enabled_dev_exts.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
                    dyn_caps_.eds2 = true;
                }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
                if (has_ext(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME)) {
                    enabled_dev_exts.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
                    dyn_caps_.eds3_depth_clamp = true; // sentinel for querying EDS3 features below
                }
#endif
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
                // AMD's Windows proprietary driver (amdvlk64.dll) bypasses VkPipelineCache for
                // graphics pipelines when VK_EXT_vertex_input_dynamic_state is enabled, causing
                // ~0% cache hits (~35-55s compile stalls on every load), slower GPU/CPU frame times,
                // and stretched/speckled vertex-input corruption on RDNA1. Keep it off by default on
                // AMD proprietary unless DM_PC_FORCE_DYN_VERTEX=1 is set.
                const bool want_dyn_vin = !std::getenv("DM_PC_NO_DYN_VERTEX") &&
                    (!amd_proprietary_driver_ || std::getenv("DM_PC_FORCE_DYN_VERTEX"));
                if (want_dyn_vin &&
                    has_ext(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME)) {
                    enabled_dev_exts.push_back(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
                    dyn_caps_.vertex_input_dynamic = true;
                }
#endif
            }
#ifdef VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME
            supports_external_memory_host_ = false;
            if (has_ext(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) &&
                !std::getenv("DM_PC_NO_HOST_MEM") && !amd_windows_) {
                VkPhysicalDeviceExternalBufferInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
                info.usage = PoolBufferUsage;
                info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
                VkExternalBufferProperties external{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
                vkGetPhysicalDeviceExternalBufferProperties(candidate, &info, &external);
                const auto features = external.externalMemoryProperties.externalMemoryFeatures;
                // Host pointer imports cannot use VkMemoryDedicatedAllocateInfo.
                supports_external_memory_host_ = (features & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) &&
                                                 !(features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT);
                if (supports_external_memory_host_)
                    enabled_dev_exts.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
            }
#endif
#ifdef VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME
            // Keep push descriptors opt-in: on Mesa Intel ANV, pushing full sets per draw is much slower
            // on CPU than reusing hashed VkDescriptorSets across draws.
            supports_push_descriptor_ = false;
            if (has_ext(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) &&
                std::getenv("DM_PC_PUSH_DESC")) {
                enabled_dev_exts.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
                supports_push_descriptor_ = true;
            }
#endif
#ifdef VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME
            subgroup32_stages_ = 0;
            max_workgroup_subgroups_ = 0;
            if (has_ext(VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);
                subgroup32_stages_ = VK_SHADER_STAGE_ALL; // sentinel for feature/property query below
            }
#endif
        }
    }
    if (!gpu_) throw std::runtime_error("No compatible Vulkan 1.1+ graphics/compute GPU found");

    VkPhysicalDeviceShaderDrawParametersFeatures draw_params{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT interlock{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
    for (const char *ext : enabled_dev_exts) {
        if (std::strcmp(ext, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME) == 0) {
            draw_params.pNext = &interlock;
            break;
        }
    }
    VkPhysicalDeviceFeatures2 available{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &draw_params};
    VkPhysicalDevicePipelineCreationCacheControlFeatures cache_control{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES};
    if (supports_pipeline_cache_control_) {
        cache_control.pNext = available.pNext;
        available.pNext = &cache_control;
    }
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT pipeline_library{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    if (supports_graphics_libraries_) {
        pipeline_library.pNext = available.pNext;
        available.pNext = &pipeline_library;
    }
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT attachment_feedback{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT};
    if (supports_attachment_feedback_) {
        attachment_feedback.pNext = available.pNext;
        available.pNext = &attachment_feedback;
    }
#ifdef VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME
    VkPhysicalDeviceDepthClipControlFeaturesEXT dcc_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    if (supports_depth_clip_control_) {
        dcc_feat.pNext = available.pNext;
        available.pNext = &dcc_feat;
    }
#endif
#ifdef VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME
    VkPhysicalDeviceDepthBiasControlFeaturesEXT dbc_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT};
    if (supports_depth_bias_control_) {
        dbc_feat.pNext = available.pNext;
        available.pNext = &dbc_feat;
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds1_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    if (dyn_caps_.eds1) {
        eds1_feat.pNext = available.pNext;
        available.pNext = &eds1_feat;
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    if (dyn_caps_.eds2) {
        eds2_feat.pNext = available.pNext;
        available.pNext = &eds2_feat;
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    const bool has_eds3_ext = dyn_caps_.eds3_depth_clamp;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    if (has_eds3_ext) {
        eds3_feat.pNext = available.pNext;
        available.pNext = &eds3_feat;
    }
#endif
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    const bool has_vin_dyn_ext = dyn_caps_.vertex_input_dynamic;
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vin_dyn_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    if (has_vin_dyn_ext) {
        vin_dyn_feat.pNext = available.pNext;
        available.pNext = &vin_dyn_feat;
    }
#endif
#ifdef VK_EXT_ROBUSTNESS_2_EXTENSION_NAME
    VkPhysicalDeviceRobustness2FeaturesEXT robust2_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    if (supports_robustness2_) {
        robust2_feat.pNext = available.pNext;
        available.pNext = &robust2_feat;
    }
#endif
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
    VkPhysicalDeviceFaultFeaturesEXT fault_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    if (supports_device_fault_) {
        fault_feat.pNext = available.pNext;
        available.pNext = &fault_feat;
    }
#ifdef VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME
    VkPhysicalDeviceAddressBindingReportFeaturesEXT address_binding_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT};
    if (address_binding_supported) {
        address_binding_feat.pNext = available.pNext;
        available.pNext = &address_binding_feat;
    }
#endif
#endif
#ifdef VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME
    const bool has_subgroup_ctrl_ext = subgroup32_stages_ != 0;
    subgroup32_stages_ = 0;
    VkPhysicalDeviceSubgroupSizeControlFeaturesEXT subgroup_ctrl_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES_EXT};
    if (has_subgroup_ctrl_ext) {
        subgroup_ctrl_feat.pNext = available.pNext;
        available.pNext = &subgroup_ctrl_feat;
    }
#endif
    vkGetPhysicalDeviceFeatures2(gpu_, &available);
    supports_pipeline_cache_control_ = cache_control.pipelineCreationCacheControl == VK_TRUE;
    supports_graphics_libraries_ = pipeline_library.graphicsPipelineLibrary == VK_TRUE;
    supports_attachment_feedback_ = attachment_feedback.attachmentFeedbackLoopLayout == VK_TRUE;
#ifdef VK_EXT_ROBUSTNESS_2_EXTENSION_NAME
    if (supports_robustness2_) {
        // Keep nullDescriptor off (we always bind real dummy descriptors); enable bounds clamping.
        robust2_feat.nullDescriptor = VK_FALSE;
        supports_robustness2_ = (robust2_feat.robustBufferAccess2 == VK_TRUE ||
                                 robust2_feat.robustImageAccess2 == VK_TRUE);
    }
#endif
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
    if (supports_device_fault_) {
        fault_feat.deviceFaultVendorBinary = VK_FALSE;
        supports_device_fault_ = (fault_feat.deviceFault == VK_TRUE);
    }
#ifdef VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME
    if (address_binding_feat.reportAddressBinding && supports_device_fault_) {
        auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
        if (create_messenger) {
            address_binding_events_.resize(1u << 18);
            VkDebugUtilsMessengerCreateInfoEXT messenger{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
            messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT;
            messenger.pUserData = this;
            messenger.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                           const VkDebugUtilsMessengerCallbackDataEXT *data, void *user) -> VkBool32 {
                auto *self = static_cast<VulkanNvnEngine *>(user);
                const auto *next = static_cast<const VkBaseInStructure *>(data->pNext);
                while (next && next->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT)
                    next = next->pNext;
                if (!next) return VK_FALSE;
                const auto &binding = *reinterpret_cast<const VkDeviceAddressBindingCallbackDataEXT *>(next);
                std::lock_guard lock(self->address_binding_mutex_);
                auto &events = self->address_binding_events_;
                for (uint32_t i = 0; i < data->objectCount; ++i) {
                    const auto &object = data->pObjects[i];
                    events[self->address_binding_count_++ % events.size()] =
                        {binding.baseAddress, binding.size, object.objectHandle, object.objectType, binding.bindingType};
                }
                return VK_FALSE;
            };
            if (create_messenger(instance_, &messenger, nullptr, &address_binding_messenger_) != VK_SUCCESS)
                address_binding_messenger_ = VK_NULL_HANDLE;
        }
        address_binding_feat.reportAddressBinding = address_binding_messenger_ != VK_NULL_HANDLE;
        if (address_binding_messenger_)
            std::cerr << "[PC Vulkan] GPU fault address tracking enabled\n";
    } else {
        address_binding_feat.reportAddressBinding = VK_FALSE;
    }
#endif
#endif
#ifdef VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME
    supports_depth_clip_control_ = dcc_feat.depthClipControl == VK_TRUE;
#endif
#ifdef VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME
    supports_depth_bias_control_ = dbc_feat.depthBiasControl == VK_TRUE;
    supports_depth_bias_unorm_ = dbc_feat.leastRepresentableValueForceUnormRepresentation == VK_TRUE;
#endif
    dyn_caps_ = {};
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME
    dyn_caps_.eds1 = eds1_feat.extendedDynamicState == VK_TRUE;
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME
    dyn_caps_.eds2 = eds2_feat.extendedDynamicState2 == VK_TRUE;
    dyn_caps_.eds2_logic_op = eds2_feat.extendedDynamicState2LogicOp == VK_TRUE;
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    if (has_eds3_ext) {
        dyn_caps_.eds3_depth_clamp = eds3_feat.extendedDynamicState3DepthClampEnable == VK_TRUE;
        dyn_caps_.eds3_polygon_mode = eds3_feat.extendedDynamicState3PolygonMode == VK_TRUE;
        if (static_alpha_to_coverage) eds3_feat.extendedDynamicState3AlphaToCoverageEnable = VK_FALSE;
        dyn_caps_.eds3_alpha_to_coverage = eds3_feat.extendedDynamicState3AlphaToCoverageEnable == VK_TRUE;
        dyn_caps_.eds3_logic_op_enable = eds3_feat.extendedDynamicState3LogicOpEnable == VK_TRUE;
        dyn_caps_.eds3_color_blend_enable = eds3_feat.extendedDynamicState3ColorBlendEnable == VK_TRUE;
        dyn_caps_.eds3_color_blend_equation = eds3_feat.extendedDynamicState3ColorBlendEquation == VK_TRUE;
        dyn_caps_.eds3_color_write_mask = eds3_feat.extendedDynamicState3ColorWriteMask == VK_TRUE;
        // Intel Arc Windows drivers (101.9175) advertise extendedDynamicState3DepthClipNegativeOneToOne
        // but ignore vkCmdSetDepthClipNegativeOneToOneEXT(VK_TRUE), leaving clip Z in [0,1] and clipping
        // all z < 0 geometry (including UI & final swapchain blit) to a solid black screen.
        // NVN depth mode is a device-wide constant set once at boot, so static VkPipelineViewportDepthClipControlCreateInfoEXT
        // costs zero extra pipelines and is 100% reliable across all GPUs.
        dyn_caps_.eds3_depth_clip_neg_one = false;
        VkPhysicalDeviceExtendedDynamicState3PropertiesEXT eds3_props{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &eds3_props};
        vkGetPhysicalDeviceProperties2(gpu_, &p2);
        dyn_caps_.eds1_topo_unrestricted = eds3_props.dynamicPrimitiveTopologyUnrestricted == VK_TRUE;
    }
#endif
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    if (has_vin_dyn_ext)
        dyn_caps_.vertex_input_dynamic = vin_dyn_feat.vertexInputDynamicState == VK_TRUE;
#endif
#ifdef VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME
    if (has_subgroup_ctrl_ext && subgroup_ctrl_feat.subgroupSizeControl == VK_TRUE) {
        VkPhysicalDeviceSubgroupProperties sp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceSubgroupSizeControlPropertiesEXT scp{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES_EXT};
        sp.pNext = &scp;
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sp};
        vkGetPhysicalDeviceProperties2(gpu_, &p2);
        const bool can = scp.minSubgroupSize <= 32 && scp.maxSubgroupSize >= 32;
        const bool varies = scp.minSubgroupSize != 32 || scp.maxSubgroupSize != 32 || sp.subgroupSize != 32;
        const char *sg_env = std::getenv("DM_PC_SUBGROUP32");
        const bool want = sg_env ? (*sg_env != '0') : varies;
        if (want && can) subgroup32_stages_ = scp.requiredSubgroupSizeStages;
        max_workgroup_subgroups_ = scp.maxComputeWorkgroupSubgroups;
        std::cerr << "[PC Vulkan] subgroups: default=" << sp.subgroupSize
                  << " range=" << scp.minSubgroupSize << ".." << scp.maxSubgroupSize
                  << " max_wg=" << max_workgroup_subgroups_
                  << " subgroup32_stages=0x" << std::hex << subgroup32_stages_ << std::dec << "\n";
    }
#endif
    const auto &avail_feats = available.features;
    VkPhysicalDeviceFeatures req_feats{};
    if (avail_feats.logicOp) { req_feats.logicOp = VK_TRUE; supports_logic_op_ = true; }
    if (avail_feats.depthClamp) { req_feats.depthClamp = VK_TRUE; supports_depth_clamp_ = true; }
    if (avail_feats.fillModeNonSolid) { req_feats.fillModeNonSolid = VK_TRUE; supports_fill_non_solid_ = true; }
    if (avail_feats.samplerAnisotropy) { req_feats.samplerAnisotropy = VK_TRUE; supports_anisotropy_ = true; }
    if (avail_feats.textureCompressionASTC_LDR) { req_feats.textureCompressionASTC_LDR = VK_TRUE; supports_astc_ldr_ = true; }
    if (avail_feats.independentBlend) req_feats.independentBlend = VK_TRUE;
    if (avail_feats.drawIndirectFirstInstance) req_feats.drawIndirectFirstInstance = VK_TRUE;
    if (avail_feats.wideLines) req_feats.wideLines = VK_TRUE;
    if (avail_feats.largePoints) {
        req_feats.largePoints = VK_TRUE;
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(gpu_, &properties);
        point_size_range_ = {properties.limits.pointSizeRange[0], properties.limits.pointSizeRange[1]};
    }
    if (avail_feats.geometryShader) req_feats.geometryShader = VK_TRUE;
    if (avail_feats.multiViewport) req_feats.multiViewport = VK_TRUE;
    if (avail_feats.tessellationShader) req_feats.tessellationShader = VK_TRUE;
    if (avail_feats.imageCubeArray) req_feats.imageCubeArray = VK_TRUE;
    if (avail_feats.fragmentStoresAndAtomics) req_feats.fragmentStoresAndAtomics = VK_TRUE;
    if (avail_feats.vertexPipelineStoresAndAtomics) req_feats.vertexPipelineStoresAndAtomics = VK_TRUE;
    if (avail_feats.shaderImageGatherExtended) req_feats.shaderImageGatherExtended = VK_TRUE;
    if (avail_feats.shaderStorageImageExtendedFormats) req_feats.shaderStorageImageExtendedFormats = VK_TRUE;
    if (avail_feats.shaderStorageImageWriteWithoutFormat) req_feats.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    if (avail_feats.shaderStorageImageReadWithoutFormat) req_feats.shaderStorageImageReadWithoutFormat = VK_TRUE;
    if (avail_feats.shaderClipDistance) req_feats.shaderClipDistance = VK_TRUE;
    if (avail_feats.shaderCullDistance) req_feats.shaderCullDistance = VK_TRUE;
    if (avail_feats.dualSrcBlend) req_feats.dualSrcBlend = VK_TRUE;
    if (avail_feats.sampleRateShading) req_feats.sampleRateShading = VK_TRUE;
    if (avail_feats.multiDrawIndirect) req_feats.multiDrawIndirect = VK_TRUE;
    if (avail_feats.depthBiasClamp) {
        req_feats.depthBiasClamp = VK_TRUE;
        supports_depth_bias_clamp_ = true;
    }
    if (avail_feats.depthBounds) req_feats.depthBounds = VK_TRUE;
    if (avail_feats.shaderInt64) req_feats.shaderInt64 = VK_TRUE;
    if (avail_feats.shaderFloat64) req_feats.shaderFloat64 = VK_TRUE;
    if (avail_feats.shaderInt16) req_feats.shaderInt16 = VK_TRUE;
    if (avail_feats.textureCompressionBC) req_feats.textureCompressionBC = VK_TRUE;
    if (avail_feats.robustBufferAccess && !std::getenv("DM_PC_NO_ROBUST"))
        req_feats.robustBufferAccess = VK_TRUE;
    if (avail_feats.shaderResourceMinLod)
        req_feats.shaderResourceMinLod = VK_TRUE;
    if (avail_feats.occlusionQueryPrecise) {
        req_feats.occlusionQueryPrecise = VK_TRUE;
        supports_occlusion_query_precise_ = true;
    }

    present_family_ = queue_family_;
    uint32_t present_queue_index = 0;
#ifdef INKYPAINT_PC_WINDOW
    if (surface_ && !config_.prewarm_frames && !std::getenv("DM_PC_NO_ASYNC_SUBMIT") &&
        !std::getenv("DM_PC_NO_ASYNC_PRESENT") && !std::getenv("DM_PC_SHARED_PRESENT_QUEUE")) {
        uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu_, &count, families.data());
        if (families[queue_family_].queueCount > 1) {
            present_queue_index = 1;
        } else {
            for (uint32_t family = 0; family < count; ++family) {
                if (family == queue_family_ || !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
                    continue;
                VkBool32 supported = VK_FALSE;
                if (vkGetPhysicalDeviceSurfaceSupportKHR(gpu_, family, surface_, &supported) == VK_SUCCESS &&
                    supported) {
                    present_family_ = family;
                    break;
                }
            }
        }
    }
#endif
    const std::array<float, 2> priorities{1.0f, 1.0f};
    std::array queue_infos{
        VkDeviceQueueCreateInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},
        VkDeviceQueueCreateInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},
    };
    queue_infos[0].queueFamilyIndex = queue_family_;
    queue_infos[0].queueCount = present_queue_index + 1;
    queue_infos[0].pQueuePriorities = priorities.data();
    queue_infos[1].queueFamilyIndex = present_family_;
    queue_infos[1].queueCount = 1;
    queue_infos[1].pQueuePriorities = priorities.data();

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = present_family_ == queue_family_ ? 1u : 2u;
    dci.pQueueCreateInfos = queue_infos.data();
    dci.enabledExtensionCount = static_cast<uint32_t>(enabled_dev_exts.size());
    dci.ppEnabledExtensionNames = enabled_dev_exts.data();
    dci.pEnabledFeatures = &req_feats;
    dci.pNext = available.pNext;
    vk_check(vkCreateDevice(gpu_, &dci, nullptr, &device_), "vkCreateDevice");
    vkGetPhysicalDeviceMemoryProperties(gpu_, &memory_properties_);
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
    vkGetDeviceQueue(device_, present_family_, present_queue_index, &present_queue_);
    if (present_queue_ != queue_)
        std::cerr << "[PC Vulkan] separate present queue family=" << present_family_
                  << " index=" << present_queue_index << '\n';
#ifdef VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME
    if (supports_depth_bias_control_) {
        pfn_cmd_set_depth_bias2_ = reinterpret_cast<PFN_vkCmdSetDepthBias2EXT>(
            vkGetDeviceProcAddr(device_, "vkCmdSetDepthBias2EXT"));
        if (!pfn_cmd_set_depth_bias2_) {
            supports_depth_bias_control_ = false;
            supports_depth_bias_unorm_ = false;
        }
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME
    if (dyn_caps_.eds1) {
        pfn_cmd_set_cull_mode_ = reinterpret_cast<PFN_vkCmdSetCullModeEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetCullModeEXT"));
        pfn_cmd_set_front_face_ = reinterpret_cast<PFN_vkCmdSetFrontFaceEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetFrontFaceEXT"));
        pfn_cmd_set_primitive_topology_ = reinterpret_cast<PFN_vkCmdSetPrimitiveTopologyEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetPrimitiveTopologyEXT"));
        pfn_cmd_set_depth_test_enable_ = reinterpret_cast<PFN_vkCmdSetDepthTestEnableEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetDepthTestEnableEXT"));
        pfn_cmd_set_depth_write_enable_ = reinterpret_cast<PFN_vkCmdSetDepthWriteEnableEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetDepthWriteEnableEXT"));
        pfn_cmd_set_depth_compare_op_ = reinterpret_cast<PFN_vkCmdSetDepthCompareOpEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetDepthCompareOpEXT"));
        pfn_cmd_set_stencil_test_enable_ = reinterpret_cast<PFN_vkCmdSetStencilTestEnableEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetStencilTestEnableEXT"));
        pfn_cmd_set_stencil_op_ = reinterpret_cast<PFN_vkCmdSetStencilOpEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetStencilOpEXT"));
        if (!pfn_cmd_set_cull_mode_ || !pfn_cmd_set_front_face_ || !pfn_cmd_set_primitive_topology_ ||
            !pfn_cmd_set_depth_test_enable_ || !pfn_cmd_set_depth_write_enable_ ||
            !pfn_cmd_set_depth_compare_op_ || !pfn_cmd_set_stencil_test_enable_ || !pfn_cmd_set_stencil_op_)
            dyn_caps_.eds1 = false;
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME
    if (dyn_caps_.eds2) {
        pfn_cmd_set_rasterizer_discard_enable_ = reinterpret_cast<PFN_vkCmdSetRasterizerDiscardEnableEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetRasterizerDiscardEnableEXT"));
        pfn_cmd_set_depth_bias_enable_ = reinterpret_cast<PFN_vkCmdSetDepthBiasEnableEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetDepthBiasEnableEXT"));
        pfn_cmd_set_primitive_restart_enable_ = reinterpret_cast<PFN_vkCmdSetPrimitiveRestartEnableEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetPrimitiveRestartEnableEXT"));
        if (!pfn_cmd_set_rasterizer_discard_enable_ || !pfn_cmd_set_depth_bias_enable_ || !pfn_cmd_set_primitive_restart_enable_)
            dyn_caps_.eds2 = false;
    }
    if (dyn_caps_.eds2_logic_op) {
        pfn_cmd_set_logic_op_ = reinterpret_cast<PFN_vkCmdSetLogicOpEXT>(vkGetDeviceProcAddr(device_, "vkCmdSetLogicOpEXT"));
        if (!pfn_cmd_set_logic_op_) dyn_caps_.eds2_logic_op = false;
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    auto load_eds3 = [&](bool &flag, auto &pfn, const char *name) {
        if (!flag) return;
        pfn = reinterpret_cast<std::remove_reference_t<decltype(pfn)>>(vkGetDeviceProcAddr(device_, name));
        if (!pfn) flag = false;
    };
    load_eds3(dyn_caps_.eds3_depth_clamp, pfn_cmd_set_depth_clamp_enable_, "vkCmdSetDepthClampEnableEXT");
    load_eds3(dyn_caps_.eds3_polygon_mode, pfn_cmd_set_polygon_mode_, "vkCmdSetPolygonModeEXT");
    load_eds3(dyn_caps_.eds3_alpha_to_coverage, pfn_cmd_set_alpha_to_coverage_enable_, "vkCmdSetAlphaToCoverageEnableEXT");
    load_eds3(dyn_caps_.eds3_logic_op_enable, pfn_cmd_set_logic_op_enable_, "vkCmdSetLogicOpEnableEXT");
    load_eds3(dyn_caps_.eds3_color_blend_enable, pfn_cmd_set_color_blend_enable_, "vkCmdSetColorBlendEnableEXT");
    load_eds3(dyn_caps_.eds3_color_blend_equation, pfn_cmd_set_color_blend_equation_, "vkCmdSetColorBlendEquationEXT");
    load_eds3(dyn_caps_.eds3_color_write_mask, pfn_cmd_set_color_write_mask_, "vkCmdSetColorWriteMaskEXT");
    load_eds3(dyn_caps_.eds3_depth_clip_neg_one, pfn_cmd_set_depth_clip_neg_one_, "vkCmdSetDepthClipNegativeOneToOneEXT");
    if (!supports_depth_clamp_) dyn_caps_.eds3_depth_clamp = false;
    if (!supports_fill_non_solid_) dyn_caps_.eds3_polygon_mode = false;
    if (!supports_logic_op_) { dyn_caps_.eds2_logic_op = false; dyn_caps_.eds3_logic_op_enable = false; }
    if (!supports_depth_clip_control_) dyn_caps_.eds3_depth_clip_neg_one = false;
#endif
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    if (dyn_caps_.vertex_input_dynamic) {
        pfn_cmd_set_vertex_input_ = reinterpret_cast<PFN_vkCmdSetVertexInputEXT>(
            vkGetDeviceProcAddr(device_, "vkCmdSetVertexInputEXT"));
        if (!pfn_cmd_set_vertex_input_) dyn_caps_.vertex_input_dynamic = false;
    }
#endif
    all_eds_dynamic_ =
        dyn_caps_.eds1 && dyn_caps_.eds2 && dyn_caps_.eds2_logic_op &&
        dyn_caps_.eds3_depth_clamp && dyn_caps_.eds3_polygon_mode &&
        dyn_caps_.eds3_alpha_to_coverage && dyn_caps_.eds3_logic_op_enable &&
        dyn_caps_.eds3_color_blend_enable && dyn_caps_.eds3_color_blend_equation &&
        dyn_caps_.eds3_color_write_mask && dyn_caps_.vertex_input_dynamic;
    std::memset(&pipe_key_scratch_, 0, sizeof pipe_key_scratch_);
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
    if (supports_device_fault_) {
        pfn_get_device_fault_info_ = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(
            vkGetDeviceProcAddr(device_, "vkGetDeviceFaultInfoEXT"));
        if (!pfn_get_device_fault_info_) supports_device_fault_ = false;
    }
#endif
    vertex_fmt_supported_.fill(0);
    for (uint32_t f = 0; f < vertex_fmt_supported_.size(); ++f) {
        const VkFormat vf = pc_nvn_vertex_format(f);
        if (vf == VK_FORMAT_UNDEFINED) continue;
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(gpu_, vf, &fp);
        if (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)
            vertex_fmt_supported_[f] = 1;
    }
    {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(gpu_, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
        supports_d24_s8_ = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
        fp = {};
        vkGetPhysicalDeviceFormatProperties(gpu_, VK_FORMAT_X8_D24_UNORM_PACK32, &fp);
        supports_x8_d24_ = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    }
    const char *load_clear = std::getenv("DM_PC_DEPTH_LOAD_CLEAR");
    use_depth_load_clear_ = amd_clear_draw_ || (load_clear && *load_clear && std::strcmp(load_clear, "0") != 0);
    if (const char *sbr = std::getenv("DM_PC_STAGED_BLOCK_RT"); sbr && *sbr)
        amd_staged_block_rt_ = (std::strcmp(sbr, "0") != 0);
    std::cerr << "[PC Vulkan] vendor=0x" << std::hex << vendor_id_
              << " device=0x" << device_id << " driver_version=0x" << driver_version << std::dec
              << " driver_id=" << driver_props.driverID << " driver=\"" << driver_props.driverName << "\""
              << " amd_windows_safe_mode=" << amd_windows_
              << " amd_clear_draw=" << amd_clear_draw_
              << " amd_serial_pipeline_builds=" << amd_serial_pipeline_builds_
              << " amd_bc_upload_per_layer=" << amd_split_bc_uploads_
              << " amd_staged_block_rt=" << amd_staged_block_rt_
              << " amd_static_alpha_to_coverage=" << static_alpha_to_coverage
              << " amd_bitwise_nan_guard=" << bitwise_nan_guard
              << " amd_gather_subpixel_offset=" << gather_subpixel_offset
              << " host_import=" << supports_external_memory_host_
              << " d24_s8=" << supports_d24_s8_
              << " depth_load_clear=" << use_depth_load_clear_ << "\n";
    std::cerr << "[PC Vulkan] dynamic state: EDS1=" << dyn_caps_.eds1
              << " EDS2=" << dyn_caps_.eds2
              << " EDS3(blend=" << (dyn_caps_.eds3_color_blend_enable && dyn_caps_.eds3_color_blend_equation && dyn_caps_.eds3_color_write_mask)
              << ",poly=" << dyn_caps_.eds3_polygon_mode
              << ",clamp=" << dyn_caps_.eds3_depth_clamp
              << ",neg1=" << dyn_caps_.eds3_depth_clip_neg_one
              << ") DYN_VIN=" << dyn_caps_.vertex_input_dynamic
              << " GPL=" << supports_graphics_libraries_
              << " robust=" << (supports_robustness2_ ? 2 : (req_feats.robustBufferAccess ? 1 : 0))
              << " fault=" << supports_device_fault_
              << " async=" << config_.async_pipelines
              << " async_skip=" << async_skip_draws_ << "\n";
#ifdef VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME
    if (supports_external_memory_host_) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hprops{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &hprops;
        vkGetPhysicalDeviceProperties2(gpu_, &p2);
        host_mem_align_ = std::max<VkDeviceSize>(hprops.minImportedHostPointerAlignment, 0x1000);
        pfn_get_host_ptr_props_ = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
            vkGetDeviceProcAddr(device_, "vkGetMemoryHostPointerPropertiesEXT"));
        if (!pfn_get_host_ptr_props_) supports_external_memory_host_ = false;
    }
#endif

    // Longshot RX_VK_MIRROR: on discrete GPUs, mirror read-only host-imported NVN buffer pools
    // into DEVICE_LOCAL GDDR6 VRAM so vertex/index/UBO fetches run at full VRAM bandwidth instead
    // of over PCIe, syncing only CPU-written 4 KB pages via GetWriteWatch (or explicit flushes).
    if (is_discrete_gpu_ && (supports_external_memory_host_ || is_radv_) && !std::getenv("DM_PC_NO_VRAM_MIRROR")) {
        uint64_t vram_bytes = 0;
        for (uint32_t hi = 0; hi < memory_properties_.memoryHeapCount; ++hi) {
            if (memory_properties_.memoryHeaps[hi].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                vram_bytes += memory_properties_.memoryHeaps[hi].size;
        }
        if (vram_bytes <= (4500ull << 20))
            mirror_budget_bytes_ = std::min<uint64_t>(vram_bytes / 8, 256ull << 20);
        else if (vram_bytes <= (6500ull << 20))
            mirror_budget_bytes_ = std::min<uint64_t>(vram_bytes / 3, 1700ull << 20);
        else
            mirror_budget_bytes_ = std::min<uint64_t>(vram_bytes / 4, 2048ull << 20);
        if (mirror_budget_bytes_ >= (64ull << 20)) {
            mirror_enabled_ = true;
            std::cerr << "[PC Vulkan] VRAM buffer mirroring enabled (vram=" << (vram_bytes >> 20)
                      << "MB, budget=" << (mirror_budget_bytes_ >> 20)
                      << "MB, write_watch=" << (horizon_.arena.has_write_watch() ? 1 : 0) << ")\n";
        }
    }

#ifdef VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME
    if (supports_push_descriptor_) {
        VkPhysicalDevicePushDescriptorPropertiesKHR pdp{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &pdp;
        vkGetPhysicalDeviceProperties2(gpu_, &p2);
        max_push_descriptors_ = pdp.maxPushDescriptors;
        pfn_cmd_push_descriptor_set_ = reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(
            vkGetDeviceProcAddr(device_, "vkCmdPushDescriptorSetKHR"));
        if (!pfn_cmd_push_descriptor_set_ || !max_push_descriptors_) {
            supports_push_descriptor_ = false;
            max_push_descriptors_ = 0;
        }
    }
#endif

    shader_lib_.init(gpu_, device_, config_.shader_dir, config_.pipeline_cache_path,
                     supports_push_descriptor_, max_push_descriptors_, max_dynamic_ubos_,
                     bitwise_nan_guard, gather_subpixel_offset, float_controls_f32,
                     horizon_.fragment_zero_w);
    sampler_cache_.init(device_, max_anisotropy_, supports_anisotropy_,
                        config_.anisotropy_override, config_.texture_lod_bias, max_lod_bias_);

#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
    init_gpu_markers();
#endif

    // Dedicated one-shot command buffer for lazy VRAM pool initial uploads (never interrupts active render passes).
    {
        VkCommandPoolCreateInfo ucp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ucp.queueFamilyIndex = queue_family_;
        ucp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        vk_check(vkCreateCommandPool(device_, &ucp, nullptr, &upload_cmd_pool_), "create upload cmd pool");
        VkCommandBufferAllocateInfo uca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        uca.commandPool = upload_cmd_pool_;
        uca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        uca.commandBufferCount = 1;
        vk_check(vkAllocateCommandBuffers(device_, &uca, &upload_cmd_), "alloc upload cmd");
        VkFenceCreateInfo ufi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vk_check(vkCreateFence(device_, &ufi, nullptr, &upload_fence_), "create upload fence");
    }

    dummy_ubo_ = create_buffer(65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    std::memset(dummy_ubo_.mapped, 0, 65536);

    // Static DMSH_SBLEN_BANK UBO ([0, 0x3fffffff] per storage slot) so draws never allocate staging for it.
    {
        constexpr VkDeviceSize LenBytes = DMSH_SBLEN_SLOTS * 8u;
        sblen_ubo_ = create_buffer(std::max<VkDeviceSize>(LenBytes, 256), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
        auto *u = static_cast<uint32_t *>(sblen_ubo_.mapped);
        for (uint32_t r = 0; r < DMSH_SBLEN_SLOTS; ++r) {
            u[2 * r + 0] = 0u;
            u[2 * r + 1] = 0x3fffffffu;
        }
    }

    // Ryujinx SupportBuffer (slot 25): render_scale[0..72] = 1.0f at byte offset 192 (stride 16).
    // Without render_scale = 1.0f, fragment shaders divide gl_FragCoord by 0 -> NaN / black screen.
    support_ubo_ = create_buffer(65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    std::memset(support_ubo_.mapped, 0, 65536);
    {
        auto *sb = static_cast<uint8_t *>(support_ubo_.mapped);
        const float vp_inv[4] = {1.0f / 1280.0f, 1.0f / 720.0f, 0.0f, 0.0f};
        const float vp_sz[4] = {1280.0f, 720.0f, 1.0f, 0.0f};
        std::memcpy(sb + 144, vp_inv, sizeof vp_inv);
        std::memcpy(sb + 160, vp_sz, sizeof vp_sz);
        const float one = 1.0f;
        for (int i = 0; i < 73; ++i) std::memcpy(sb + 192 + 16 * i, &one, sizeof one);
    }

    // 1x1 black fallback texture for unbound shader slots.
    {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = VK_FORMAT_R8G8B8A8_UNORM;
        ii.extent = {1, 1, 1};
        ii.mipLevels = 1;
        ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        vk_check(vkCreateImage(device_, &ii, nullptr, &dummy_texture_.image), "create dummy image");
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device_, dummy_texture_.image, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vk_check(vkAllocateMemory(device_, &ai, nullptr, &dummy_texture_.memory), "alloc dummy image");
        vk_check(vkBindImageMemory(device_, dummy_texture_.image, dummy_texture_.memory, 0), "bind dummy image");
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = dummy_texture_.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = VK_FORMAT_R8G8B8A8_UNORM;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk_check(vkCreateImageView(device_, &vi, nullptr, &dummy_texture_.view), "create dummy view");
        dummy_texture_.vk_format = VK_FORMAT_R8G8B8A8_UNORM;
        dummy_texture_.width = dummy_texture_.height = 1;
    }

    // Initialize 3-frames-in-flight ring.
    for (auto &slot : frames_) {
        VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cp.queueFamilyIndex = queue_family_;
        cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        vk_check(vkCreateCommandPool(device_, &cp, nullptr, &slot.cmd_pool), "create frame command pool");

        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ca.commandPool = slot.cmd_pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = MaxSubmitParts;
        vk_check(vkAllocateCommandBuffers(device_, &ca, slot.part_cmds.data()), "allocate frame command buffers");
        slot.cmd = slot.part_cmds[0];

        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vk_check(vkCreateFence(device_, &fi, nullptr, &slot.fence), "create frame fence");

        VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qp.queryType = VK_QUERY_TYPE_OCCLUSION;
        qp.queryCount = OccQueriesPerSlot;
        vk_check(vkCreateQueryPool(device_, &qp, nullptr, &slot.occ_pool), "create occlusion query pool");

        VkQueryPoolCreateInfo tsp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        tsp.queryType = VK_QUERY_TYPE_TIMESTAMP;
        tsp.queryCount = MaxSubmitParts * 2;
        if (timestamp_period_ns_ > 0.0f)
            vkCreateQueryPool(device_, &tsp, nullptr, &slot.ts_pool);

        slot.desc_pool = create_descriptor_pool();

        slot.staging = create_buffer(StagingRingBytes,
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    }

    // Transition dummy texture once into GENERAL and pre-reset all occlusion query pools so
    // submissions only reset queries they actually use.
    {
        auto &slot = frames_[0];
        vk_check(vkResetFences(device_, 1, &slot.fence), "reset init fence");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "begin dummy init");
        transition_image(slot.cmd, dummy_texture_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        // Clear it: an image created without a clear holds undefined contents, and any slot whose
        // descriptor cannot be resolved samples this one, so undefined bytes showed up as whole
        // surfaces in arbitrary colours. All-zero is what an unbound NVN slot reads (the Mac host's
        // dummy textures are created shared and written as zeros).
        {
            VkClearColorValue zero{};
            VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(slot.cmd, dummy_texture_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &zero, 1, &rng);
        }
        transition_image(slot.cmd, dummy_texture_, VK_IMAGE_LAYOUT_GENERAL);
        for (auto &fs : frames_) {
            if (fs.occ_pool) vkCmdResetQueryPool(slot.cmd, fs.occ_pool, 0, OccQueriesPerSlot);
            fs.occ_used = 0;
        }
        vk_check(vkEndCommandBuffer(slot.cmd), "end dummy init");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &slot.cmd;
        vk_check(submit_graphics(si, slot.fence), "submit dummy init");
        vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait dummy init");
    }

#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
    if (mac_window_) init_window_swapchain();
#else
    if (glfw_window_) init_window_swapchain();
#endif
#endif
}

#if defined(VK_EXT_DEVICE_FAULT_EXTENSION_NAME) && defined(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)
void VulkanNvnEngine::log_fault_bindings(const VkDeviceFaultAddressInfoEXT &fault) {
    if (!address_binding_messenger_) return;
    const uint64_t page_mask = std::max<uint64_t>(fault.addressPrecision, 1) - 1;
    const uint64_t first = fault.reportedAddress & ~page_mask;
    const uint64_t last = fault.reportedAddress | page_mask;
    std::lock_guard lock(address_binding_mutex_);
    auto describe = [&](const char *relation, const AddressBindingEvent &event, uint64_t gap) {
        std::cerr << "[PC Vulkan]   " << relation
                  << (event.operation == VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT ? " bind" : " unbind")
                  << " type=" << event.type << " object=0x" << std::hex << event.object
                  << " base=0x" << event.base << " size=0x" << event.size << " gap=0x" << gap;
        auto is_buffer = [&](const BufferAlloc &buf) {
            return (event.type == VK_OBJECT_TYPE_BUFFER && event.object == reinterpret_cast<uintptr_t>(buf.buffer)) ||
                   (event.type == VK_OBJECT_TYPE_DEVICE_MEMORY && event.object == reinterpret_cast<uintptr_t>(buf.memory));
        };
        for (const auto &[storage, pool] : pools_by_storage_) {
            if (is_buffer(pool.gpu))
                std::cerr << " pool=0x" << storage << " imported=" << pool.host_imported;
            if (is_buffer(pool.mirror))
                std::cerr << " mirror_of=0x" << storage;
        }
        for (const auto &[key, tex] : textures_) {
            if ((event.type == VK_OBJECT_TYPE_IMAGE && event.object == reinterpret_cast<uintptr_t>(tex.image)) ||
                (event.type == VK_OBJECT_TYPE_DEVICE_MEMORY && event.object == reinterpret_cast<uintptr_t>(tex.memory))) {
                std::cerr << " texture=0x" << tex.guest_address << " format=" << std::dec << tex.vk_format
                          << " extent=" << tex.width << 'x' << tex.height
                          << " lvls=" << tex.levels << " alloc=0x" << std::hex << tex.allocation_bytes;
            }
        }
        for (const auto &[src_ptr, snap] : feedback_snapshots_) {
            const auto &tex = snap.texture;
            if ((event.type == VK_OBJECT_TYPE_IMAGE && event.object == reinterpret_cast<uintptr_t>(tex.image)) ||
                (event.type == VK_OBJECT_TYPE_DEVICE_MEMORY && event.object == reinterpret_cast<uintptr_t>(tex.memory))) {
                std::cerr << " snapshot_of=0x" << (src_ptr ? src_ptr->guest_address : 0ull)
                          << " format=" << std::dec << tex.vk_format
                          << " extent=" << tex.width << 'x' << tex.height
                          << " lvls=" << tex.levels << " alloc=0x" << std::hex << tex.allocation_bytes;
            }
        }
        std::cerr << std::dec << '\n';
    };
    const AddressBindingEvent *below = nullptr;
    const AddressBindingEvent *above = nullptr;
    uint64_t below_gap = UINT64_MAX, above_gap = UINT64_MAX;
    size_t matches = 0;
    const size_t count = std::min(address_binding_count_, address_binding_events_.size());
    std::vector<const AddressBindingEvent *> nearby;
    for (size_t i = 0; i < count; ++i) {
        const auto &event = address_binding_events_[(address_binding_count_ - 1 - i) % address_binding_events_.size()];
        if (!event.size) continue;
        const uint64_t end = event.base + event.size;
        if ((end >= first && event.base <= last + (2ull << 20)) ||
            (event.base <= first && first - event.base <= (16ull << 20))) {
            if (nearby.size() < 24) nearby.push_back(&event);
        }
        if (event.base > last) {
            const uint64_t gap = event.base - last;
            if (gap < above_gap) { above_gap = gap; above = &event; }
        } else if (event.base < first && first - event.base >= event.size) {
            const uint64_t gap = first - event.base - event.size;
            if (gap < below_gap) { below_gap = gap; below = &event; }
        } else {
            describe("overlap", event, 0);
            if (++matches == 8) break;
        }
    }
    if (!matches) {
        std::cerr << "[PC Vulkan]   no recent binding overlaps the fault address\n";
        if (below) describe("nearest lower", *below, below_gap);
        if (above) describe("nearest upper", *above, above_gap);
        std::sort(nearby.begin(), nearby.end(), [](const auto *a, const auto *b) { return a->base < b->base; });
        for (const auto *ev : nearby) describe("nearby", *ev, 0);
    }
}
#endif

// A small per-thread record of the NVN operations the replay reached, for the Windows crash
// handler: a driver that faults while recording a command names the operation that reached it.
// Thread local, because a fault on one thread must not name another thread's work.
namespace {
struct ReplayTrace {
    std::array<uint32_t, 24> ops{};
    std::array<uint32_t, 24> sizes{};
    uint32_t count = 0, next = 0;
};
thread_local ReplayTrace replay_trace;
} // namespace

void trace_replay_op(uint32_t op, uint32_t size) {
    auto &trace = replay_trace;
    trace.ops[trace.next] = op;
    trace.sizes[trace.next] = size;
    trace.next = (trace.next + 1) % static_cast<uint32_t>(trace.ops.size());
    trace.count = std::min<uint32_t>(trace.count + 1, static_cast<uint32_t>(trace.ops.size()));
}

size_t last_replay_ops(uint32_t *ops, uint32_t *sizes, size_t cap) {
    const auto &trace = replay_trace;
    const auto n = std::min(cap, static_cast<size_t>(trace.count));
    for (size_t i = 0; i < n; ++i) {
        // Oldest first: the newest record is the one the driver was recording.
        const auto idx = (trace.next + trace.ops.size() - n + i) % trace.ops.size();
        ops[i] = trace.ops[idx];
        if (sizes) sizes[i] = trace.sizes[idx];
    }
    return n;
}

namespace {
// A texture whose writes the log follows (DM_PC_WATCH_TEX=0x...), so a GPU fault just past an
// image names the last command that targeted it. One line per operation, in submission order.
bool watched_tex(uint64_t guest_address) {
    static const uint64_t watched = [] {
        const char *env = std::getenv("DM_PC_WATCH_TEX");
        return env && *env ? std::strtoull(env, nullptr, 0) : 0ull;
    }();
    return watched && guest_address == watched;
}

void watch_tex(const char *op, uint64_t guest_address, int64_t a = 0, int64_t b = 0,
               int64_t c = 0, int64_t d = 0) {
    if (!watched_tex(guest_address)) return;
    std::cerr << "[WATCH] " << op << " tex=0x" << std::hex << guest_address << std::dec
              << ' ' << a << ',' << b << ' ' << c << 'x' << d << '\n';
}
} // namespace

// The breadcrumb buffer holds one u32 marker per recorded operation. Markers are written on the
// GPU, so after a device loss the highest value names the last command the GPU reached, while the
// engine's own log names every command it recorded: the difference is where the fault sits.
void VulkanNvnEngine::init_gpu_markers() {
#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
    if (!std::getenv("DM_PC_GPU_MARKERS")) return;
    pfn_cmd_write_buffer_marker_ = reinterpret_cast<PFN_vkCmdWriteBufferMarkerAMD>(
        vkGetDeviceProcAddr(device_, "vkCmdWriteBufferMarkerAMD"));
    if (!pfn_cmd_write_buffer_marker_) return;
    gpu_markers_ = create_buffer(262144, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    if (!gpu_markers_.buffer) return;
    has_gpu_markers_ = true;
    gpu_marker_ops_.reserve(4096);
    std::cerr << "[PC Vulkan] GPU breadcrumbs on (VK_AMD_buffer_marker), DM_PC_GPU_MARKERS\n";
#endif
}

void VulkanNvnEngine::gpu_marker(VkCommandBuffer cmd, const char *op) {
#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
    if (!has_gpu_markers_ || !cmd) return;
    constexpr uint32_t kMaxOps = 65532;
    if (gpu_marker_count_ >= kMaxOps) return;
    const uint32_t index = gpu_marker_count_;
    ++gpu_marker_count_;
    // The ring index cycles at the end, so the report reads the newest span that still exists.
    gpu_marker_next_ = gpu_marker_count_;
    if (index >= gpu_marker_ops_.size()) gpu_marker_ops_.push_back(op);
    else gpu_marker_ops_[index] = op;
    pfn_cmd_write_buffer_marker_(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, gpu_markers_.buffer, 4 * index, index);
#endif
}

void VulkanNvnEngine::report_gpu_markers() {
#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
    if (!has_gpu_markers_ || !gpu_markers_.mapped) return;
    auto read = [&](uint32_t index) -> uint32_t {
        uint32_t value = 0;
        std::memcpy(&value, static_cast<const uint8_t *>(gpu_markers_.mapped) + 4 * index, 4);
        return value;
    };
    const uint32_t slot_count = static_cast<uint32_t>(gpu_marker_ops_.size());
    // Markers are written at bottom of pipe, so a marker's presence means every command before it
    // completed. The first missing marker is where the GPU stopped; the recorded operations after
    // it are the ones that were in flight when it died.
    uint32_t reached = 0;
    for (uint32_t i = 0; i < gpu_marker_count_; ++i) {
        if (read(i) == i) reached = i + 1;
        else break;
    }
    std::cerr << "[PC Vulkan] GPU breadcrumbs: " << reached << " of " << gpu_marker_count_
              << " recorded operations completed\n";
    const uint32_t last = reached ? reached - 1 : 0;
    std::cerr << "[PC Vulkan]   last completed marker[" << last << "] " << gpu_marker_ops_[last] << '\n';
    for (uint32_t i = 0; i < 10 && i <= last; ++i) {
        const uint32_t index = last - i;
        std::cerr << "[PC Vulkan]   before marker[" << index << "] " << gpu_marker_ops_[index] << '\n';
    }
    for (uint32_t i = 0; i < 8 && reached + i < gpu_marker_count_; ++i) {
        const uint32_t index = reached + i;
        if (index >= slot_count) break;
        std::cerr << "[PC Vulkan]   then marker[" << index << "] " << gpu_marker_ops_[index] << '\n';
    }
#endif
}

void VulkanNvnEngine::log_device_fault(const char *what) {
    device_lost_ = true;
    if (fault_logged_.exchange(true)) return;
    shader_lib_.discard_pipeline_cache_on_device_lost();
    std::cerr << "[PC Vulkan] DEVICE LOST at '" << (what ? what : "?")
              << "' (submit=" << submit_epoch_
              << ", part=" << part_idx_ + 1
              << ", draws=" << stats_.draws
              << ", dispatches=" << stats_.dispatches
              << ", pipelines=" << stats_.pipelines_compiled
              << ", mir=" << (mirror_bytes_used_ >> 20) << "MB(" << mirror_pool_count_ << '/' << mirror_demoted_count_ << ')'
              << ", last_vs=" << (last_draw_vs_ ? last_draw_vs_->key : "-")
              << ", last_fs=" << (last_draw_fs_ ? last_draw_fs_->key : "-")
              << ", last_cs=" << (last_dispatch_cs_ ? last_dispatch_cs_->key : "-")
              << ")\n";
    report_gpu_markers();
    if (active_slot_) {
        std::cerr << "[PC Vulkan] last render targets:";
        for (uint32_t i = 0; i < active_color_count_; ++i) {
            if (const auto *texture = active_color_[i])
                std::cerr << " c" << i << "=0x" << std::hex << texture->guest_address << std::dec
                          << "(format=" << active_color_formats_[i] << ", image=" << texture->width << 'x'
                          << texture->height << ", levels=" << texture->levels << ", level=" << active_rt_level_
                          << ", fb=" << active_rt_extent_.width << 'x' << active_rt_extent_.height << ')';
        }
        if (active_depth_)
            std::cerr << " depth=0x" << std::hex << active_depth_->guest_address << std::dec
                      << "(format=" << active_depth_format_ << ')';
        std::cerr << '\n';
    }
    log_memory_budget("device lost");
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
    if (supports_device_fault_ && pfn_get_device_fault_info_ && device_) {
        VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
        VkResult fr = pfn_get_device_fault_info_(device_, &counts, nullptr);
        if (fr == VK_SUCCESS || fr == VK_INCOMPLETE) {
            std::vector<VkDeviceFaultAddressInfoEXT> addrs(counts.addressInfoCount);
            std::vector<VkDeviceFaultVendorInfoEXT> vends(counts.vendorInfoCount);
            VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
            info.pAddressInfos = addrs.empty() ? nullptr : addrs.data();
            info.pVendorInfos = vends.empty() ? nullptr : vends.data();
            counts.vendorBinarySize = 0;
            fr = pfn_get_device_fault_info_(device_, &counts, &info);
            if (fr == VK_SUCCESS || fr == VK_INCOMPLETE) {
                info.description[VK_MAX_DESCRIPTION_SIZE - 1] = '\0';
                std::cerr << "[PC Vulkan] VK_EXT_device_fault: desc=\"" << info.description
                          << "\" addrs=" << counts.addressInfoCount
                          << " vendor=" << counts.vendorInfoCount << "\n";
                for (uint32_t i = 0; i < counts.addressInfoCount; ++i) {
                    std::cerr << "[PC Vulkan]   fault_addr[" << i << "] type=" << int(addrs[i].addressType)
                              << " addr=0x" << std::hex << addrs[i].reportedAddress
                              << " prec=0x" << addrs[i].addressPrecision << std::dec << "\n";
#ifdef VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME
                    log_fault_bindings(addrs[i]);
#endif
                }
                for (uint32_t i = 0; i < counts.vendorInfoCount; ++i) {
                    vends[i].description[VK_MAX_DESCRIPTION_SIZE - 1] = '\0';
                    std::cerr << "[PC Vulkan]   fault_vendor[" << i << "] code=0x" << std::hex
                              << vends[i].vendorFaultCode << " data=0x" << vends[i].vendorFaultData
                              << std::dec << " desc=\"" << vends[i].description << "\"\n";
                }
            } else {
                std::cerr << "[PC Vulkan] vkGetDeviceFaultInfoEXT(info) returned VkResult " << fr << "\n";
            }
        } else {
            std::cerr << "[PC Vulkan] vkGetDeviceFaultInfoEXT(counts) returned VkResult " << fr << "\n";
        }
    }
#endif
    std::cerr.flush();
}

void VulkanNvnEngine::vk_check_dev(VkResult res, const char *what) {
    if (res == VK_ERROR_DEVICE_LOST) log_device_fault(what);
    vk_check(res, what, &device_lost_);
}

void VulkanNvnEngine::destroy_vulkan() {
    if (submit_worker_.joinable()) {
        {
            std::lock_guard qlock(submit_q_mutex_);
            submit_worker_stop_ = true;
        }
        submit_q_cv_.notify_all();
        submit_worker_.join();
        submit_queue_.clear();
        submit_buf_pool_.clear();
    }
#ifdef INKYPAINT_PC_WINDOW
    stop_present_worker();
#endif
    if (device_) {
        {
            std::lock_guard plock(pipeline_work_mutex_);
            pipeline_workers_stop_ = true;
        }
        pipeline_work_ready_.notify_all();
        for (auto &w : pipeline_workers_) {
            if (w.joinable()) w.join();
        }
        pipeline_workers_.clear();
        for (auto &[key, pending] : pending_pipelines_) {
            if (pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                try {
                    if (const auto result = pending.get(); result.pipeline) {
                        record_pipeline_creation(result.elapsed, result.feedback);
                        vkDestroyPipeline(device_, result.pipeline, nullptr);
                    }
                } catch (const std::exception &) {} // A failed compilation has no pipeline to release.
            }
        }
        pending_pipelines_.clear();
        for (auto &[mod, pending] : pending_compute_pipelines_) {
            if (pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                try {
                    if (const auto result = pending.get(); result.pipeline) {
                        record_pipeline_creation(result.elapsed, result.feedback);
                        vkDestroyPipeline(device_, result.pipeline, nullptr);
                    }
                } catch (const std::exception &) {}
            }
        }
        pending_compute_pipelines_.clear();
        pipeline_work_.clear();
        wait_device_idle();
        perf_overlay_.destroy(device_);
    notice_overlay_.destroy(device_);
        game_overlay_.destroy(device_);
#ifdef INKYPAINT_PC_WINDOW
        destroy_swapchain();
        for (const auto &slot : present_slots_) {
            if (slot.acquire_sem) vkDestroySemaphore(device_, slot.acquire_sem, nullptr);
            if (slot.fence) vkDestroyFence(device_, slot.fence, nullptr);
        }
        if (present_cmd_pool_) vkDestroyCommandPool(device_, present_cmd_pool_, nullptr);
#endif
        destroy_buffer(readback_);
        for (auto &[k, fb] : framebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
        for (auto &[k, rp] : render_passes_) vkDestroyRenderPass(device_, rp, nullptr);
        for (auto &[k, p] : graphics_pipelines_) vkDestroyPipeline(device_, p, nullptr);
        last_graphics_pipeline_ = nullptr;
        pipe_hot_cache_.fill({});
        for (auto &[k, p] : clear_pipelines_) vkDestroyPipeline(device_, p, nullptr);
        clear_pipelines_.clear();
        for (auto &m : clear_fs_modules_) {
            if (m) vkDestroyShaderModule(device_, m, nullptr);
            m = VK_NULL_HANDLE;
        }
        if (clear_vs_module_) { vkDestroyShaderModule(device_, clear_vs_module_, nullptr); clear_vs_module_ = VK_NULL_HANDLE; }
        if (clear_pipe_layout_) { vkDestroyPipelineLayout(device_, clear_pipe_layout_, nullptr); clear_pipe_layout_ = VK_NULL_HANDLE; }
        graphics_libraries_.destroy(device_);
        for (auto &[k, p] : compute_pipelines_) vkDestroyPipeline(device_, p, nullptr);
        tex_by_serial_.clear();
        cpu_uploaded_textures_.clear();
        tex_pools_.clear();
        samp_pools_.clear();
        cur_tex_pool_ = nullptr;
        cur_tex_pool_addr_ = 0;
        cur_samp_pool_ = nullptr;
        cur_samp_pool_addr_ = 0;
        for (auto &[k, tex] : textures_) destroy_texture(tex);
        for (auto &dt : deferred_textures_) destroy_texture(dt.tex);
        deferred_textures_.clear();
        for (auto &df : deferred_framebuffers_) vkDestroyFramebuffer(device_, df.fb, nullptr);
        deferred_framebuffers_.clear();
        for (auto &block : texture_memory_blocks_) vkFreeMemory(device_, block.memory, nullptr);
        texture_memory_blocks_.clear();
        for (auto &[source, snapshot] : feedback_snapshots_) destroy_texture(snapshot.texture);
        for (auto &[k, stg] : staged_block_rts_) destroy_texture(stg);
        staged_block_rts_.clear();
        destroy_buffer(staged_block_buf_);
        invalidate_pool_mru(nullptr);
        pools_sorted_.clear();
        for (auto &[addr, pool] : pools_by_storage_) {
            destroy_buffer(pool.mirror);
            destroy_buffer(pool.gpu);
        }
        mirror_bytes_used_ = 0;
        mirror_pool_count_ = 0;
        for (auto &db : deferred_buffers_) destroy_buffer(db.buf);
        deferred_buffers_.clear();
        for (auto &slot : frames_) {
            destroy_buffer(slot.staging);
            for (auto &ob : slot.overflow_staging) destroy_buffer(ob);
            slot.overflow_staging.clear();
            for (VkDescriptorPool p : slot.overflow_desc_pools) vkDestroyDescriptorPool(device_, p, nullptr);
            slot.overflow_desc_pools.clear();
            if (slot.desc_pool) vkDestroyDescriptorPool(device_, slot.desc_pool, nullptr);
            if (slot.occ_pool) vkDestroyQueryPool(device_, slot.occ_pool, nullptr);
            if (slot.ts_pool) vkDestroyQueryPool(device_, slot.ts_pool, nullptr);
            if (slot.acquire_sem) vkDestroySemaphore(device_, slot.acquire_sem, nullptr);
            if (slot.fence) vkDestroyFence(device_, slot.fence, nullptr);
            if (slot.cmd_pool) vkDestroyCommandPool(device_, slot.cmd_pool, nullptr);
        }
        if (dummy_texture_.view) vkDestroyImageView(device_, dummy_texture_.view, nullptr);
        if (dummy_texture_.image) vkDestroyImage(device_, dummy_texture_.image, nullptr);
        if (dummy_texture_.memory) vkFreeMemory(device_, dummy_texture_.memory, nullptr);
        if (upload_fence_) vkDestroyFence(device_, upload_fence_, nullptr);
        if (upload_cmd_pool_) vkDestroyCommandPool(device_, upload_cmd_pool_, nullptr);
        if (rt_substitute_ready_) destroy_texture(rt_substitute_);
        destroy_buffer(sblen_ubo_);
        destroy_buffer(support_ubo_);
        destroy_buffer(dummy_ubo_);
#ifdef VK_AMD_BUFFER_MARKER_EXTENSION_NAME
        destroy_buffer(gpu_markers_);
#endif
        sampler_cache_.destroy();
        if (pipeline_cache_changes_ > saved_pipeline_misses_)
            shader_lib_.save_pipeline_cache(device_lost_);
        shader_lib_.destroy();
        vkDestroyDevice(device_, nullptr);
    }
#ifdef INKYPAINT_PC_WINDOW
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
#ifdef INKYPAINT_PC_MAC_WINDOW
    mac_window_.reset();
#else
    if (glfw_window_) {
        glfwDestroyWindow(glfw_window_);
        glfwTerminate();
    }
#endif
#endif
#if defined(VK_EXT_DEVICE_FAULT_EXTENSION_NAME) && defined(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)
    if (address_binding_messenger_) {
        auto destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"));
        destroy_messenger(instance_, address_binding_messenger_, nullptr);
    }
#endif
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

uint32_t VulkanNvnEngine::find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < memory_properties_.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (memory_properties_.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    throw std::runtime_error("No compatible Vulkan memory type");
}

VulkanNvnEngine::MemoryBudget VulkanNvnEngine::query_memory_budget() const {
    MemoryBudget result;
#ifdef VK_EXT_MEMORY_BUDGET_EXTENSION_NAME
    if (supports_memory_budget_) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
        vkGetPhysicalDeviceMemoryProperties2(gpu_, &props);
        std::ranges::copy(budget.heapBudget, result.budget.begin());
        std::ranges::copy(budget.heapUsage, result.usage.begin());
    }
#endif
    return result;
}

void VulkanNvnEngine::shader_pack_tick() {
    if (shader_pack_ticked_) return;
    shader_pack_ticked_ = true;
    std::cerr << "[PC Vulkan] Shaders loaded so far: " << shader_lib_.served_from_pack() << " from shaders.pack ("
              << shader_lib_.pack_entries() << " entries), " << shader_lib_.served_from_loose() << " from loose files\n";
    const auto dir = shader_lib_.shader_dir();
    if (dir.empty() || shader_pack_thread_.joinable()) return;
    // After the first presents, off the game's threads: fold loose shaders into the pack so the
    // next boot opens one file. Never on the boot path.
    shader_pack_thread_ = std::thread([dir, cancel = &shader_pack_cancel_] {
        shader_pack_lower_thread_priority();
        const auto t0 = std::chrono::steady_clock::now();
        const auto r = build_shader_pack(dir, cancel);
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (!r.error.empty()) {
            if (r.error != "cancelled") std::cerr << "[PC Vulkan] Shader pack refresh failed: " << r.error << '\n';
        } else if (r.written) {
            std::cerr << "[PC Vulkan] Shader pack written: " << r.entries << " entries (" << r.added_loose
                      << " new from loose files) in " << s << " s; used from the next boot\n";
        }
    });
}

void VulkanNvnEngine::log_memory_budget(const char *where) const {
    const auto heaps = query_memory_budget();
    std::cerr << "[PC Vulkan] memory (" << where << "): cached images=" << (cached_image_bytes_ >> 20)
              << " MiB (" << textures_.size() << " textures, " << feedback_snapshots_.size() << " snapshots)"
              << ", blocks=" << texture_memory_blocks_.size()
              << ", retired=" << textures_retired_total_ << " (deferred " << deferred_textures_.size() << ')'
              << ", mirrors=" << (mirror_bytes_used_ >> 20) << " MiB"
              << ", host_imp=" << (host_imported_bytes_ >> 20) << " MiB"
              // The other unbounded structures, so a run that grows names the one that grew.
              << ", caches: pipelines=" << graphics_pipelines_.size()
              << " passes=" << render_passes_.size()
              << " framebuffers=" << framebuffers_.size()
              << " programs=" << programs_.size()
              << " pending=" << pending_pipelines_.size();
    for (uint32_t i = 0; i < memory_properties_.memoryHeapCount; ++i) {
        if ((memory_properties_.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && heaps.budget[i])
            std::cerr << ", device heap " << i << '=' << (heaps.usage[i] >> 20)
                      << '/' << (heaps.budget[i] >> 20) << " MiB";
    }
    std::cerr << '\n';
}

void VulkanNvnEngine::destroy_texture(CachedTexture &tex) {
    // DM_PC_SERIAL_RETIRE=1 holds the device still before releasing an image, to tell a lifetime
    // bug (an image freed while a submission still renders into it) apart from a bad command.
    static const bool serial_retire = std::getenv("DM_PC_SERIAL_RETIRE") != nullptr;
    if (serial_retire && device_ && queue_ && tex.image) wait_device_idle();
    if (tex.view || !tex.sub_views.empty() || tex.image) ++desc_resource_epoch_;
    for (const auto &[key, view] : tex.sub_views) vkDestroyImageView(device_, view, nullptr);
    if (tex.view) vkDestroyImageView(device_, tex.view, nullptr);
    if (tex.image) vkDestroyImage(device_, tex.image, nullptr);
    if (tex.memory) vkFreeMemory(device_, tex.memory, nullptr);
    release_cached_image_memory(tex);
    cached_image_bytes_ -= tex.allocation_bytes;
    tex = {};
}

bool VulkanNvnEngine::reclaim_completed_snapshots(uint64_t min_idle_tickets) {
    const uint64_t completed = completed_ticket_atomic_.load(std::memory_order_acquire);
    bool reclaimed = false;
    for (auto it = feedback_snapshots_.begin(); it != feedback_snapshots_.end();) {
        if (it->second.last_use_ticket <= completed &&
            (completed - it->second.last_use_ticket) >= min_idle_tickets &&
            it->second.texture.image) {
            destroy_texture(it->second.texture);
            it = feedback_snapshots_.erase(it);
            reclaimed = true;
        } else {
            ++it;
        }
    }
    return reclaimed;
}

bool VulkanNvnEngine::bind_cached_image_memory(CachedTexture &tex, const VkMemoryRequirements &req,
                                               uint32_t memory_type) {
    // Small optimal images share 32 MiB blocks (fewer kernel BOs per submit on RADV). A block keeps
    // a coalesced free list and a live count: a retired image returns its range, and an empty
    // block is freed, so the images of a finalized memory pool give their VRAM back.
    // Only optimal images use these blocks, so sharing them never crosses buffer/image granularity.
    const auto align = [alignment = req.alignment](VkDeviceSize offset) {
        return (offset + alignment - 1) & ~(alignment - 1);
    };
    TextureMemoryBlock *block = nullptr;
    size_t range_index = 0;
    for (auto &candidate : texture_memory_blocks_) {
        if (candidate.memory_type != memory_type) continue;
        for (size_t i = 0; i < candidate.free.size(); ++i) {
            const auto [off, size] = candidate.free[i];
            if (align(off) + req.size <= off + size) {
                block = &candidate;
                range_index = i;
                break;
            }
        }
        if (block) break;
    }
    if (!block) {
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = TextureMemoryBlockSize;
        allocation.memoryTypeIndex = memory_type;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        const auto result = vkAllocateMemory(device_, &allocation, nullptr, &memory);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY)
            return false;
        vk_check_dev(result, "allocate cached image block");
        try {
            TextureMemoryBlock fresh;
            fresh.memory = memory;
            fresh.memory_type = memory_type;
            fresh.id = next_texture_block_id_++;
            if (!next_texture_block_id_) next_texture_block_id_ = 1;
            fresh.free.emplace_back(0, TextureMemoryBlockSize);
            texture_memory_blocks_.push_back(std::move(fresh));
        } catch (...) {
            vkFreeMemory(device_, memory, nullptr);
            throw;
        }
        cached_image_bytes_ += TextureMemoryBlockSize;
        block = &texture_memory_blocks_.back();
        range_index = 0;
    }
    const auto [range_off, range_size] = block->free[range_index];
    const VkDeviceSize offset = align(range_off);
    vk_check_dev(vkBindImageMemory(device_, tex.image, block->memory, offset), "bind cached image memory");
    // Carve [offset, offset + size) out of the free range; the alignment gap stays free.
    const VkDeviceSize tail_off = offset + req.size;
    const VkDeviceSize range_end = range_off + range_size;
    block->free.erase(block->free.begin() + static_cast<ptrdiff_t>(range_index));
    auto pos = block->free.begin() + static_cast<ptrdiff_t>(range_index);
    if (tail_off < range_end) pos = block->free.insert(pos, {tail_off, range_end - tail_off});
    if (offset > range_off) block->free.insert(pos, {range_off, offset - range_off});
    ++block->live;
    tex.block_id = block->id;
    tex.block_offset = offset;
    tex.block_size = req.size;
    return true;
}

void VulkanNvnEngine::release_cached_image_memory(CachedTexture &tex) {
    if (!tex.block_id) return;
    const auto it = std::ranges::find_if(texture_memory_blocks_,
                                         [id = tex.block_id](const auto &b) { return b.id == id; });
    tex.block_id = 0;
    // Shutdown frees every block before the snapshots and staging images; nothing left to return.
    if (it == texture_memory_blocks_.end()) return;
    auto &block = *it;
    if (block.live) --block.live;
    if (!block.live) {
        vkFreeMemory(device_, block.memory, nullptr);
        cached_image_bytes_ -= TextureMemoryBlockSize;
        texture_memory_blocks_.erase(it);
        return;
    }
    auto &f = block.free;
    const VkDeviceSize off = tex.block_offset, end = tex.block_offset + tex.block_size;
    auto pos = std::ranges::lower_bound(f, off, {}, [](const auto &r) { return r.first; });
    pos = f.insert(pos, {off, tex.block_size});
    // Coalesce with the following and the preceding range.
    if (auto next = pos + 1; next != f.end() && next->first == end) {
        pos->second += next->second;
        f.erase(next);
    }
    if (pos != f.begin()) {
        auto prev = pos - 1;
        if (prev->first + prev->second == pos->first) {
            prev->second += pos->second;
            f.erase(pos);
        }
    }
}

void VulkanNvnEngine::create_image_memory(CachedTexture &tex, const VkImageCreateInfo &info, bool cached) {
    VkImage image = VK_NULL_HANDLE;
    vk_check_dev(vkCreateImage(device_, &info, nullptr, &image), "vkCreateImage");
    tex.image = image;
    try {
        VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedicated};
        VkImageMemoryRequirementsInfo2 image_info{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
        image_info.image = tex.image;
        vkGetImageMemoryRequirements2(device_, &image_info, &requirements);
        const auto &req = requirements.memoryRequirements;
        // A pad on every image allocation keeps the driver's overrun inside the allocation.
        // Default: 64 KiB on AMD's Windows driver (the overrun seen was 24-57 KiB), env overrides,
        // and an allocation that fails with the pad retries without it so a fragmented heap cannot
        // stop the game.
        static const VkDeviceSize img_slack = [this]() -> VkDeviceSize {
            const char *env = std::getenv("DM_PC_IMG_SLACK");
            if (env && *env) return static_cast<VkDeviceSize>(std::strtoull(env, nullptr, 0));
            return amd_windows_ ? static_cast<VkDeviceSize>(65536) : static_cast<VkDeviceSize>(0);
        }();
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size + img_slack;
        ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (cached && pool_texture_memory_ && !img_slack && req.size <= TextureMemoryBlockSize / 4 &&
            !dedicated.requiresDedicatedAllocation && !dedicated.prefersDedicatedAllocation &&
            bind_cached_image_memory(tex, req, ai.memoryTypeIndex))
            return;
        VkMemoryDedicatedAllocateInfo dedicated_allocation{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        if (dedicated.requiresDedicatedAllocation) {
            dedicated_allocation.image = tex.image;
            ai.pNext = &dedicated_allocation;
            ai.allocationSize = req.size;
        }
        if (req.size >= (64ull << 20)) {
            std::cerr << "[PC Vulkan] allocating " << (req.size >> 20) << " MiB for image "
                      << info.extent.width << 'x' << info.extent.height
                      << " format=" << info.format << '\n';
        }
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkResult result = vkAllocateMemory(device_, &ai, nullptr, &memory);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && reclaim_completed_snapshots())
            result = vkAllocateMemory(device_, &ai, nullptr, &memory);
        if ((result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) &&
            memory == VK_NULL_HANDLE && img_slack) {
            // A fragmented heap refuses the padded size; the image fits without the pad.
            ai.allocationSize = req.size;
            result = vkAllocateMemory(device_, &ai, nullptr, &memory);
        }
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) {
            std::cerr << "[RED] PC Vulkan image allocation of " << req.size << " bytes failed for "
                      << info.extent.width << 'x' << info.extent.height << " format=" << info.format << '\n';
            log_memory_budget("image allocation");
        }
        vk_check_dev(result, "vkAllocateMemory image");
        tex.memory = memory;
        tex.allocation_bytes = ai.allocationSize;
        cached_image_bytes_ += ai.allocationSize;
        vk_check_dev(vkBindImageMemory(device_, tex.image, tex.memory, 0), "vkBindImageMemory");
    } catch (...) {
        destroy_texture(tex);
        throw;
    }
}

VulkanNvnEngine::BufferAlloc VulkanNvnEngine::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                                            VkMemoryPropertyFlags props, bool map_persistently,
                                                            bool optional_mirror) {
    BufferAlloc out{};
    if (optional_mirror && mirror_allocation_failed_epoch_ == submit_epoch_) return out;
    out.size = std::max<VkDeviceSize>(size, 64);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = out.size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer = VK_NULL_HANDLE;
    vk_check_dev(vkCreateBuffer(device_, &bi, nullptr, &buffer), "vkCreateBuffer");
    out.buffer = buffer;
    try {
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device_, out.buffer, &req);
        if (req.size >= (64ull << 20))
            std::cerr << "[PC Vulkan] allocating " << (req.size >> 20) << " MiB for buffer"
                      << (optional_mirror ? " (mirror)" : "") << " usage=0x" << std::hex << usage
                      << " props=0x" << props << std::dec << '\n';
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, props);
        const uint32_t heap = memory_properties_.memoryTypes[ai.memoryTypeIndex].heapIndex;
        if (optional_mirror && supports_memory_budget_) {
            if (mirror_budget_epoch_ != submit_epoch_) {
                mirror_heap_budget_ = query_memory_budget();
                mirror_budget_epoch_ = submit_epoch_;
            }
            const VkDeviceSize budget = mirror_heap_budget_.budget[heap];
            const VkDeviceSize headroom = budget - std::min(budget, mirror_heap_budget_.usage[heap]);
            // Leave room for required textures and render targets before duplicating host buffers.
            const VkDeviceSize reserve = std::min<VkDeviceSize>(budget / 8, 256ull << 20);
            if (budget && req.size > headroom - std::min(headroom, reserve)) {
                destroy_buffer(out);
                return {};
            }
        }
        VkDeviceMemory memory = VK_NULL_HANDLE;
        const VkResult result = vkAllocateMemory(device_, &ai, nullptr, &memory);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) {
            std::cerr << "[PC Vulkan] buffer allocation of " << req.size << " bytes failed (VkResult " << result << ")\n";
            log_memory_budget(optional_mirror ? "VRAM mirror allocation" : "buffer allocation");
            if (optional_mirror) {
                mirror_allocation_failed_epoch_ = submit_epoch_;
                destroy_buffer(out);
                return {};
            }
        }
        vk_check_dev(result, "vkAllocateMemory buffer");
        out.memory = memory;
        if (optional_mirror && supports_memory_budget_) mirror_heap_budget_.usage[heap] += req.size;
        vk_check_dev(vkBindBufferMemory(device_, out.buffer, out.memory, 0), "vkBindBufferMemory");
        if (map_persistently)
            vk_check_dev(vkMapMemory(device_, out.memory, 0, out.size, 0, &out.mapped), "vkMapMemory");
    } catch (...) {
        destroy_buffer(out);
        throw;
    }
    return out;
}

void VulkanNvnEngine::destroy_buffer(BufferAlloc &buf) {
    if (!device_) return;
    if (buf.mapped && buf.memory && !buf.host_imported) vkUnmapMemory(device_, buf.memory);
    if (buf.buffer) vkDestroyBuffer(device_, buf.buffer, nullptr);
    if (buf.memory) vkFreeMemory(device_, buf.memory, nullptr);
    buf = {};
}

VkDescriptorPool VulkanNvnEngine::create_descriptor_pool() {
    static constexpr VkDescriptorPoolSize pool_sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32768},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 32768},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8192},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 16384},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 4096},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4096},
    };
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 16384;
    dpi.poolSizeCount = static_cast<uint32_t>(std::size(pool_sizes));
    dpi.pPoolSizes = pool_sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vk_check(vkCreateDescriptorPool(device_, &dpi, nullptr, &pool), "create frame descriptor pool", &device_lost_);
    return pool;
}

bool VulkanNvnEngine::allocate_staging(FrameSlot &slot, VkDeviceSize bytes, VkDeviceSize align,
                                       VkBuffer &out_buf, VkDeviceSize &out_off, uint8_t *&out_ptr) {
    const VkDeviceSize a = std::max<VkDeviceSize>(align, 1);
    const VkDeviceSize aligned = (slot.staging_cursor + a - 1) & ~(a - 1);
    if (aligned + bytes <= slot.staging.size) {
        out_buf = slot.staging.buffer;
        out_off = aligned;
        out_ptr = static_cast<uint8_t *>(slot.staging.mapped) + aligned;
        slot.staging_cursor = aligned + bytes;
        return true;
    }
    if (!slot.overflow_staging.empty()) {
        auto &cur = slot.overflow_staging.back();
        const VkDeviceSize oaligned = (slot.overflow_staging_cursor + a - 1) & ~(a - 1);
        if (oaligned + bytes <= cur.size) {
            out_buf = cur.buffer;
            out_off = oaligned;
            out_ptr = static_cast<uint8_t *>(cur.mapped) + oaligned;
            slot.overflow_staging_cursor = oaligned + bytes;
            return true;
        }
    }
    const VkDeviceSize slab = std::max<VkDeviceSize>(StagingRingBytes, (bytes + 65535ull) & ~65535ull);
    BufferAlloc extra = create_buffer(slab,
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    slot.overflow_staging.push_back(extra);
    slot.used_overflow_staging = true;
    out_buf = extra.buffer;
    out_off = 0;
    out_ptr = static_cast<uint8_t *>(extra.mapped);
    slot.overflow_staging_cursor = bytes;
    return true;
}

bool VulkanNvnEngine::register_shader_spirv(const std::string &hex_key, VkShaderStageFlagBits stage,
                                            std::span<const uint32_t> words,
                                            std::string_view res_json,
                                            std::span<const uint8_t> c1_bytes) {
    std::lock_guard lock(mutex_);
    return shader_lib_.register_spirv(hex_key, stage, words, res_json, c1_bytes) != nullptr;
}

void VulkanNvnEngine::retire_buffer_deferred(BufferAlloc &buf) {
    if (!buf.buffer && !buf.memory) return;
    // DM_PC_SERIAL_RETIRE=1 waits for the device before releasing anything, to tell a lifetime
    // bug (a buffer freed while a submission still uses it) apart from a bad command.
    static const bool serial_retire = std::getenv("DM_PC_SERIAL_RETIRE") != nullptr;
    if (serial_retire && device_ && queue_) {
        wait_device_idle();
        destroy_buffer(buf);
        return;
    }
    const uint64_t retire_ticket = active_submit_ticket_ ? active_submit_ticket_ : last_gpu_ticket_;
    if (retire_ticket <= completed_ticket_atomic_.load(std::memory_order_acquire)) {
        destroy_buffer(buf);
        return;
    }
    deferred_buffers_.push_back({retire_ticket, buf});
    buf = {};
}

bool VulkanNvnEngine::can_mirror_pool(const PoolEntry &pool) const {
    if (!mirror_enabled_ || !(pool.host_imported || pool.uses_explicit_flush) || pool.device_local || pool.mirror_ineligible ||
        !pool.gpu.buffer || pool.size < 4096 || pool.size > mirror_budget_bytes_)
        return false;
    // Without OS WriteWatch (Linux/macOS), only CPU_CACHED pools supply explicit flush ranges.
    // On Windows with MEM_WRITE_WATCH, both CPU_UNCACHED and CPU_CACHED pools are tracked at 4 KB granularity.
    if (!horizon_.arena.has_write_watch() && (pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED))
        return false;
    return true;
}

void VulkanNvnEngine::demote_pool_mirror(PoolEntry &pool) {
    pool.mirror_ineligible = true;
    pool.mirror_wanted = false;
    pool.mirror_dirty_ranges.clear();
    if (!pool.mirror.buffer && !pool.mirror.memory) return;
    if (mirror_bytes_used_ >= pool.mirror.size) mirror_bytes_used_ -= pool.mirror.size;
    else mirror_bytes_used_ = 0;
    if (mirror_pool_count_ > 0) --mirror_pool_count_;
    ++mirror_demoted_count_;
    retire_buffer_deferred(pool.mirror);
    ++desc_resource_epoch_;
    invalidate_pool_mru(&pool);
    invalidate_desc_fastpath();
}

void VulkanNvnEngine::demote_mirror_for_addr(uint64_t addr) {
    if (!mirror_enabled_ || !addr) return;
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, 1);
    const uint64_t phys = backing ? backing : addr;
    const auto next = pools_by_storage_.upper_bound(phys);
    if (next == pools_by_storage_.begin()) return;
    auto &pool = std::prev(next)->second;
    if (phys >= pool.storage_addr && phys < pool.storage_addr + pool.size &&
        (pool.mirror.buffer || pool.mirror_wanted || !pool.mirror_ineligible)) {
        demote_pool_mirror(pool);
    }
}

void VulkanNvnEngine::sync_mirrored_pools(VkCommandBuffer cmd) {
    if (!mirror_enabled_ || !cmd) return;
    const bool use_ww = horizon_.arena.has_write_watch();
    const size_t page_sz = std::max<size_t>(horizon_.arena.page_size(), 4096u);
    bool copied_any = false;
    bool ordered_refreshes = false;
    constexpr VkBufferUsageFlags kMirrorUsage =
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    constexpr VkPipelineStageFlags kMirrorReadStages =
        VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT |
        VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT |
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;

    for (auto &[saddr, pool] : pools_by_storage_) {
        if (pool.mirror_ineligible || !(pool.host_imported || pool.uses_explicit_flush) || !pool.gpu.buffer) continue;
        // Lazily allocate a new DEVICE_LOCAL mirror outside any render pass on the submit after first bind.
        if (!pool.mirror.buffer && pool.mirror_wanted) {
            pool.mirror_wanted = false;
            if (!can_mirror_pool(pool) || mirror_bytes_used_ + pool.size > mirror_budget_bytes_) continue;
            pool.mirror = create_buffer(pool.size, kMirrorUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, true);
            if (!pool.mirror.buffer) continue;
            mirror_bytes_used_ += pool.mirror.size;
            ++mirror_pool_count_;
            ++desc_resource_epoch_;
            invalidate_pool_mru(&pool);
            // Reset WriteWatch dirty bits BEFORE the initial full copy so concurrent CPU writes re-dirty for next submit.
            if (use_ww)
                horizon_.arena.collect_dirty_pages(pool.storage_addr, pool.size, write_watch_scratch_, true);
            pool.mirror_dirty_ranges.clear();
            VkBufferCopy full{0, 0, pool.size};
            vkCmdCopyBuffer(cmd, pool.gpu.buffer, pool.mirror.buffer, 1, &full);
            copied_any = true;
            continue;
        }
        if (!pool.mirror.buffer) continue;

        mirror_copy_scratch_.clear();
        if (use_ww) {
            if (horizon_.arena.collect_dirty_pages(pool.storage_addr, pool.size, write_watch_scratch_, true)) {
                if (!write_watch_scratch_.empty()) {
                    if (write_watch_scratch_.size() > 1)
                        std::sort(write_watch_scratch_.begin(), write_watch_scratch_.end());
                    uint64_t run_s = write_watch_scratch_[0] - pool.storage_addr;
                    uint64_t run_e = std::min<uint64_t>(run_s + page_sz, pool.size);
                    for (size_t i = 1; i < write_watch_scratch_.size(); ++i) {
                        const uint64_t off = write_watch_scratch_[i] - pool.storage_addr;
                        if (off >= pool.size) continue;
                        const uint64_t end = std::min<uint64_t>(off + page_sz, pool.size);
                        if (off <= run_e) {
                            if (end > run_e) run_e = end;
                        } else {
                            mirror_copy_scratch_.push_back({run_s, run_s, run_e - run_s});
                            run_s = off;
                            run_e = end;
                        }
                    }
                    if (run_e > run_s)
                        mirror_copy_scratch_.push_back({run_s, run_s, run_e - run_s});
                }
            } else {
                // Unexpected GetWriteWatch failure: fall back to full pool sync safely.
                mirror_copy_scratch_.push_back({0, 0, pool.size});
            }
            pool.mirror_dirty_ranges.clear();
        } else if (!pool.mirror_dirty_ranges.empty()) {
            auto &ranges = pool.mirror_dirty_ranges;
            if (ranges.size() > 1) std::sort(ranges.begin(), ranges.end());
            uint64_t run_s = ranges[0].first;
            uint64_t run_e = ranges[0].second;
            for (size_t i = 1; i < ranges.size(); ++i) {
                if (ranges[i].first <= run_e) {
                    if (ranges[i].second > run_e) run_e = ranges[i].second;
                } else {
                    if (run_e > run_s) mirror_copy_scratch_.push_back({run_s, run_s, run_e - run_s});
                    run_s = ranges[i].first;
                    run_e = ranges[i].second;
                }
            }
            if (run_e > run_s) mirror_copy_scratch_.push_back({run_s, run_s, run_e - run_s});
            ranges.clear();
        }

        if (!mirror_copy_scratch_.empty()) {
            if (!ordered_refreshes) {
                // Finish earlier reads and copies before overwriting any live mirror.
                VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                before.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                vkCmdPipelineBarrier(cmd, kMirrorReadStages, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 1, &before, 0, nullptr, 0, nullptr);
                ordered_refreshes = true;
            }
            vkCmdCopyBuffer(cmd, pool.gpu.buffer, pool.mirror.buffer,
                            static_cast<uint32_t>(mirror_copy_scratch_.size()), mirror_copy_scratch_.data());
            copied_any = true;
        }
    }

    if (copied_any) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                           VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                           VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, kMirrorReadStages,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    }
}

void VulkanNvnEngine::retire_pool_buffer(PoolEntry &pool) {
    if (pool.mirror.buffer || pool.mirror.memory) {
        if (mirror_bytes_used_ >= pool.mirror.size) mirror_bytes_used_ -= pool.mirror.size;
        else mirror_bytes_used_ = 0;
        if (mirror_pool_count_ > 0) --mirror_pool_count_;
        retire_buffer_deferred(pool.mirror);
    }
    pool.mirror_wanted = false;
    pool.mirror_dirty_ranges.clear();
    if (!pool.gpu.buffer && !pool.gpu.memory) return;
    if (!pool.host_imported) {
        retire_buffer_deferred(pool.gpu);
        return;
    }
    // The guest can free imported host storage as soon as pool finalization returns.
    // A recorded submission's fence also covers all earlier commands on this queue.
    const uint64_t ticket = last_gpu_ticket_;
    if (ticket > completed_ticket_atomic_.load(std::memory_order_acquire)) {
        const auto pending = std::find_if(frames_.begin(), frames_.end(), [ticket](const FrameSlot &slot) {
            return slot.fence_ticket == ticket;
        });
        if (pending != frames_.end()) {
            vk_check_dev(vkWaitForFences(device_, 1, &pending->fence, VK_TRUE, UINT64_MAX),
                         "wait imported pool retirement fence");
            complete_through(ticket);
        } else {
            // The slot that holds this ticket was reused, so its fence no longer names this work.
            // The guest unmaps the host pages when this call returns, so wait for the whole queue
            // rather than release memory the GPU may still read.
            vk_check_dev(wait_graphics_idle(), "wait imported pool retirement idle");
            complete_through(ticket);
        }
    }
    if (pool.host_imported) {
        if (host_imported_bytes_ >= pool.gpu.size) host_imported_bytes_ -= pool.gpu.size;
        else host_imported_bytes_ = 0;
    }
    destroy_buffer(pool.gpu);
}

uint64_t VulkanNvnEngine::retire_textures_locked(uint64_t start, uint64_t end, bool by_guest_address) {
    if (start >= end || textures_.empty()) return 0;
    // An image belongs to the range its first byte lies in: its backing (physical pool) address,
    // or for a virtual pool the guest address it was keyed by. Aliases inside a live pool are
    // never touched here; only storage the game has released.
    std::vector<decltype(textures_)::iterator> doomed;
    for (auto it = textures_.begin(); it != textures_.end(); ++it) {
        const auto &ct = it->second;
        const uint64_t a = by_guest_address ? ct.guest_address
                                            : (ct.backing_address ? ct.backing_address : ct.guest_address);
        if (a && a >= start && a < end) doomed.push_back(it);
    }
    if (doomed.empty()) return 0;

    std::unordered_set<const CachedTexture *> gone;
    std::unordered_set<VkImageView> views;
    gone.reserve(doomed.size());
    for (const auto &it : doomed) {
        const auto &ct = it->second;
        gone.insert(&ct);
        if (ct.view) views.insert(ct.view);
        for (const auto &[k, v] : ct.sub_views) views.insert(v);
    }
    const auto is_gone = [&gone](const CachedTexture *p) { return p && gone.contains(p); };
    const uint64_t ticket = active_submit_ticket_ ? active_submit_ticket_ : last_gpu_ticket_;
    const bool done = ticket <= completed_ticket_atomic_.load(std::memory_order_acquire);
    const auto retire = [&](CachedTexture &tex) {
        if (done) destroy_texture(tex);
        else deferred_textures_.push_back({ticket, std::move(tex)});
        tex = {};
    };

    // Every pointer to these images, in one step, so nothing can reach them after this call.
    std::erase_if(tex_by_serial_, [&](const auto &kv) { return is_gone(kv.second); });
    std::erase_if(cpu_uploaded_textures_, is_gone);
    for (const auto &it : doomed) {
        if (const auto ait = textures_by_address_.find(it->second.guest_address); ait != textures_by_address_.end()) {
            std::erase_if(ait->second, is_gone);
            if (ait->second.empty()) textures_by_address_.erase(ait);
        }
        // Snapshots are keyed by their source's address; a later image at a recycled node address
        // must not find this one's snapshot.
        if (const auto sit = feedback_snapshots_.find(&it->second); sit != feedback_snapshots_.end()) {
            retire(sit->second.texture);
            feedback_snapshots_.erase(sit);
        }
    }
    for (auto &src : draw_feedback_sources_)
        if (is_gone(src)) src = nullptr;
    bool rt_gone = is_gone(active_depth_);
    for (uint32_t i = 0; i < active_color_.size(); ++i)
        rt_gone |= is_gone(active_color_[i]) || is_gone(active_staged_block_rt_[i].dst);
    if (rt_gone) {
        // The game released the storage of a bound target; it must bind new targets before drawing.
        active_color_.fill(nullptr);
        active_color_views_.fill(VK_NULL_HANDLE);
        active_color_count_ = 0;
        active_depth_ = nullptr;
        active_depth_view_ = VK_NULL_HANDLE;
        active_staged_block_rt_ = {};
        active_staged_block_mask_ = 0;
        staged_block_needs_load_mask_ = 0;
        linear_color_mask_ = 0;
        written_linear_colors_ = 0;
    }
    // Framebuffers name views by handle; a destroyed view's handle value can be reused by a new one.
    for (auto it = framebuffers_.begin(); it != framebuffers_.end();) {
        bool hit = false;
        for (uint32_t i = 0; i < it->first.count && i < it->first.views.size() && !hit; ++i)
            hit = views.contains(it->first.views[i]);
        if (!hit) { ++it; continue; }
        if (done) vkDestroyFramebuffer(device_, it->second, nullptr);
        else deferred_framebuffers_.push_back({ticket, it->second});
        it = framebuffers_.erase(it);
    }
    // Resolved descriptor-pool entries and prepared bindings hold CachedTexture pointers.
    for (auto &[addr, table] : tex_pools_) {
        if (++table.epoch == 0) {
            for (auto &e : table.entries) e.gen = 0;
            table.epoch = 1;
        }
    }
    for (auto &pb : prepared_tex_bindings_) pb = {};
    prepared_tex_layout_ = nullptr;
    ++tex_cache_epoch_;
    ++desc_resource_epoch_;
    invalidate_desc_fastpath();

    for (const auto &it : doomed) {
        retire(it->second);
        textures_.erase(it);
    }
    textures_retired_total_ += doomed.size();
    return doomed.size();
}

void VulkanNvnEngine::flush_deferred_textures(uint64_t fence_ticket) {
    while (!deferred_framebuffers_.empty() && deferred_framebuffers_.front().ticket <= fence_ticket) {
        vkDestroyFramebuffer(device_, deferred_framebuffers_.front().fb, nullptr);
        deferred_framebuffers_.pop_front();
    }
    while (!deferred_textures_.empty() && deferred_textures_.front().ticket <= fence_ticket) {
        destroy_texture(deferred_textures_.front().tex);
        deferred_textures_.pop_front();
    }
}

void VulkanNvnEngine::flush_deferred_buffers(uint64_t fence_ticket) {
    while (!deferred_buffers_.empty() && deferred_buffers_.front().ticket <= fence_ticket) {
        destroy_buffer(deferred_buffers_.front().buf);
        deferred_buffers_.pop_front();
    }
}

// Every pool is logged. A pool the CPU cannot reach takes the early return below and never reaches
// the buffer path, so without this line a startup crash cannot be placed at the pool that caused it.
static void log_pool(uint64_t size, uint32_t flags, bool imported, bool device_local) {
    static uint64_t count = 0, bytes_noacc = 0, bytes_unc = 0, bytes_cac = 0;
    ++count;
    if (flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) bytes_noacc += size;
    else if (flags & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED) bytes_unc += size;
    else bytes_cac += size;
    std::cerr << "[POOL] n=" << count << " noacc=" << (bytes_noacc >> 20)
              << "MB unc=" << (bytes_unc >> 20) << "MB cac=" << (bytes_cac >> 20)
              << "MB last=(" << (size >> 20) << "MB flags=0x" << std::hex << flags << std::dec
              << " imp=" << imported << " dev=" << device_local << ")\n";
}

void VulkanNvnEngine::on_memory_pool_init(uint64_t pool_guest_addr, uint64_t storage_addr,
                                          uint64_t size, uint32_t flags) {
    if (!storage_addr || !size) return;
    if (flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) {
        std::lock_guard lock(mutex_);
        virtual_pools_[pool_guest_addr] = {storage_addr, size};
        return;
    }
    std::unique_lock lock(mutex_);
    if (pool_guest_to_storage_.contains(pool_guest_addr)) {
        // Replay any queued commands against the old pool before replacing it.
        lock.unlock();
        on_memory_pool_finalize(pool_guest_addr);
        lock.lock();
    }
    if (const auto existing = pools_by_storage_.find(storage_addr); existing != pools_by_storage_.end()) {
        // The buffer lookup uses storage addresses. Reusing a storage address
        // attaches another owner to that entry instead of leaking a second import.
        pool_guest_to_storage_.emplace(pool_guest_addr, storage_addr);
        ++existing->second.owner_count;
        return;
    }

    PoolEntry entry{};
    entry.storage_addr = storage_addr;
    entry.size = size;
    entry.flags = flags;

    // Longshot discrete-GPU VRAM optimization: CPU_NO_ACCESS pools (pure GPU vertex/index/SSBO/RT pools,
    // ~82% of Splatoon 3's pool memory) are lazily allocated in DEVICE_LOCAL GDDR6 VRAM on first buffer bind
    // instead of streaming over PCIe from system RAM. Texture/RT-only pools never allocate a VkBuffer at all.
    if ((flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) && !std::getenv("DM_PC_NO_VRAM_POOLS")) {
        entry.device_local = true;
    }
    // Lazily materialize VkBuffers for CPU-accessible pools as well on first GPU buffer bind
    // (find_buffer_pool -> materialize_pool_buffer). Texture-only, shader-code, and command-memory pools
    // never bind as a VkBuffer, avoiding thousands of unused VkBuffer allocations, pool-finalization GPU
    // waits, and hundreds of MiB of Linux amdgpu userptr BOs validated on every vkQueueSubmit.
    pools_by_storage_.emplace(storage_addr, entry);
    pool_guest_to_storage_.emplace(pool_guest_addr, storage_addr);
    rebuild_pools_sorted();
    invalidate_pool_mru(nullptr);
    log_pool(size, flags, entry.host_imported, entry.device_local);
}

void VulkanNvnEngine::on_memory_pool_finalize(uint64_t pool_guest_addr) {
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    if (const auto vit = virtual_pools_.find(pool_guest_addr); vit != virtual_pools_.end()) {
        // The reservation is released after this call; images keyed by its addresses are dead.
        const auto [start, size] = vit->second;
        virtual_pools_.erase(vit);
        retire_textures_locked(start, start + size, true);
        return;
    }
    const auto map_it = pool_guest_to_storage_.find(pool_guest_addr);
    if (map_it == pool_guest_to_storage_.end()) return;
    if (const auto it = pools_by_storage_.find(map_it->second); it != pools_by_storage_.end()) {
        if (it->second.owner_count > 1) {
            --it->second.owner_count;
            pool_guest_to_storage_.erase(map_it);
            return;
        }
        if (it->second.counted_non_imported) {
            it->second.counted_non_imported = false;
            non_imported_cpu_pools_.fetch_sub(1, std::memory_order_release);
        }
        retire_pool_buffer(it->second);
        ++desc_resource_epoch_;
        invalidate_pool_mru(&it->second);
        // The pool's storage is gone, and with it every image created from it. Nothing else ever
        // released a cached image, so each scene's textures and targets stayed in VRAM for the
        // rest of the run (Splatoon 3: 8 GiB after an evening of battles, past the heap budget).
        retire_textures_locked(it->second.storage_addr, it->second.storage_addr + it->second.size, false);
        pools_by_storage_.erase(it);
        rebuild_pools_sorted();
    }
    pool_guest_to_storage_.erase(map_it);
}

void VulkanNvnEngine::drain_pending_flushes_locked() {
    flush_drain_scratch_.clear();
    {
        std::lock_guard flock(flush_mutex_);
        if (pending_pool_flushes_.empty()) return;
        flush_drain_scratch_.swap(pending_pool_flushes_);
    }
    // Resolve backing addresses once and scan textures_ in a single pass for the whole batch.
    struct ResolvedRange { uint64_t g0, g1, b0, b1; };
    std::array<ResolvedRange, 32> stack_r{};
    std::vector<ResolvedRange> heap_r;
    ResolvedRange *ranges = stack_r.data();
    const size_t n = flush_drain_scratch_.size();
    if (n > stack_r.size()) {
        heap_r.resize(n);
        ranges = heap_r.data();
    }
    size_t tex_range_count = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto [sa, sz] = flush_drain_scratch_[i];
        const uint64_t backing = horizon_.virtual_memory.contiguous_backing(sa, sz);
        const uint64_t addr = backing ? backing : sa;
        const auto next = pools_by_storage_.upper_bound(addr);
        if (next != pools_by_storage_.begin()) {
            auto &pool = std::prev(next)->second;
            if (addr >= pool.storage_addr && addr < pool.storage_addr + pool.size) {
                const uint64_t off = addr - pool.storage_addr;
                const uint64_t end = std::min<uint64_t>(off + sz, pool.size);
                if (end > off) {
                    if (!pool.host_imported && !pool.device_local && pool.gpu.mapped) {
                        const uint64_t len = end - off;
                        const auto src = horizon_.arena.readable_prefix(addr, len);
                        if (src.size() == len)
                            std::memcpy(static_cast<uint8_t *>(pool.gpu.mapped) + off, src.data(), len);
                        if (!(pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED))
                            pool.uses_explicit_flush = true;
                    }
                    if (mirror_enabled_ && !horizon_.arena.has_write_watch() && pool.mirror.buffer)
                        pool.mirror_dirty_ranges.emplace_back(off, end);
                }
            }
        }
        // Every flushed range is a CPU write, so any cached image whose texels it covers must be
        // re-read. This must not depend on which pool entry the upload happened to pass through: a
        // pool that is finalized and initialized again starts with no uploads of its own while the
        // images from before it are still cached and still marked current.
        ranges[tex_range_count++] = {sa, sa + sz, addr, addr + sz};
    }
    if (tex_range_count == 0) return;
    for (CachedTexture *ct_ptr : cpu_uploaded_textures_) {
        auto &ct = *ct_ptr;
        // Only content that came from guest memory is replaced by a flushed range: an image the GPU
        // rendered, copied or cleared into owns its bytes, and re-uploading stale guest bytes over it
        // (Splatoon 3's ink map, read back for the player's swim state) left the game's state wrong.
        if (!ct.uploaded || !ct.guest_sourced) continue;
        const uint64_t tlen = ct.layout_size ? ct.layout_size : 1ull;
        const uint64_t tb0 = ct.backing_address ? ct.backing_address : ct.guest_address;
        const uint64_t tb1 = tb0 + tlen;
        const uint64_t tg0 = ct.guest_address;
        const uint64_t tg1 = tg0 + tlen;
        for (size_t i = 0; i < tex_range_count; ++i) {
            const auto &r = ranges[i];
            if ((tb0 < r.b1 && tb1 > r.b0) || (tg0 < r.g1 && tg1 > r.g0)) {
                ct.uploaded = false;
                ct.upload_retry_epoch = 0;
                invalidate_desc_fastpath();
                break;
            }
        }
    }
}

void VulkanNvnEngine::on_memory_pool_flush(uint64_t storage_addr, uint64_t size) {
    if (!size) return;
    linear_pool_flush_gen_.fetch_add(1, std::memory_order_relaxed);
    // When async submission is active, always defer flush handling to drain_pending_flushes_locked()
    // at the start of the next submission (which runs before sync_mirrored_pools and replay) so the
    // game thread never stalls on submit_worker_'s mutex_ during mid-frame UBO/VB flushes.
    if (async_submit_enabled_) {
        std::lock_guard flock(flush_mutex_);
        pending_pool_flushes_.emplace_back(storage_addr, size);
        return;
    }
    std::lock_guard lock(mutex_);
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(storage_addr, size);
    const uint64_t addr = backing ? backing : storage_addr;
    // Invalidate any cached device-local VkImage whose storage overlaps the CPU-flushed range
    // (e.g. nn::font::TextureCache glyph atlases written directly into a mapped memory pool).
    // This must not depend on which pool entry the upload passed through: a pool that is
    // finalized and initialized again has no uploads of its own while the images created before it
    // are still cached and still marked current, which left every rewrite of theirs unread.
    const uint64_t flush_end = addr + size;
    const auto next = pools_by_storage_.upper_bound(addr);
    for (CachedTexture *ct_ptr : cpu_uploaded_textures_) {
        auto &ct = *ct_ptr;
        // Only content that came from guest memory is replaced by a flushed range: an image the GPU
        // rendered, copied or cleared into owns its bytes, and re-uploading stale guest bytes over it
        // (Splatoon 3's ink map, read back for the player's swim state) left the game's state wrong.
        if (!ct.uploaded || !ct.guest_sourced) continue;
        const uint64_t tlen = ct.layout_size ? ct.layout_size : 1ull;
        const uint64_t tb0 = ct.backing_address ? ct.backing_address : ct.guest_address;
        const uint64_t tb1 = tb0 + tlen;
        if ((tb0 < flush_end && tb1 > addr) ||
            (ct.guest_address < storage_addr + size && ct.guest_address + tlen > storage_addr)) {
            ct.uploaded = false;
            ct.upload_retry_epoch = 0;
            invalidate_desc_fastpath();
        }
    }
    if (next == pools_by_storage_.begin()) return;
    auto &pool = std::prev(next)->second;
    if (pool.mirror.buffer && !horizon_.arena.has_write_watch() &&
        addr >= pool.storage_addr && addr < pool.storage_addr + pool.size) {
        const uint64_t off = addr - pool.storage_addr;
        const uint64_t end = std::min<uint64_t>(off + size, pool.size);
        if (end > off) pool.mirror_dirty_ranges.emplace_back(off, end);
    }
    if (pool.host_imported || pool.device_local || !pool.gpu.mapped) return;
    if (addr < pool.storage_addr || addr - pool.storage_addr > pool.size) return;
    const uint64_t off = addr - pool.storage_addr;
    const uint64_t len = std::min(size, pool.size - off);
    const auto src = horizon_.arena.readable_prefix(addr, len);
    if (src.size() == len)
        std::memcpy(static_cast<uint8_t *>(pool.gpu.mapped) + off, src.data(), len);
    if (!(pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED))
        pool.uses_explicit_flush = true;
}

void VulkanNvnEngine::on_memory_pool_invalidate(uint64_t storage_addr, uint64_t size) {
    if (!size) return;
    // Host-imported CPU pools are zero-copy coherent; skip mutex_ acquisition completely.
    if (non_imported_cpu_pools_.load(std::memory_order_acquire) == 0) return;
    std::lock_guard lock(mutex_);
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(storage_addr, size);
    const uint64_t addr = backing ? backing : storage_addr;
    const auto next = pools_by_storage_.upper_bound(addr);
    if (next == pools_by_storage_.begin()) return;
    auto &pool = std::prev(next)->second;
    if (pool.host_imported || pool.device_local || !pool.gpu.mapped) return;
    if (addr < pool.storage_addr || addr - pool.storage_addr > pool.size) return;
    const uint64_t off = addr - pool.storage_addr;
    const uint64_t len = std::min(size, pool.size - off);
    auto dst = horizon_.arena.writable(addr, len);
    if (dst.size() == len)
        std::memcpy(dst.data(), static_cast<const uint8_t *>(pool.gpu.mapped) + off, len);
}

VulkanNvnEngine::TextureKey::TextureKey(const pc_aot::NvnTexture &tex) {
    const auto &d = tex.state.description;
    address = tex.address;
    width = d.width;
    height = d.height;
    depth = std::max(d.depth, 1u);
    levels = std::max(d.levels, 1u);
    format = d.format;
    target = d.target;
    samples = std::max(d.samples, 1);
    constexpr uint32_t layout_mask = NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET |
                                     NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT;
    layout_flags = d.flags & layout_mask;
    stride = d.stride;
    packaged_layout = d.pkg_layout;
    gob_order = d.gob_order;
}

void VulkanNvnEngine::on_texture_write_texels(uint64_t texture_address) {
    if (!texture_address) return;
    {
        // A texture the engine holds no image for (one being filled for the first time, the
        // common case while a scene streams in) needs nothing: its first use uploads the guest's
        // bytes. Only a known image waits for the queued submits before it is marked stale.
        std::lock_guard lock(mutex_);
        if (!textures_by_address_.contains(texture_address)) return;
    }
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    const auto it = textures_by_address_.find(texture_address);
    if (it == textures_by_address_.end()) return;
    for (auto *ct : it->second) {
        ct->uploaded = false;
        ct->guest_sourced = true;
        ct->upload_retry_epoch = 0;
    }
    invalidate_desc_fastpath();
}

void VulkanNvnEngine::on_texture_read_texels(const pc_aot::NvnTexture &texture, uint32_t level,
                                              uint32_t base_layer, uint32_t layer_count) {
    if (!texture.address) return;
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    const auto &d = texture.state.description;
    const TextureKey key(texture);
    const auto it = textures_.find(key);
    if (it == textures_.end() || !it->second.uploaded) {
        // A read that answers nothing leaves the guest's own bytes in place, which for a target the
        // GPU draws into is stale data. Name the read once per texture, so a game whose logic reads
        // GPU-written data (an ink map, a result buffer) shows which read went unanswered.
        if (read_texel_warns_.insert(texture.address).second)
            std::cerr << "[PC Vulkan] ReadTexels on 0x" << std::hex << texture.address << std::dec
                      << " has no uploaded image (key " << (it == textures_.end() ? "unknown" : "not uploaded")
                      << "), the guest keeps its own bytes\n";
        return;
    }
    auto &ct = it->second;
    if (ct.guest_sourced) return;
    if (level >= ct.levels || base_layer >= ct.layers || !layer_count || layer_count > ct.layers - base_layer) return;
    const auto &fmt = nvk::format(d.format);
    if (!fmt.bytes || fmt.kind != FmtKind::Exact || fmt.depth || fmt.stencil || ct.samples > 1) {
        if (read_texel_warns_.insert(texture.address).second)
            std::cerr << "[PC Vulkan] ReadTexels on 0x" << std::hex << texture.address << std::dec
                      << " reads format " << int(d.format) << ", unsupported for a read-back\n";
        return;
    }
    // The same queue orders this copy after the last render. Use the synchronous
    // transfer fence so guests waiting on a frame ticket keep its original fence.
    const uint32_t width = std::max(1u, ct.width >> level);
    const uint32_t height = std::max(1u, ct.height >> level);
    const uint32_t depth = std::max(1u, ct.depth >> level);
    const size_t row_bytes = size_t((width + fmt.block_w - 1) / fmt.block_w) * fmt.bytes;
    const size_t rows = (height + fmt.block_h - 1) / fmt.block_h;
    const size_t layer_bytes = row_bytes * rows * depth;
    BufferAlloc readback = create_buffer(layer_bytes * layer_count, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    vk_check(vkResetFences(device_, 1, &upload_fence_), "read_texels reset fence", &device_lost_);
    vk_check(vkResetCommandBuffer(upload_cmd_, 0), "read_texels reset cmd", &device_lost_);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(upload_cmd_, &bi), "read_texels begin", &device_lost_);
    const VkImageLayout prev_layout = ct.layout;
    transition_image(upload_cmd_, ct, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, base_layer, layer_count};
    region.imageExtent = {width, height, depth};
    vkCmdCopyImageToBuffer(upload_cmd_, ct.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(upload_cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    if (prev_layout != VK_IMAGE_LAYOUT_UNDEFINED && prev_layout != VK_IMAGE_LAYOUT_PREINITIALIZED)
        transition_image(upload_cmd_, ct, prev_layout);
    vk_check(vkEndCommandBuffer(upload_cmd_), "read_texels end", &device_lost_);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &upload_cmd_;
    vk_check(submit_graphics(si, upload_fence_), "read_texels submit", &device_lost_);
    vk_check(vkWaitForFences(device_, 1, &upload_fence_, VK_TRUE, UINT64_MAX), "read_texels finish", &device_lost_);
    complete_through(last_gpu_ticket_);
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(texture.address, texture.layout.size);
    bool copied = false;
    if (backing) {
        if (auto dst = horizon_.arena.writable(backing, texture.layout.size); dst.size() == texture.layout.size) {
            const bool linear = (d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
            if (linear) {
                const size_t pitch = texture.layout.layer_size / std::max(ct.height, 1u);
                if (pitch >= row_bytes && pitch * rows <= dst.size()) {
                    for (size_t y = 0; y < rows; ++y)
                        std::memcpy(dst.data() + y * pitch, static_cast<const uint8_t *>(readback.mapped) + y * row_bytes, row_bytes);
                    copied = true;
                }
            } else {
                const auto *pixels = static_cast<const uint8_t *>(readback.mapped);
                copied = true;
                for (uint32_t layer = 0; layer < layer_count && copied; ++layer)
                    copied = nvn_swizzle(&d, level, base_layer + layer, pixels + layer * layer_bytes,
                                         row_bytes, dst.data()) == 0;
            }
        }
    }
    if (!copied && read_texel_warns_.insert(texture.address).second)
        std::cerr << "[PC Vulkan] ReadTexels on 0x" << std::hex << texture.address << std::dec
                  << " copied nothing into guest memory (backing " << (backing ? "unwritable" : "absent")
                  << ")\n";
    if (readback_trace_start_ && submit_epoch_ >= readback_trace_start_ && readback_trace_count_ < 128) {
        ++readback_trace_count_;
        std::cerr << "[PC Vulkan] ReadTexels 0x" << std::hex << texture.address << std::dec
                  << " submit=" << submit_epoch_ << " level=" << level << " layers=" << base_layer
                  << '+' << layer_count << " copied=" << copied << '\n';
    }
    destroy_buffer(readback);
}

// Capture a runtime-only program in the shader splitter's existing package format.
static void capture_missing_shader(pc_aot::HorizonBoot &host, const pc_aot::NvnShaderStageInfo &stage,
                                   const std::string &key) {
    const char *directory = std::getenv("DM_PC_CAPTURE_MISSING_SHADERS");
    if (!directory || !*directory || !stage.code_size || stage.code_size >= (1u << 24)) return;
    constexpr std::array<const char *, 6> prefixes{"vs", "ps", "gs", "hs", "ds", "cs"};
    if (stage.stage >= prefixes.size()) return;
    const auto control = host.arena.readable_prefix(stage.control_address, 0x880);
    uint32_t nctl = 0, ncode = 0;
    bool nvn2 = false;
    if (!pc_aot::nvn_shader_control_lengths(control, nctl, ncode, nvn2) || nvn2 ||
        nctl > control.size() || ncode != stage.code_size) return;
    std::vector<uint8_t> code(ncode);
    if (!host.virtual_memory.download(host.arena, stage.code_address, code)) return;
    std::array<uint8_t, 8> check{};
    if (!pc_aot::nvn_compute_shader_key(control.first(nctl), code, check) || check != stage.key) return;

    std::array<uint8_t, 0x38> header{};
    std::memcpy(header.data(), "BTCDBTCD", 8);
    std::memcpy(header.data() + 8, stage.key.data(), stage.key.size());
    std::memcpy(header.data() + 0x28, &nctl, sizeof nctl);
    std::memcpy(header.data() + 0x2c, &ncode, sizeof ncode);
    const auto path = std::filesystem::path(directory) / (std::string(prefixes[stage.stage]) + "_" + key + ".bin");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(header.data()), header.size());
    out.write(reinterpret_cast<const char *>(code.data()), code.size());
    out.write(reinterpret_cast<const char *>(control.data()), nctl);
    if (!out) std::cerr << "[PC Vulkan] Could not capture missing shader " << key << '\n';
}

static const char *nvn_stage_to_xlate_name(uint32_t stage) {
    switch (stage) {
    case NVN_SHADER_STAGE_VERTEX: return "vs";
    case NVN_SHADER_STAGE_FRAGMENT: return "ps";
    case NVN_SHADER_STAGE_GEOMETRY: return "gs";
    case NVN_SHADER_STAGE_TESS_CONTROL: return "hs";
    case NVN_SHADER_STAGE_TESS_EVALUATION: return "ds";
    case NVN_SHADER_STAGE_COMPUTE: return "cs";
    default: return nullptr;
    }
}

static std::string json_escape_str(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", unsigned(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

static std::string hex_encode_bytes(std::span<const uint8_t> data) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(data.size() * 2);
    for (size_t i = 0; i < data.size(); ++i) {
        out[i * 2] = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0xf];
    }
    return out;
}

// True when the file starts with this platform's executable header. A repository checkout
// carries the macOS dmsh_xlate; on Linux it passes X_OK but every exec fails with ENOEXEC.
static bool is_native_executable_format(const std::filesystem::path &p) {
    std::ifstream f(p, std::ios::binary);
    unsigned char m[4] = {};
    if (!f.read(reinterpret_cast<char *>(m), sizeof m)) return false;
#if defined(_WIN32)
    return m[0] == 'M' && m[1] == 'Z';
#elif defined(__APPLE__)
    const uint32_t be = (uint32_t(m[0]) << 24) | (uint32_t(m[1]) << 16) | (uint32_t(m[2]) << 8) | m[3];
    return be == 0xcafebabeu || be == 0xfeedfacfu || be == 0xcffaedfeu || be == 0xfeedfaceu || be == 0xcefaedfeu;
#else
    return m[0] == 0x7f && m[1] == 'E' && m[2] == 'L' && m[3] == 'F';
#endif
}

static bool is_executable_tool(const std::filesystem::path &p) {
    if (p.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec)) return false;
#ifndef _WIN32
    if (::access(p.c_str(), X_OK) != 0) return false;
#endif
    if (!is_native_executable_format(p)) {
        std::cerr << "[RED] [PC Vulkan] Ignoring shader translator " << p.string()
                  << ": not an executable for this platform\n";
        return false;
    }
    return true;
}

static std::filesystem::path find_dmsh_xlate_tool(const std::filesystem::path &shader_dir) {
#ifdef _WIN32
    constexpr const char *kExeName = "dmsh_xlate.exe";
#else
    constexpr const char *kExeName = "dmsh_xlate";
#endif
    std::vector<std::filesystem::path> candidates;
    if (const char *env_xlate = std::getenv("DM_PC_DMSH_XLATE"); env_xlate && *env_xlate)
        candidates.emplace_back(env_xlate);
    if (const char *appdir = std::getenv("APPDIR"); appdir && *appdir)
        candidates.push_back(std::filesystem::path(appdir) / "usr/bin/tools" / kExeName);
    {
        std::error_code ec;
#ifdef _WIN32
        wchar_t buf[32768];
        const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        if (n > 0 && n < std::size(buf)) {
            const auto exe_dir = std::filesystem::path(std::wstring_view(buf, n)).parent_path();
            candidates.push_back(exe_dir / "tools" / kExeName);
            candidates.push_back(exe_dir / kExeName);
        }
#elif defined(__linux__)
        const auto self_exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        if (!ec && !self_exe.empty()) {
            const auto exe_dir = self_exe.parent_path();
            candidates.push_back(exe_dir / "tools" / kExeName);
            candidates.push_back(exe_dir / kExeName);
        }
#endif
    }
    if (!shader_dir.empty()) {
        const auto parent = shader_dir.parent_path();
        if (!parent.empty()) candidates.push_back(parent / "tools" / kExeName);
    }
    for (const auto &c : candidates) {
        if (is_executable_tool(c)) return c;
    }
    return {};
}

enum class XlateRun { Ok, Failed, CannotStart };

static XlateRun run_dmsh_xlate_process(const std::filesystem::path &exe,
                                       const std::filesystem::path &jobs_file,
                                       const std::filesystem::path &out_dir) {
#ifdef _WIN32
    auto quote_win = [](const std::wstring &s) -> std::wstring {
        std::wstring q = L"\"";
        for (wchar_t ch : s) {
            if (ch == L'"') q += L"\\\"";
            else q.push_back(ch);
        }
        q.push_back(L'"');
        return q;
    };
    std::wstring cmd = quote_win(exe.wstring()) + L" " + quote_win(jobs_file.wstring()) + L" " +
                       quote_win(out_dir.wstring());
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul != INVALID_HANDLE_VALUE) {
        si.hStdOutput = nul;
        si.hStdError = nul;
    }
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr,
                                   nul != INVALID_HANDLE_VALUE ? TRUE : FALSE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) return XlateRun::CannotStart;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exit_code == 0 ? XlateRun::Ok : XlateRun::Failed;
#else
    const std::string exe_s = exe.string();
    const std::string jobs_s = jobs_file.string();
    const std::string out_s = out_dir.string();
    // posix_spawn, not fork: the game maps hundreds of GB and holds GBs resident, and fork
    // copies its page tables (tens of ms each time) on the thread that is binding shaders.
    posix_spawn_file_actions_t fa;
    if (::posix_spawn_file_actions_init(&fa) != 0) return XlateRun::CannotStart;
    ::posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    ::posix_spawn_file_actions_adddup2(&fa, STDOUT_FILENO, STDERR_FILENO);
    char *const argv[] = {
        const_cast<char *>(exe_s.c_str()),
        const_cast<char *>(jobs_s.c_str()),
        const_cast<char *>(out_s.c_str()),
        nullptr,
    };
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, exe_s.c_str(), &fa, nullptr, argv, environ);
    ::posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return XlateRun::CannotStart;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return XlateRun::Failed;
    }
    // 127 is the shell convention for "could not exec" (posix_spawn implementations that
    // report exec failure through the child's exit status rather than the return value).
    if (WIFEXITED(status) && WEXITSTATUS(status) == 127) return XlateRun::CannotStart;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? XlateRun::Ok : XlateRun::Failed;
#endif
}

static void write_file_atomic_best_effort(const std::filesystem::path &dst,
                                          std::span<const uint8_t> bytes,
                                          uint64_t tag) {
    std::error_code ec;
    auto tmp = dst;
    tmp += ".tmp." + std::to_string(tag);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        if (!bytes.empty())
            out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmp, ec);
            return;
        }
    }
    std::filesystem::rename(tmp, dst, ec);
    if (ec) std::filesystem::remove(tmp, ec);
}

struct RuntimeXlateJob {
    std::string key;
    uint32_t nvn_stage = 0;
    VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_VERTEX_BIT;
    const char *stage_name = nullptr;
    std::vector<uint8_t> raw_code;
    std::vector<uint8_t> constants;
    bool early_z = false;
    // Populated by dmsh_xlate
    std::vector<uint32_t> spv_words;
    std::string res_json;
    bool ok = false;
};

static bool extract_runtime_xlate_job(pc_aot::HorizonBoot &host, const pc_aot::NvnShaderStageInfo &st,
                                      const std::string &key, RuntimeXlateJob &out) {
    const char *stage_name = nvn_stage_to_xlate_name(st.stage);
    if (!stage_name || !st.code_size || st.code_size >= (1u << 24)) return false;
    const auto control = host.arena.readable_prefix(st.control_address, 0x880);
    uint32_t nctl = 0, ncode = 0;
    bool nvn2 = false;
    if (!pc_aot::nvn_shader_control_lengths(control, nctl, ncode, nvn2) || nvn2 ||
        nctl > control.size() || ncode != st.code_size)
        return false;
    std::vector<uint8_t> code(ncode);
    if (!host.virtual_memory.download(host.arena, st.code_address, code)) return false;
    std::array<uint8_t, 8> check{};
    if (!pc_aot::nvn_compute_shader_key(control.first(nctl), code, check) || check != st.key)
        return false;

    uint32_t c1o = 0, c1t = 0;
    std::memcpy(&c1o, control.data() + 0x700, 4);
    std::memcpy(&c1t, control.data() + 0x704, 4);
    std::vector<uint8_t> constants;
    if (c1o <= c1t && c1t <= ncode)
        constants.assign(code.begin() + c1o, code.begin() + c1t);

    size_t code_off = 0;
    if (st.stage != NVN_SHADER_STAGE_COMPUTE) {
        if (code.size() <= 0x30) return false;
        code_off = 0x30;
    } else if (code.size() >= 0x104 && code[0] == 0x79 && code[1] == 0x56 &&
               code[2] == 0x34 && code[3] == 0x12) {
        code_off = 0x100;
    }
    if (code.size() - code_off < 0x40) return false;

    bool early_z = false;
    if (st.stage == NVN_SHADER_STAGE_FRAGMENT && nctl > 0x718 && control[0x718] != 0 &&
        code.size() - code_off >= 0x50) {
        uint32_t w19 = 0;
        std::memcpy(&w19, code.data() + code_off + 19 * 4, 4);
        early_z = (w19 & 2u) == 0;
    }

    out.key = key;
    out.nvn_stage = st.stage;
    out.vk_stage = nvn_stage_to_vk(st.stage);
    out.stage_name = stage_name;
    out.raw_code.assign(code.begin() + code_off, code.end());
    out.constants = std::move(constants);
    out.early_z = early_z;
    return true;
}

// Returns false only when the translator itself could not be started.
static bool execute_runtime_xlate_batch(const std::filesystem::path &xlate_exe,
                                        const std::filesystem::path &cache_dir,
                                        std::vector<RuntimeXlateJob> &jobs) {
    if (jobs.empty() || xlate_exe.empty()) return true;
    static std::atomic<uint64_t> s_seq{1};
    const uint64_t seq = s_seq.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    const uint64_t pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
    const uint64_t pid = static_cast<uint64_t>(::getpid());
#endif
    const uint64_t tag = (pid << 20) ^ seq;
    std::error_code ec;
    const auto work = std::filesystem::temp_directory_path(ec) /
                      ("inkypaint-rt-spv-" + std::to_string(pid) + "-" + std::to_string(seq));
    if (ec || !std::filesystem::create_directories(work, ec)) return true;

    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() {
            std::error_code remove_ec;
            std::filesystem::remove_all(dir, remove_ec);
        }
    } cleanup{work};

    std::string json = "[";
    for (size_t i = 0; i < jobs.size(); ++i) {
        const auto &j = jobs[i];
        const auto bin_path = work / (j.key + ".bin");
        {
            std::ofstream out(bin_path, std::ios::binary | std::ios::trunc);
            if (!out) return true;
            out.write(reinterpret_cast<const char *>(j.raw_code.data()),
                      static_cast<std::streamsize>(j.raw_code.size()));
            if (!out.good()) return true;
        }
        if (i > 0) json += ",";
        json += "{\"key\":\"";
        json += json_escape_str(j.key);
        json += "\",\"stage\":\"";
        json += j.stage_name;
        json += "\",\"code\":\"";
        json += json_escape_str(bin_path.string());
        json += "\",\"tex\":{},\"img\":{},\"attr\":{},\"fout\":{},\"c1\":\"";
        json += hex_encode_bytes(j.constants);
        json += "\",\"debug\":false,\"nvn_draw_point_size\":";
        json += (j.nvn_stage == NVN_SHADER_STAGE_VERTEX ? "true" : "false");
        json += ",\"reduced\":true,\"no_facts\":true";
        if (j.early_z) json += ",\"early_fragment_tests\":true";
        json += "}";
    }
    json += "]";

    const auto jobs_file = work / "jobs.json";
    {
        std::ofstream out(jobs_file, std::ios::binary | std::ios::trunc);
        if (!out) return true;
        out.write(json.data(), static_cast<std::streamsize>(json.size()));
        if (!out.good()) return true;
    }

    if (run_dmsh_xlate_process(xlate_exe, jobs_file, work) == XlateRun::CannotStart) return false;

    const bool can_cache = !cache_dir.empty();
    if (can_cache) std::filesystem::create_directories(cache_dir, ec);

    for (auto &j : jobs) {
        const auto spv_path = work / (j.key + ".spv");
        std::ifstream sf(spv_path, std::ios::binary | std::ios::ate);
        if (!sf) continue;
        const auto len = sf.tellg();
        if (len < 20 || (len % 4) != 0) continue;
        std::vector<uint8_t> spv_bytes(static_cast<size_t>(len));
        sf.seekg(0);
        if (!sf.read(reinterpret_cast<char *>(spv_bytes.data()), len)) continue;
        j.spv_words.resize(spv_bytes.size() / 4);
        std::memcpy(j.spv_words.data(), spv_bytes.data(), spv_bytes.size());

        std::vector<uint8_t> res_bytes;
        if (std::ifstream rf(work / (j.key + ".res.json"), std::ios::binary | std::ios::ate); rf) {
            const auto rlen = rf.tellg();
            if (rlen > 0) {
                res_bytes.resize(static_cast<size_t>(rlen));
                rf.seekg(0);
                if (rf.read(reinterpret_cast<char *>(res_bytes.data()), rlen))
                    j.res_json.assign(reinterpret_cast<const char *>(res_bytes.data()), res_bytes.size());
                else
                    res_bytes.clear();
            }
        }
        if (can_cache) {
            // The .spv goes last: it is what marks a shader as present, and the shader pack builder
            // (shader_pack.cpp) running beside the game would otherwise take it without its
            // resources and constants, and keep it that way on every later boot.
            if (!res_bytes.empty())
                write_file_atomic_best_effort(cache_dir / (j.key + ".res.json"), res_bytes, tag);
            if (!j.constants.empty())
                write_file_atomic_best_effort(cache_dir / (j.key + ".c1"), j.constants, tag);
            write_file_atomic_best_effort(cache_dir / (j.key + ".spv"), spv_bytes, tag);
        }
        j.ok = true;
    }
    return true;
}

void VulkanNvnEngine::on_program_set_shaders(const pc_aot::NvnProgramInfo &program) {
    std::unique_lock lock(mutex_);

    // Translate any runtime-only Maxwell shaders (e.g. code mod overlays / custom shaders not in
    // the pre-exported RomFS pack) via dmsh_xlate and persist them into shader_dir_ for reuse.
    {
        std::vector<RuntimeXlateJob> pending;
        std::unordered_set<std::string> seen_keys;
        for (uint32_t i = 0; i < program.stage_count && i < program.stages.size(); ++i) {
            const auto &st = program.stages[i];
            if (!st.has_key) continue;
            const auto vk_stage = nvn_stage_to_vk(st.stage);
            const std::string key = st.hex_key();
            if (shader_lib_.find_or_load(key, vk_stage)) continue;
            if (failed_xlate_keys_.contains(key) || !seen_keys.insert(key).second) continue;
            if (!dmsh_xlate_searched_) {
                dmsh_xlate_searched_ = true;
                dmsh_xlate_path_ = find_dmsh_xlate_tool(shader_lib_.shader_dir());
                if (!dmsh_xlate_path_.empty()) {
                    std::cerr << "[PC Vulkan] Runtime shader translator: "
                              << dmsh_xlate_path_.string() << '\n';
                }
            }
            if (dmsh_xlate_path_.empty()) break;
            RuntimeXlateJob job{};
            if (extract_runtime_xlate_job(horizon_, st, key, job)) {
                pending.push_back(std::move(job));
            } else {
                failed_xlate_keys_.insert(key);
            }
        }
        if (!pending.empty()) {
            const auto xlate_exe = dmsh_xlate_path_;
            const auto cache_dir = shader_lib_.shader_dir();
            lock.unlock();
            const bool started = execute_runtime_xlate_batch(xlate_exe, cache_dir, pending);
            lock.lock();
            if (!started && !dmsh_xlate_path_.empty()) {
                std::cerr << "[RED] [PC Vulkan] Runtime shader translator " << dmsh_xlate_path_.string()
                          << " could not be started; shaders missing from the pack stay missing this session\n";
                dmsh_xlate_path_.clear();
            }
            uint32_t batch_ok = 0;
            for (const auto &j : pending) {
                if (j.ok && shader_lib_.register_spirv(j.key, j.vk_stage, j.spv_words, j.res_json, j.constants)) {
                    ++batch_ok;
                    ++runtime_xlate_count_;
                    if (runtime_xlate_count_ <= 8) {
                        std::cerr << "[PC Vulkan] Runtime-translated shader " << j.key
                                  << " (" << j.stage_name << ", " << (j.spv_words.size() * 4) << " bytes)\n";
                    } else if (runtime_xlate_count_ % 50 == 0) {
                        std::cerr << "[PC Vulkan] Runtime-translated " << runtime_xlate_count_
                                  << " shader(s) so far (cached in " << cache_dir.string() << ")\n";
                    }
                } else {
                    failed_xlate_keys_.insert(j.key);
                }
            }
            (void)batch_ok;
        }
    }

    BoundProgram bp{};
    bp.serial = program.serial;
    std::vector<const CompiledShader *> gfx_stages;
    for (uint32_t i = 0; i < program.stage_count && i < program.stages.size(); ++i) {
        const auto &st = program.stages[i];
        if (!st.has_key) continue;
        const auto vk_stage = nvn_stage_to_vk(st.stage);
        const std::string key = st.hex_key();
        const auto *compiled = shader_lib_.find_or_load(key, vk_stage);
        if (!compiled) {
            bp.stages_complete = false;
            bp.missing_stages |= 1u << (st.stage & 7u);
            if (missing_shader_keys_.insert(key).second) {
                std::cerr << "[RED] Missing PC SPIR-V shader " << key << " (stage " << st.stage << ")\n";
                capture_missing_shader(horizon_, st, key);
            }
            continue;
        }
        switch (st.stage) {
        case NVN_SHADER_STAGE_VERTEX: bp.vs = compiled; gfx_stages.push_back(compiled); break;
        case NVN_SHADER_STAGE_FRAGMENT: bp.fs = compiled; gfx_stages.push_back(compiled); break;
        case NVN_SHADER_STAGE_GEOMETRY: bp.gs = compiled; gfx_stages.push_back(compiled); break;
        case NVN_SHADER_STAGE_TESS_CONTROL: bp.tcs = compiled; gfx_stages.push_back(compiled); break;
        case NVN_SHADER_STAGE_TESS_EVALUATION: bp.tes = compiled; gfx_stages.push_back(compiled); break;
        case NVN_SHADER_STAGE_COMPUTE: bp.cs = compiled; break;
        default: break;
        }
    }
    if (!gfx_stages.empty()) {
        bp.gfx_layout = &shader_lib_.layout_for(gfx_stages);
        bp.writes_storage = std::any_of(gfx_stages.begin(), gfx_stages.end(),
                                        [](const CompiledShader *shader) { return shader->writes_storage; });
    }
    if (bp.fs) {
        const CompiledShader *prev_stage = bp.gs ? bp.gs : (bp.tes ? bp.tes : bp.vs);
        bp.default_fs_module = shader_lib_.fragment_module(*bp.fs, 0u, prev_stage);
    }
    bp.screen_ui = bp.vs && screen_ui_shaders_.contains(bp.vs->key);
    if (bp.cs) {
        const CompiledShader *cs_arr[1] = {bp.cs};
        bp.cs_layout = &shader_lib_.layout_for(cs_arr);
        if (const auto it = compute_pipelines_.find(bp.cs->module); it != compute_pipelines_.end()) {
            bp.compute_pipeline = it->second;
        } else if (!pending_compute_pipelines_.contains(bp.cs->module)) {
            const VkShaderModule cs_mod = bp.cs->module;
            const VkPipelineLayout cs_lay = bp.cs_layout->pipeline_layout;
            const uint64_t cs_threads = uint64_t(bp.cs->local_size[0]) * bp.cs->local_size[1] * bp.cs->local_size[2];
            auto build_cs = [this, cs_mod, cs_lay, cs_threads](VkPipelineCreateFlags flags) {
                PipelineResult res{};
                std::unique_lock driver_lock(pipeline_driver_mutex_, std::defer_lock);
                if (!enter_pipeline_driver(driver_lock, flags)) return res;
                VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                cpi.flags = flags;
                cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                cpi.stage.module = cs_mod;
                cpi.stage.pName = "main";
#ifdef VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME
                static constexpr VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT kSubgroup32{
                    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT, nullptr, 32};
                if ((subgroup32_stages_ & VK_SHADER_STAGE_COMPUTE_BIT) &&
                    cs_threads <= 32ull * max_workgroup_subgroups_)
                    cpi.stage.pNext = &kSubgroup32;
#else
                (void)cs_threads;
#endif
                cpi.layout = cs_lay;
                VkPipelineCreationFeedbackCreateInfo feedback_info{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
                if (supports_pipeline_feedback_) {
                    feedback_info.pPipelineCreationFeedback = &res.feedback;
                    cpi.pNext = &feedback_info;
                }
                const auto start = std::chrono::steady_clock::now();
                const VkResult vr = vkCreateComputePipelines(device_, shader_lib_.pipeline_cache(), 1, &cpi, nullptr, &res.pipeline);
                res.elapsed = std::chrono::steady_clock::now() - start;
                if (vr != VK_SUCCESS && vr != VK_PIPELINE_COMPILE_REQUIRED)
                    res.error = "vkCreateComputePipelines failed";
                return res;
            };
            bool queued = false;
            if (supports_pipeline_cache_control_ && config_.async_pipelines && !config_.prewarm_frames) {
                const auto cached = build_cs(VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
                if (cached.pipeline) {
                    bp.compute_pipeline = cached.pipeline;
                    compute_pipelines_.emplace(cs_mod, cached.pipeline);
                    record_pipeline_creation(cached.elapsed, cached.feedback, true);
                    queued = true;
                } else if (!cached.error) {
                    std::packaged_task<PipelineResult()> job([build_cs] { return build_cs(0); });
                    auto fut = job.get_future();
                    if (enqueue_pipeline_work(std::packaged_task<void()>(std::move(job)))) {
                        pending_compute_pipelines_.emplace(cs_mod, std::move(fut));
                        ++stats_.async_pipeline_jobs;
                        queued = true;
                    }
                }
            }
            if (!queued) {
                const auto res = build_cs(0);
                if (res.pipeline) {
                    bp.compute_pipeline = res.pipeline;
                    compute_pipelines_.emplace(cs_mod, res.pipeline);
                    record_pipeline_creation(res.elapsed, res.feedback);
                }
            }
        }
    }
    auto [pit, inserted] = programs_.insert_or_assign(program.serial, bp);
    (void)inserted;
    if (program.serial == bound_gfx_program_) bound_gfx_prog_ = &pit->second;
}

void VulkanNvnEngine::on_program_finalize(uint64_t serial) {
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    if (serial == bound_gfx_program_) bound_gfx_prog_ = nullptr;
    programs_.erase(serial);
}

void VulkanNvnEngine::materialize_pool_buffer(PoolEntry &pool) {
    if (pool.gpu.buffer || !pool.size) return;
    if (pool.device_local) {
        materialize_device_local_pool(pool);
        return;
    }
    const uint64_t storage_addr = pool.storage_addr;
    const uint64_t size = pool.size;
    const bool cpu_cached = !(pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED);
    // On Linux Mesa RADV, every VK_EXT_external_memory_host (AMDGPU_GEM_USERPTR) allocation adds
    // ~8 us/MiB to EVERY vkQueueSubmit in amdgpu_cs_parser_bos. CPU_CACHED pools supply explicit
    // FlushMappedRange calls (and are mirrored into VRAM), so backing them with regular HOST_VISIBLE
    // buffers keeps vkQueueSubmit overhead near zero while CPU_UNCACHED buffer pools stay zero-copy.
    const bool want_host_import = supports_external_memory_host_ && pfn_get_host_ptr_props_ &&
        !(is_radv_ && cpu_cached && !force_host_import_);
#ifdef VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME
    if (want_host_import && (size % host_mem_align_ == 0) && storage_addr <= UINT64_MAX - size) {
        const auto first_after = pools_by_storage_.lower_bound(storage_addr + size);
        const bool overlaps_import = std::any_of(pools_by_storage_.begin(), first_after, [&](const auto &item) {
            const auto &other = item.second;
            return &other != &pool && other.host_imported && other.storage_addr + other.size > storage_addr;
        });
        const auto host_range = horizon_.arena.writable(storage_addr, size);
        if (!overlaps_import && host_range.size() == size) {
            void *host_ptr = host_range.data();
            if (reinterpret_cast<uintptr_t>(host_ptr) % host_mem_align_ == 0) {
                VkExternalMemoryBufferCreateInfo emb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
                emb.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
                VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                bi.pNext = &emb;
                bi.size = size;
                bi.usage = PoolBufferUsage;
                bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                VkBuffer buf = VK_NULL_HANDLE;
                const VkResult create_result = vkCreateBuffer(device_, &bi, nullptr, &buf);
                if (create_result == VK_ERROR_DEVICE_LOST) vk_check_dev(create_result, "create host import buffer");
                if (create_result == VK_SUCCESS) {
                    VkMemoryRequirements req{};
                    vkGetBufferMemoryRequirements(device_, buf, &req);
                    VkMemoryHostPointerPropertiesEXT hpp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
                    const auto props_result = req.size <= size
                        ? pfn_get_host_ptr_props_(device_, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                  host_ptr, &hpp)
                        : VK_ERROR_INVALID_EXTERNAL_HANDLE;
                    if (props_result == VK_ERROR_DEVICE_LOST) {
                        vkDestroyBuffer(device_, buf, nullptr);
                        vk_check_dev(props_result, "query host import properties");
                    }
                    if (props_result == VK_SUCCESS) {
                        const uint32_t valid_bits = req.memoryTypeBits & hpp.memoryTypeBits;
                        uint32_t mem_idx = UINT32_MAX;
                        const VkMemoryPropertyFlags pref = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
                        for (uint32_t i = 0; i < memory_properties_.memoryTypeCount; ++i) {
                            if ((valid_bits & (1u << i)) && (memory_properties_.memoryTypes[i].propertyFlags & pref) == pref) {
                                mem_idx = i;
                                break;
                            }
                        }
                        if (mem_idx != UINT32_MAX) {
                            VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
                            imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
                            imp.pHostPointer = host_ptr;
                            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                            ai.pNext = &imp;
                            ai.allocationSize = size;
                            ai.memoryTypeIndex = mem_idx;
                            VkDeviceMemory mem = VK_NULL_HANDLE;
                            const auto alloc_result = vkAllocateMemory(device_, &ai, nullptr, &mem);
                            if (alloc_result == VK_ERROR_DEVICE_LOST) {
                                vkDestroyBuffer(device_, buf, nullptr);
                                vk_check_dev(alloc_result, "allocate host import memory");
                            }
                            if (alloc_result == VK_SUCCESS) {
                                const auto bind_result = vkBindBufferMemory(device_, buf, mem, 0);
                                if (bind_result == VK_SUCCESS) {
                                    pool.host_imported = true;
                                    pool.gpu = {buf, mem, host_ptr, size, true};
                                    host_imported_bytes_ += size;
                                } else {
                                    vkFreeMemory(device_, mem, nullptr);
                                    if (bind_result == VK_ERROR_DEVICE_LOST) {
                                        vkDestroyBuffer(device_, buf, nullptr);
                                        vk_check_dev(bind_result, "bind host import buffer");
                                    }
                                }
                            }
                        }
                    }
                    if (!pool.host_imported) vkDestroyBuffer(device_, buf, nullptr);
                }
            }
        }
    }
#else
    (void)want_host_import;
#endif
    if (!pool.host_imported) {
        pool.gpu = create_buffer(size, PoolBufferUsage,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
        const auto src = horizon_.arena.readable_prefix(storage_addr, size);
        if (src.size() == size) std::memcpy(pool.gpu.mapped, src.data(), size);
        if (cpu_cached) pool.uses_explicit_flush = true;
        if (!pool.counted_non_imported && !(pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) {
            pool.counted_non_imported = true;
            non_imported_cpu_pools_.fetch_add(1, std::memory_order_release);
        }
    }
}

void VulkanNvnEngine::materialize_device_local_pool(PoolEntry &pool) {
    if (pool.gpu.buffer || !pool.size) return;
    // The first buffer bind in a pool the CPU cannot reach allocates its whole size in VRAM at once.
    std::cerr << "[PC Vulkan] device-local pool 0x" << std::hex << pool.storage_addr << std::dec
              << " of " << (pool.size >> 20) << " MiB, first bind\n";
    const VkBufferUsageFlags usage =
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    pool.gpu = create_buffer(pool.size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);

    // Upload any non-zero initial data placed in guest storage before nvnMemoryPoolInitialize.
    const auto src = horizon_.arena.readable_prefix(pool.storage_addr, pool.size);
    if (src.size() != pool.size || !upload_cmd_ || !upload_fence_) return;
    size_t first_nz = pool.size, last_nz = 0;
    const size_t qwords = pool.size / 8;
    const auto *qw = reinterpret_cast<const uint64_t *>(src.data());
    for (size_t i = 0; i < qwords; ++i) {
        if (qw[i]) { first_nz = i * 8; break; }
    }
    if (first_nz < pool.size) {
        for (size_t i = qwords; i-- > first_nz / 8;) {
            if (qw[i]) { last_nz = (i + 1) * 8; break; }
        }
    }
    for (size_t i = qwords * 8; i < pool.size; ++i) {
        if (src[i]) {
            if (first_nz > i) first_nz = i & ~size_t(3);
            last_nz = pool.size;
        }
    }
    if (first_nz >= last_nz) return;
    const size_t total = last_nz - first_nz;
    const size_t chunk_cap = std::min<size_t>(total, 32 * 1024 * 1024);
    BufferAlloc stg = create_buffer(chunk_cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    for (size_t off = 0; off < total; off += chunk_cap) {
        const size_t len = std::min(chunk_cap, total - off);
        std::memcpy(stg.mapped, src.data() + first_nz + off, len);
        vk_check(vkResetFences(device_, 1, &upload_fence_), "reset vram upload fence", &device_lost_);
        vk_check(vkResetCommandBuffer(upload_cmd_, 0), "reset vram upload cmd", &device_lost_);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(upload_cmd_, &bi), "begin vram upload", &device_lost_);
        VkBufferCopy cp{0, first_nz + off, len};
        vkCmdCopyBuffer(upload_cmd_, stg.buffer, pool.gpu.buffer, 1, &cp);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                           VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                           VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(upload_cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        vk_check(vkEndCommandBuffer(upload_cmd_), "end vram upload", &device_lost_);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &upload_cmd_;
        vk_check(submit_graphics(si, upload_fence_), "submit vram upload", &device_lost_);
        vk_check(vkWaitForFences(device_, 1, &upload_fence_, VK_TRUE, UINT64_MAX), "wait vram upload", &device_lost_);
    }
    destroy_buffer(stg);
}

uint32_t VulkanNvnEngine::ub_page_lookup(uint64_t page) const noexcept {
    if (ub_page_table_.empty()) return UINT32_MAX;
    const size_t mask = ub_page_table_.size() - 1;
    size_t i = static_cast<size_t>((page * 0x9e3779b97f4a7c15ull) >> 40) & mask;
    for (;;) {
        const auto &e = ub_page_table_[i];
        if (e.page == page) return e.bucket;
        if (e.page == UINT64_MAX) return UINT32_MAX;
        i = (i + 1) & mask;
    }
}

void VulkanNvnEngine::ub_page_rehash(size_t want) {
    size_t cap = 64;
    while (cap < want * 2) cap <<= 1;
    std::vector<UbPageEntry> next(cap);
    for (const auto &e : ub_page_table_) {
        if (e.page == UINT64_MAX) continue;
        size_t i = static_cast<size_t>((e.page * 0x9e3779b97f4a7c15ull) >> 40) & (cap - 1);
        while (next[i].page != UINT64_MAX) i = (i + 1) & (cap - 1);
        next[i] = e;
    }
    ub_page_table_ = std::move(next);
}

uint32_t VulkanNvnEngine::ub_page_insert(uint64_t page) {
    if (ub_page_table_.empty() || uint64_t(ub_page_table_count_) * 2 >= ub_page_table_.size())
        ub_page_rehash(static_cast<size_t>(ub_page_table_count_) + 1);
    const size_t mask = ub_page_table_.size() - 1;
    size_t i = static_cast<size_t>((page * 0x9e3779b97f4a7c15ull) >> 40) & mask;
    for (;;) {
        auto &e = ub_page_table_[i];
        if (e.page == page) return e.bucket;
        if (e.page == UINT64_MAX) {
            e.page = page;
            e.bucket = static_cast<uint32_t>(ub_page_buckets_.size());
            ub_page_buckets_.emplace_back();
            ++ub_page_table_count_;
            dirty_ub_pages_.push_back(page);
            return e.bucket;
        }
        i = (i + 1) & mask;
    }
}

bool VulkanNvnEngine::read_guest_ubo_bytes(uint64_t addr, void *dst, size_t len) const {
    if (!addr || !len || len > UINT64_MAX - addr) return false;
    auto bytes = std::span<uint8_t>(static_cast<uint8_t *>(dst), len);
    if (dirty_ub_pages_.empty())
        return horizon_.virtual_memory.download(horizon_.arena, addr, bytes);

    // Resolve each page separately. The newest overlapping write owns its bytes,
    // even when it replaces only half of a previously written 64-bit handle.
    const size_t first = std::min<size_t>(len, 4096 - (addr & 4095));
    if (first < len)
        return read_guest_ubo_bytes(addr, dst, first) &&
               read_guest_ubo_bytes(addr + first, bytes.data() + first, len - first);
    const uint64_t page = addr >> 12;
    if (page >= dirty_ub_min_page_ && page <= dirty_ub_max_page_) {
        const uint32_t bucket_id = ub_page_lookup(page);
        if (bucket_id != UINT32_MAX) {
            for (auto idx = ub_page_buckets_[bucket_id].idxs.rbegin();
                 idx != ub_page_buckets_[bucket_id].idxs.rend(); ++idx) {
                const auto &u = pending_ub_updates_[*idx];
                const auto lo = std::max(addr, u.addr);
                const auto hi = std::min<uint64_t>(addr + len, u.addr + u.size);
                if (lo >= hi) continue;
                std::memcpy(bytes.data() + (lo - addr), pending_ub_data_.data() + u.data_off +
                            (lo - u.addr), hi - lo);
                return (lo == addr || read_guest_ubo_bytes(addr, dst, lo - addr)) &&
                       (hi == addr + len || read_guest_ubo_bytes(hi, bytes.data() + (hi - addr),
                                                                addr + len - hi));
            }
        }
    }
    return horizon_.virtual_memory.download(horizon_.arena, addr, bytes);
}

uint64_t VulkanNvnEngine::pending_ub_range_gen(uint64_t addr, uint64_t size) const {
    if (dirty_ub_pages_.empty() || !addr || !size) return 0;
    const uint64_t p0 = addr >> 12;
    const uint64_t p1 = (addr + size - 1) >> 12;
    if (p1 < dirty_ub_min_page_ || p0 > dirty_ub_max_page_) return 0;
    // Descriptor preparation and binding query the same ranges within one replay.
    auto &memo = ub_range_memo_[((addr >> 8) ^ (addr >> 15) ^ size) & (ub_range_memo_.size() - 1)];
    if (memo.addr == addr && memo.size == size && memo.epoch == submit_epoch_ &&
        memo.shadow_gen == ub_shadow_gen_)
        return memo.result;
    uint64_t combined = 0;
    bool overlaps = false;
    for (uint64_t p = std::max(p0, dirty_ub_min_page_); p <= std::min(p1, dirty_ub_max_page_); ++p) {
        const uint32_t bucket_id = ub_page_lookup(p);
        if (bucket_id == UINT32_MAX) continue;
        const auto &bucket = ub_page_buckets_[bucket_id];
        // Every indexed write touches its page. Only the two partial boundary
        // pages can require an exact byte-range check.
        if (p > p0 && p < p1) overlaps = true;
        if (!overlaps) {
            for (auto index = bucket.idxs.rbegin(); index != bucket.idxs.rend(); ++index) {
                const auto &u = pending_ub_updates_[*index];
                if (u.addr < addr + size && u.addr + u.size > addr) {
                    overlaps = true;
                    break;
                }
            }
        }
        combined = mix64(combined, bucket.gen);
    }
    const uint64_t result = overlaps ? (combined ? combined : 1ull) : 0ull;
    memo = {addr, size, submit_epoch_, ub_shadow_gen_, result};
    return result;
}

void VulkanNvnEngine::flush_pending_ub_updates(VkCommandBuffer cmd) {
    if (!pending_unflushed_ubs_ || !cmd) return;
    RecPhase ph(rec_prof_sample_, &rec_prof_ub_ms_);
    const auto t_ub0 = std::chrono::steady_clock::now();
    end_render_pass(cmd);
    constexpr VkPipelineStageFlags buffer_users = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT;
    // Draws before the first inline update may still read the real pool buffer.
    // Finish those reads and any earlier buffer writes before publishing shadows.
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, buffer_users, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &before, 0, nullptr, 0, nullptr);

    // Only overlapping writes need ordering within this batch. Reuse a flat vector
    // instead of std::map to avoid hundreds of red-black tree heap allocations per submit.
    ub_flush_spans_.clear();
    auto order_write = [&](const pc_nvn_buffer &dst, VkDeviceSize size) {
        const VkDeviceSize start = dst.offset;
        const VkDeviceSize end = dst.offset + size;
        bool overlaps = false;
        for (const auto &s : ub_flush_spans_) {
            if (s.buffer == dst.buffer && s.start < end && s.end > start) {
                overlaps = true;
                break;
            }
        }
        if (overlaps) {
            VkMemoryBarrier transfer{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            transfer.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 1, &transfer, 0, nullptr, 0, nullptr);
            ub_flush_spans_.clear();
        }
        ub_flush_spans_.push_back({dst.buffer, start, end});
    };
    bool wrote_any = false;
    auto write_ub_target = [&](const pc_nvn_buffer &dst, const uint8_t *src_ptr, uint64_t sz) {
        if (!dst.buffer || sz > dst.available) return;
        if (sz <= 65536 && (dst.offset % 4 == 0) && (sz % 4 == 0)) {
            order_write(dst, sz);
            vkCmdUpdateBuffer(cmd, dst.buffer, dst.offset, sz, src_ptr);
            wrote_any = true;
        } else if (active_slot_) {
            VkBuffer stg_buf = VK_NULL_HANDLE;
            VkDeviceSize stg_off = 0;
            uint8_t *stg_ptr = nullptr;
            if (allocate_staging(*active_slot_, sz, 16, stg_buf, stg_off, stg_ptr)) {
                std::memcpy(stg_ptr, src_ptr, sz);
                order_write(dst, sz);
                VkBufferCopy copy{stg_off, dst.offset, sz};
                vkCmdCopyBuffer(cmd, stg_buf, dst.buffer, 1, &copy);
                wrote_any = true;
            }
        }
    };
    for (auto &u : pending_ub_updates_) {
        if (u.flushed || !u.size) continue;
        u.flushed = true;
        pc_nvn_buffer dst_gpu{}, dst_mirror{};
        resolve_guest_buffer_with_mirror(u.addr, &dst_gpu, &dst_mirror);
        const uint8_t *src_ptr = pending_ub_data_.data() + u.data_off;
        write_ub_target(dst_gpu, src_ptr, u.size);
        if (dst_mirror.buffer) write_ub_target(dst_mirror, src_ptr, u.size);
    }
    pending_unflushed_ubs_ = 0;
    if (wrote_any) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                           VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                           VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT |
                           VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             buffer_users | VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    acc_ub_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_ub0).count();
}

void VulkanNvnEngine::rebuild_pools_sorted() {
    pools_sorted_.clear();
    pools_sorted_.reserve(pools_by_storage_.size());
    for (auto &[addr, pool] : pools_by_storage_) {
        pools_sorted_.push_back({addr, &pool});
    }
}

VulkanNvnEngine::PoolEntry *VulkanNvnEngine::find_buffer_pool(uint64_t addr, VkDeviceSize &offset,
                                                             VkDeviceSize &available) {
    if (!addr) return nullptr;
    // Use cached physical pools and sparse runs while the virtual mappings are unchanged.
    const uint64_t vm_gen = horizon_.virtual_memory.generation();
    const uint64_t page = addr >> 12;
    auto &page_entry = pool_page_cache_[(page ^ (page >> 12)) & (pool_page_cache_.size() - 1)];
    const auto contains = [addr, vm_gen](const PoolMru &entry) {
        return entry.pool && addr >= entry.start && addr < entry.end && entry.vmem_gen == vm_gen;
    };
    const auto use_cached = [addr, &offset, &available](const PoolMru &entry) {
        offset = entry.base_off + (addr - entry.start);
        available = entry.available_end - addr;
        return entry.pool;
    };
    if (contains(page_entry)) [[likely]] return use_cached(page_entry);
    for (const auto &m : pool_mru_) {
        if (contains(m)) {
            page_entry = m;
            return use_cached(m);
        }
    }

    uint64_t vs = 0, ve = 0, pb = 0;
    if (!horizon_.virtual_memory.lookup_contiguous_run(addr, 1, vs, ve, pb)) return nullptr;
    const uint64_t phys = pb + (addr - vs);
    const auto next = std::upper_bound(pools_sorted_.begin(), pools_sorted_.end(), phys,
        [](uint64_t target, const PoolRange &r) { return target < r.start; });
    if (next == pools_sorted_.begin()) return nullptr;
    auto &pool = *(next - 1)->pool;
    if (phys - pool.storage_addr >= pool.size) return nullptr;
    if (!pool.gpu.buffer) materialize_pool_buffer(pool);

    offset = phys - pool.storage_addr;
    available = pool.size - offset;
    uint64_t prefix = offset;
    if (pb != vs) {
        // A sparse run can start before the backing buffer. Treat only its intersection
        // with the buffer as cached so a later lookup cannot underflow the Vulkan offset.
        prefix = std::min(addr - vs, offset);
        available = std::min(available, ve - addr);
    }
    if ((pool.host_imported || pool.device_local || pool.uses_explicit_flush) && pool.gpu.buffer) {
        // A later pool can alias the same backing range. Stop cache hits where
        // the ordered lookup would start selecting that pool.
        const uint64_t coverage = next == pools_sorted_.end()
            ? available : std::min(available, next->start - phys);
        page_entry = {addr - prefix, addr + coverage, addr + available, offset - prefix, vm_gen, &pool};
        pool_mru_[pool_mru_next_++ & (pool_mru_.size() - 1)] = page_entry;
    }
    return &pool;
}

void VulkanNvnEngine::resolve_guest_buffer_with_mirror(uint64_t addr, pc_nvn_buffer *out_gpu, pc_nvn_buffer *out_mirror) {
    *out_gpu = {};
    if (out_mirror) *out_mirror = {};
    VkDeviceSize offset = 0, available = 0;
    const auto *pool = find_buffer_pool(addr, offset, available);
    if (!pool) return;
    *out_gpu = {pool->gpu.buffer, offset, available};
    if (out_mirror && pool->mirror.buffer) *out_mirror = {pool->mirror.buffer, offset, available};
}

void VulkanNvnEngine::resolve_guest_buffer(uint64_t addr, VkBufferUsageFlags usage, pc_nvn_buffer *out) {
    *out = {};
    VkDeviceSize offset = 0, available = 0;
    auto *pool = find_buffer_pool(addr, offset, available);
    if (!pool) return;
    // Non-imported CPU pools have a separate allocation and refresh on first bind.
    if (!pool->host_imported && !pool->device_local && !(pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) &&
        !pool->uses_explicit_flush && pool->last_sync_epoch != submit_epoch_) {
        const auto src = horizon_.arena.readable_prefix(pool->storage_addr, pool->size);
        if (src.size() == pool->size) std::memcpy(pool->gpu.mapped, src.data(), pool->size);
        pool->last_sync_epoch = submit_epoch_;
    }
    const bool writable_usage = (usage & (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) != 0;
    if (writable_usage) {
        if (pool->mirror.buffer || pool->mirror_wanted || !pool->mirror_ineligible) demote_pool_mirror(*pool);
    } else if (!pool->mirror.buffer && !pool->mirror_wanted && can_mirror_pool(*pool)) {
        pool->mirror_wanted = true;
    }
    const VkBuffer buffer = pool->mirror.buffer ? pool->mirror.buffer : pool->gpu.buffer;
    *out = {buffer, offset, available};
}

void VulkanNvnEngine::transition_image(VkCommandBuffer cmd, CachedTexture &tex, VkImageLayout new_layout) {
    if (tex.layout == new_layout) return;
    auto layout_stage_access = [](VkImageLayout l, VkPipelineStageFlags &stage, VkAccessFlags &access) {
        switch (l) {
        case VK_IMAGE_LAYOUT_UNDEFINED:
            stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            access = 0;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            access = VK_ACCESS_TRANSFER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            access = VK_ACCESS_TRANSFER_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            break;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
            stage = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
            access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT:
            stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
            access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                     VK_ACCESS_SHADER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            stage = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            access = VK_ACCESS_SHADER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
            stage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
            access = 0;
            break;
        default: // GENERAL
            stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                     VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            break;
        }
    };
    VkPipelineStageFlags src_stage = 0, dst_stage = 0;
    VkAccessFlags src_access = 0, dst_access = 0;
    layout_stage_access(tex.layout, src_stage, src_access);
    layout_stage_access(new_layout, dst_stage, dst_access);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = tex.layout;
    b.newLayout = new_layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = tex.image;
    b.subresourceRange = {tex.aspect, 0, tex.levels, 0, tex.layers};
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
    tex.layout = new_layout;
}

VkFormat VulkanNvnEngine::resolve_depth_format(VkFormat vk) const noexcept {
    if (vk == VK_FORMAT_D24_UNORM_S8_UINT && !supports_d24_s8_) return VK_FORMAT_D32_SFLOAT_S8_UINT;
    if (vk == VK_FORMAT_X8_D24_UNORM_PACK32 && !supports_x8_d24_) return VK_FORMAT_D32_SFLOAT;
    return vk;
}

constexpr uint32_t kLinearBandRows = 256;

#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__clang__) || defined(__GNUC__))
#if defined(__clang__)
__attribute__((target("sse4.2,crc32")))
#else
__attribute__((target("sse4.2")))
#endif
static uint64_t linear_band_hash_crc32(const uint8_t *bp, size_t blen) noexcept {
    auto read_u64 = [](const uint8_t *p) noexcept -> uint64_t {
        uint64_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v;
    };
    uint64_t c0 = 0x1469598103934665ull;
    uint64_t c1 = 0x9e3779b97f4a7c15ull;
    uint64_t c2 = 0xbf58476d1ce4e5b9ull;
    uint64_t c3 = 0x94d049bb133111ebull;
    const size_t nq = blen / 8;
    size_t q = 0;
    for (; q + 4 <= nq; q += 4) {
        c0 = _mm_crc32_u64(c0, read_u64(bp + (q + 0) * 8));
        c1 = _mm_crc32_u64(c1, read_u64(bp + (q + 1) * 8));
        c2 = _mm_crc32_u64(c2, read_u64(bp + (q + 2) * 8));
        c3 = _mm_crc32_u64(c3, read_u64(bp + (q + 3) * 8));
    }
    uint64_t h = c0 ^ (c1 << 17) ^ (c2 << 33) ^ (c3 * 0x9e3779b97f4a7c15ull);
    for (; q < nq; ++q) h = _mm_crc32_u64(h, read_u64(bp + q * 8));
    for (size_t t = nq * 8; t < blen; ++t) h = _mm_crc32_u8(static_cast<uint32_t>(h), bp[t]) ^ (h >> 32);
    return h;
}
#endif

static uint64_t linear_band_hash(const uint8_t *bp, size_t blen) {
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__clang__) || defined(__GNUC__))
    static const bool has_sse42 = []() {
        unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
        return __get_cpuid(1, &eax, &ebx, &ecx, &edx) != 0 && (ecx & bit_SSE4_2) != 0;
    }();
    if (has_sse42) return linear_band_hash_crc32(bp, blen);
#endif
    auto read_u64 = [](const uint8_t *p) noexcept -> uint64_t {
        uint64_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v;
    };
    uint64_t h0 = 14695981039346656037ull;
    uint64_t h1 = 14695981039346656037ull ^ 0x9e3779b97f4a7c15ull;
    uint64_t h2 = 14695981039346656037ull ^ 0xbf58476d1ce4e5b9ull;
    uint64_t h3 = 14695981039346656037ull ^ 0x94d049bb133111ebull;
    const size_t nq = blen / 8;
    size_t q = 0;
    for (; q + 4 <= nq; q += 4) {
        const uint64_t v0 = read_u64(bp + (q + 0) * 8);
        const uint64_t v1 = read_u64(bp + (q + 1) * 8);
        const uint64_t v2 = read_u64(bp + (q + 2) * 8);
        const uint64_t v3 = read_u64(bp + (q + 3) * 8);
        h0 = (h0 ^ v0) * 1099511628211ull;
        h1 = (h1 ^ v1) * 1099511628211ull;
        h2 = (h2 ^ v2) * 1099511628211ull;
        h3 = (h3 ^ v3) * 1099511628211ull;
    }
    uint64_t h = h0 ^ (h1 * 0x9e3779b97f4a7c15ull) ^
                 (h2 * 0xbf58476d1ce4e5b9ull) ^ (h3 * 0x94d049bb133111ebull);
    for (; q < nq; ++q) {
        const uint64_t v = read_u64(bp + q * 8);
        h = (h ^ v) * 1099511628211ull;
    }
    for (size_t t = nq * 8; t < blen; ++t) {
        h = (h ^ bp[t]) * 1099511628211ull;
    }
    return h;
}

VulkanNvnEngine::CachedTexture *VulkanNvnEngine::get_or_create_texture(const pc_aot::NvnTexture &tex,
                                                                       bool upload_from_guest,
                                                                       VkCommandBuffer cmd) {
    // A first use as a render target or partial copy destination must preserve the
    // packaged texels outside the area the guest overwrites.
    upload_from_guest |= tex.state.has_packaged_data != 0;
    CachedTexture *ct_ptr = nullptr;
    if (tex.serial) {
        if (const auto sit = tex_by_serial_.find(tex.serial); sit != tex_by_serial_.end()) {
            ct_ptr = sit->second;
            if (!upload_from_guest ||
                (ct_ptr->uploaded && (!ct_ptr->is_linear || ct_ptr->linear_sync_checked_epoch == submit_epoch_))) {
                return ct_ptr;
            }
        }
    }
    const auto &d = tex.state.description;
    if (!d.width || !d.height) return nullptr;
    const auto &fmt = nvk::format(d.format);
    if (fmt.vk == VK_FORMAT_UNDEFINED) return nullptr;

    bool astc_srgb = false;
    const bool is_astc = fmt.kind == FmtKind::Astc;
    VkFormat target_vk_fmt = resolve_depth_format(fmt.vk);
    bool astc_sw_decode = false;
    if (is_astc) {
        const VkFormat native_astc = astc_native_vk_format(static_cast<uint32_t>(d.format), astc_srgb);
        if (supports_astc_ldr_ && native_astc != VK_FORMAT_UNDEFINED) {
            target_vk_fmt = native_astc;
        } else {
            target_vk_fmt = astc_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
            astc_sw_decode = true;
        }
    }

    if (!ct_ptr) {
    const TextureKey key(tex);
    auto it = textures_.find(key);
    if (it == textures_.end()) {
        CachedTexture ct{};
        ct.vk_format = target_vk_fmt;
        ct.view_type = nvn_target_to_view_type(d.target);
        ct.aspect = (fmt.depth || fmt.stencil)
            ? ((fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (fmt.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u))
            : VK_IMAGE_ASPECT_COLOR_BIT;
        ct.width = d.width;
        ct.height = d.height;
        ct.depth = d.target == NVN_TEXTURE_TARGET_3D ? std::max(d.depth, 1u) : 1u;
        ct.levels = std::max(d.levels, 1u);
        ct.layers = std::max<uint32_t>(tex.layout.layers, 1u);
        ct.samples = std::max<uint32_t>(d.samples, 1u);
        ct.nvn_format = d.format;
        ct.swizzle = static_cast<uint16_t>((tex.state.swizzle & 0xfffu) | (fmt.noalpha ? 0x1000u : 0u));
        ct.stencil = tex.state.stencil;
        ct.guest_address = tex.address;
        const uint64_t backing = tex.address
            ? horizon_.virtual_memory.contiguous_backing(tex.address, std::max<uint64_t>(tex.layout.size, 1ull))
            : 0ull;
        ct.backing_address = backing ? backing : tex.address;
        ct.layout_size = tex.layout.size;
        if (d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))
            ct.linear_pitch = static_cast<uint32_t>(tex.layout.layer_size / ct.height);
        ct.is_linear = ((d.flags & NVN_TEXTURE_FLAGS_LINEAR) != 0) &&
                       ((d.flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET) == 0);
        ct.serial = tex.serial;

        const VkFormatProperties fprops = cached_format_props(ct.vk_format);

        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = nvn_target_to_image_type(d.target);
        ii.format = ct.vk_format;
        ii.extent = {ct.width, ct.height, ct.depth};
        ii.mipLevels = ct.levels;
        ii.arrayLayers = ct.layers;
        ii.samples = sample_count(ct.samples);
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if ((fmt.depth || fmt.stencil) && (fprops.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
            ii.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        else if (!is_astc && fmt.block_w == 1 && fmt.block_h == 1 &&
                 (fprops.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
            ii.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if ((fprops.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && ct.samples <= 1) {
            ii.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
            ct.storage_capable = true;
        }
        if (!fmt.depth && !fmt.stencil)
            ii.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        if (d.target == NVN_TEXTURE_TARGET_CUBEMAP || d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY)
            ii.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        if (d.target == NVN_TEXTURE_TARGET_3D)
            ii.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;

        if (supports_attachment_feedback_ &&
            (ii.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) {
            ct.feedback_attachment = true;
            ii.usage |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
        }
        const VkImageUsageFlags base_view_usage = ii.usage;
        if (!amd_staged_block_rt_ && !is_astc && fmt.block_w > 1 && ii.imageType == VK_IMAGE_TYPE_2D && ct.samples == 1) {
            // NVN can render encoded BC blocks through a same-size integer texel view.
            const auto block_usage = ii.usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            const auto block_flags = ii.flags | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT |
                                     VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
            VkImageFormatProperties image_props{};
            if (vkGetPhysicalDeviceImageFormatProperties(gpu_, ii.format, ii.imageType, ii.tiling,
                                                         block_usage, block_flags, &image_props) == VK_SUCCESS &&
                ii.extent.width <= image_props.maxExtent.width && ii.extent.height <= image_props.maxExtent.height &&
                ii.mipLevels <= image_props.maxMipLevels && ii.arrayLayers <= image_props.maxArrayLayers) {
                ii.usage = block_usage;
                ii.flags = block_flags;
                ct.block_attachment = true;
            }
        }
        create_image_memory(ct, ii, true);

        const VkImageAspectFlags view_aspect = (ct.stencil && (ct.aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
            ? VK_IMAGE_ASPECT_STENCIL_BIT
            : (fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : ct.aspect);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = ct.image;
        vi.viewType = ct.view_type;
        vi.format = ct.vk_format;
        vi.components = make_component_mapping(ct.swizzle, fmt.noalpha);
        vi.subresourceRange = {view_aspect, 0, ct.levels, 0, ct.layers};
        VkImageViewUsageCreateInfo view_usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
        if (ct.block_attachment) {
            view_usage.usage = base_view_usage;
            vi.pNext = &view_usage;
        }
        VkImageView view = VK_NULL_HANDLE;
        const VkResult result = vkCreateImageView(device_, &vi, nullptr, &view);
        if (result != VK_SUCCESS) {
            destroy_texture(ct);
            vk_check_dev(result, "vkCreateImageView");
        }
        ct.view = view;

        it = textures_.emplace(key, ct).first;
        if (d.format == 0x01 || ct.is_linear) {
            static int r8_log = 0;
            if (r8_log++ < 35)
                std::cerr << "[TEX-R8/LIN] #" << r8_log << " addr=0x" << std::hex << tex.address
                          << " fmt=0x" << d.format << " flags=0x" << d.flags << " swz=0x" << ct.swizzle
                          << std::dec << " " << ct.width << "x" << ct.height
                          << " lvls=" << ct.levels << " lays=" << ct.layers
                          << " up=" << upload_from_guest << " lin=" << ct.is_linear
                          << " lsz=" << tex.layout.layer_size << "\n";
        }
        if (tex.address) {
            auto &aliases = textures_by_address_[tex.address];
            if (!aliases.empty()) ++diag_tex_alias_hits_;
            aliases.push_back(&it->second);
        }
        // Zero-initialize newly created uncompressed GPU targets/storage images (matches Metal/nvn_mtl.m
        // and prevents uninitialized VRAM NaNs in R11G11B10F/RGBA16F/R32F targets from poisoning lighting).
        if (!upload_from_guest && cmd && !is_astc && fmt.block_w == 1 && fmt.block_h == 1) {
            auto &created = it->second;
            end_render_pass(cmd);
            transition_image(cmd, created, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            gpu_marker(cmd, created.aspect == VK_IMAGE_ASPECT_COLOR_BIT ? "creation clear color" : "creation clear depth");
            if (created.aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
                VkClearColorValue zero{};
                VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, created.levels, 0, created.layers};
                vkCmdClearColorImage(cmd, created.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &rng);
            } else {
                VkClearDepthStencilValue ds_zero{1.0f, 0};
                VkImageSubresourceRange rng{created.aspect, 0, created.levels, 0, created.layers};
                vkCmdClearDepthStencilImage(cmd, created.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &ds_zero, 1, &rng);
            }
        }
    }
    ct_ptr = &it->second;
    if (tex.serial) tex_by_serial_[tex.serial] = ct_ptr;
    }

    auto &ct = *ct_ptr;
    // Linear textures in CPU-visible pools (e.g. nn::font::TextureCache 2048x10240 R8 glyph atlas in
    // CPU_UNCACHED pools) are written directly by the CPU without WriteTexels or PoolFlush.
    // On Windows with MEM_WRITE_WATCH, check dirty 4 KB pages via GetWriteWatch (~0.002 ms when idle)
    // every submit instead of hashing 20 MB on the render thread, plus a tiny rotating 2-band safety
    // sweep. Always upload dirty bands through HOST_COHERENT frame staging so AMD host-imported buffers
    // never read stale GPU L2 lines or race with concurrent game-thread glyph rasterization.
    const bool use_lin_ww = horizon_.arena.has_write_watch() && tex.layout.layer_size >= (1u << 20);
    const bool large_incremental_lin = !use_lin_ww && tex.layout.layer_size >= (4u << 20);
    const uint64_t lin_interval = (use_lin_ww || large_incremental_lin)
        ? 1ull : ((tex.layout.layer_size >= (1u << 20)) ? 2ull : 1ull);
    if (upload_from_guest && ct.is_linear && ct.uploaded &&
        ct.linear_sync_checked_epoch != submit_epoch_ &&
        tex.address && active_slot_ && cmd && fmt.kind == FmtKind::Exact && !fmt.depth && !fmt.stencil) {
        ct.linear_sync_checked_epoch = submit_epoch_;
        if (ct.linear_sync_epoch == 0 || (submit_epoch_ - ct.linear_sync_epoch) >= lin_interval) {
            VkDeviceSize pool_off = 0, pool_avail = 0;
            PoolEntry *lin_pool = find_buffer_pool(tex.address, pool_off, pool_avail);
            if (lin_pool && (lin_pool->mirror.buffer || lin_pool->mirror_wanted))
                demote_pool_mirror(*lin_pool);
            const size_t pitch = tex.layout.layer_size / std::max(ct.height, 1u);
            const uint64_t backing = horizon_.virtual_memory.contiguous_backing(tex.address, tex.layout.layer_size);
            const auto raw = backing ? horizon_.arena.readable_prefix(backing, tex.layout.layer_size)
                                     : std::span<const uint8_t>{};
            if (fmt.bytes && pitch >= size_t(ct.width) * fmt.bytes &&
                (pitch % fmt.bytes == 0) && raw.size() == tex.layout.layer_size) {
                const uint32_t nbands = (ct.height + kLinearBandRows - 1) / kLinearBandRows;
                const bool first_sync = ct.linear_band_hashes.size() != nbands;
                if (first_sync) ct.linear_band_hashes.assign(nbands, 0);
                // Determine which bands to inspect/upload.
                bool ww_active = false;
                uint64_t ww_band_mask = 0;
                std::vector<uint8_t> ww_band_vec;
                if (use_lin_ww && !first_sync && ct.linear_ww_primed) {
                    lin_dirty_pages_.clear();
                    if (horizon_.arena.collect_dirty_pages(backing, tex.layout.layer_size, lin_dirty_pages_, true)) {
                        ww_active = true;
                        if (nbands > 64) ww_band_vec.assign(nbands, 0);
                        const size_t band_bytes = size_t(kLinearBandRows) * pitch;
                        for (uint64_t pg : lin_dirty_pages_) {
                            if (pg < backing || pg >= backing + tex.layout.layer_size) continue;
                            const uint32_t b0 = static_cast<uint32_t>((pg - backing) / band_bytes);
                            const uint32_t b1 = static_cast<uint32_t>(
                                std::min<uint64_t>(tex.layout.layer_size - 1, (pg - backing) + 4095) / band_bytes);
                            for (uint32_t b = b0; b <= b1 && b < nbands; ++b) {
                                if (nbands <= 64) ww_band_mask |= (1ull << b);
                                else ww_band_vec[b] = 1;
                            }
                        }
                    }
                } else if (use_lin_ww) {
                    lin_dirty_pages_.clear();
                    ct.linear_ww_primed =
                        horizon_.arena.collect_dirty_pages(backing, tex.layout.layer_size, lin_dirty_pages_, true);
                }

                struct BandCopy {
                    VkBuffer buf;
                    VkBufferImageCopy region;
                };
                std::vector<BandCopy> dirty_copies;
                uint32_t sweep_a = nbands, sweep_b = nbands;
                uint32_t inc_start = 0, inc_count = nbands;
                uint32_t hot_band = UINT32_MAX;
                if (ww_active && nbands > 0) {
                    sweep_a = ct.linear_sweep_cursor % nbands;
                    sweep_b = (ct.linear_sweep_cursor + 1u) % nbands;
                    ct.linear_sweep_cursor = (ct.linear_sweep_cursor + 2u) % nbands;
                } else if (large_incremental_lin && !first_sync && nbands > 8) {
                    // Spread large linear atlas checks (e.g. 20 MiB font atlas) evenly across 4 submits
                    // instead of hashing all 20 MiB on one frame, while immediately checking hot/adjacent
                    // bands whenever glyphs are actively rasterized.
                    inc_count = (nbands + 3u) / 4u;
                    inc_start = ct.linear_sweep_cursor % nbands;
                    ct.linear_sweep_cursor = (inc_start + inc_count) % nbands;
                    if (ct.linear_last_dirty_band < nbands &&
                        submit_epoch_ >= ct.linear_last_dirty_epoch &&
                        (submit_epoch_ - ct.linear_last_dirty_epoch) <= 30ull) {
                        hot_band = ct.linear_last_dirty_band;
                    }
                }
                uint32_t burst_extra_until = 0;
                for (uint32_t b = 0; b < nbands; ++b) {
                    const bool ww_hit = ww_active && (nbands <= 64 ? ((ww_band_mask >> b) & 1ull) != 0 : ww_band_vec[b] != 0);
                    bool check_hash = !ww_active || ww_hit || b == sweep_a || b == sweep_b;
                    if (!ww_active && large_incremental_lin && !first_sync && nbands > 8) {
                        const uint32_t dist = (b + nbands - inc_start) % nbands;
                        const bool in_slice = dist < inc_count;
                        const bool in_hot = (hot_band < nbands) && (b >= hot_band && b <= hot_band + 2u);
                        const bool in_burst = b < burst_extra_until;
                        check_hash = in_slice || in_hot || in_burst;
                    }
                    if (!check_hash) continue;
                    const uint32_t y0 = b * kLinearBandRows;
                    const uint32_t bh = std::min(kLinearBandRows, ct.height - y0);
                    const uint8_t *bp = raw.data() + size_t(y0) * pitch;
                    const size_t blen = size_t(bh) * pitch;
                    const uint64_t h = linear_band_hash(bp, blen);
                    if (ww_hit || h != ct.linear_band_hashes[b]) {
                        ct.linear_last_dirty_band = b;
                        ct.linear_last_dirty_epoch = submit_epoch_;
                        if (b + 5u > burst_extra_until) burst_extra_until = std::min(nbands, b + 5u);
                        VkBuffer stg_buf = VK_NULL_HANDLE;
                        VkDeviceSize stg_off = 0;
                        uint8_t *stg_ptr = nullptr;
                        if (allocate_staging(*active_slot_, blen, std::max<VkDeviceSize>(fmt.bytes, 16u),
                                             stg_buf, stg_off, stg_ptr)) {
                            std::memcpy(stg_ptr, bp, blen);
                            ct.linear_band_hashes[b] = linear_band_hash(stg_ptr, blen);
                            VkBufferImageCopy region{};
                            region.bufferOffset = stg_off;
                            region.bufferRowLength = static_cast<uint32_t>(pitch / fmt.bytes);
                            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                            region.imageOffset = {0, static_cast<int32_t>(y0), 0};
                            region.imageExtent = {ct.width, bh, 1};
                            dirty_copies.push_back({stg_buf, region});
                        }
                    }
                }
                if (!dirty_copies.empty()) {
                    end_render_pass(cmd);
                    transition_image(cmd, ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                    size_t i = 0;
                    while (i < dirty_copies.size()) {
                        const VkBuffer cur_buf = dirty_copies[i].buf;
                        std::vector<VkBufferImageCopy> batch;
                        while (i < dirty_copies.size() && dirty_copies[i].buf == cur_buf)
                            batch.push_back(dirty_copies[i++].region);
                        vkCmdCopyBufferToImage(cmd, cur_buf, ct.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                               static_cast<uint32_t>(batch.size()), batch.data());
                    }
                    transition_image(cmd, ct, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    ++ct.write_epoch;
                }
                ct.linear_sync_epoch = submit_epoch_;
            } else {
                ct.uploaded = false;
            }
        }
    }
    if (upload_from_guest && !ct.uploaded && tex.address && active_slot_ && cmd &&
        fmt.kind == FmtKind::Substitute && !fmt.depth && !fmt.stencil) {
        static int sub_warn = 0;
        if (sub_warn++ < 15)
            std::cerr << "[TEX-SUB] skipped upload fmt=0x" << std::hex << d.format << std::dec
                      << " " << ct.width << "x" << ct.height << " tgt=" << d.target << "\n";
    }
    if (upload_from_guest && !ct.uploaded && tex.address && active_slot_ && cmd &&
        (fmt.kind == FmtKind::Exact || is_astc) && !fmt.depth && !fmt.stencil) {
        tex_upload_scratch_.resize(tex.layout.size);
        const bool downloaded =
            tex.layout.size && horizon_.virtual_memory.download(horizon_.arena, tex.address, tex_upload_scratch_);
        if (!downloaded && uploaded_warn_.insert(tex.address).second)
            std::cerr << "[PC Vulkan] texture 0x" << std::hex << tex.address << std::dec
                      << " (fmt 0x" << std::hex << d.format << std::dec << ", " << ct.width << 'x'
                      << ct.height << ") has no readable guest data; it samples as its cleared image\n";
        if (downloaded) {
            const bool linear = (d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
            const uint32_t num_layers = linear ? 1u : ct.layers;
            const uint32_t num_levels = linear ? 1u : ct.levels;

            struct UploadOp {
                VkBuffer buf;
                VkBufferImageCopy region;
            };
            std::vector<UploadOp> ops;
            ops.reserve(num_layers * num_levels);

            for (uint32_t layer = 0; layer < num_layers; ++layer) {
                for (uint32_t mip = 0; mip < num_levels; ++mip) {
                    const uint32_t mw = std::max(1u, ct.width >> mip);
                    const uint32_t mh = std::max(1u, ct.height >> mip);
                    const uint32_t md = (d.target == NVN_TEXTURE_TARGET_3D) ? std::max(1u, ct.depth >> mip) : 1u;
                    // A block-compressed mip whose texel extent is smaller than one block can only be
                    // uploaded as a sub-block region, which reaches the mip edge and is legal Vulkan,
                    // but AMD's driver faults writing it (a write past the image). The creation clear
                    // already defines those levels, so the upload is left out there.

                    const size_t row_bytes = size_t((mw + fmt.block_w - 1) / fmt.block_w) * fmt.bytes;
                    const size_t rows = (mh + fmt.block_h - 1) / fmt.block_h;
                    const size_t slice_raw_bytes = row_bytes * rows;
                    const size_t raw_bytes = slice_raw_bytes * md;
                    const size_t upload_bytes = astc_sw_decode ? size_t(mw) * mh * md * 4 : raw_bytes;

                    VkBuffer stg_buf = VK_NULL_HANDLE;
                    VkDeviceSize stg_off = 0;
                    uint8_t *stg_ptr = nullptr;
                    if (!allocate_staging(*active_slot_, upload_bytes, 16, stg_buf, stg_off, stg_ptr)) continue;

                    uint8_t *deswz_dst = stg_ptr;
                    if (astc_sw_decode) {
                        astc_decode_scratch_.resize(raw_bytes);
                        deswz_dst = astc_decode_scratch_.data();
                    }
                    bool ok = false;
                    if (linear) {
                        const size_t pitch = tex.layout.layer_size / std::max(ct.height, 1u);
                        if (pitch >= row_bytes && pitch * rows <= tex_upload_scratch_.size()) {
                            for (size_t y = 0; y < rows; ++y)
                                std::memcpy(deswz_dst + y * row_bytes, tex_upload_scratch_.data() + y * pitch, row_bytes);
                            ok = true;
                        }
                    } else {
                        ok = (nvn_deswizzle(&d, mip, layer, tex_upload_scratch_.data(), deswz_dst, row_bytes) == 0);
                    }
                    if (ok && astc_sw_decode) {
                        const size_t slice_rgba = size_t(mw) * mh * 4;
                        for (uint32_t z = 0; z < md && ok; ++z) {
                            ok = decode_astc_image_2d(
                                std::span<const uint8_t>(astc_decode_scratch_.data() + z * slice_raw_bytes, slice_raw_bytes),
                                mw, mh, fmt.block_w, fmt.block_h, astc_srgb,
                                {stg_ptr + z * slice_rgba, slice_rgba});
                        }
                    }
                    if (ok) {
                        VkBufferImageCopy region{};
                        region.bufferOffset = stg_off;
                        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1};
                        region.imageExtent = {mw, mh, md};
                        ops.push_back({stg_buf, region});
                    } else {
                        static int deswz_fail = 0;
                        if (deswz_fail++ < 15)
                            std::cerr << "[DESWZ-FAIL] addr=0x" << std::hex << tex.address
                                      << " fmt=0x" << d.format << std::dec
                                      << " " << ct.width << "x" << ct.height << "x" << ct.depth
                                      << " mip=" << mip << " lay=" << layer << " tgt=" << d.target
                                      << " lin=" << linear << "\n";
                    }
                }
            }
            if (!ops.empty()) {
                end_render_pass(cmd);
                transition_image(cmd, ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                size_t i = 0;
                while (i < ops.size()) {
                    const VkBuffer cur_buf = ops[i].buf;
                    std::vector<VkBufferImageCopy> batch;
                    while (i < ops.size() && ops[i].buf == cur_buf) batch.push_back(ops[i++].region);
                    if (has_gpu_markers_) {
                        char marker[112];
                        std::snprintf(marker, sizeof marker, "texture upload addr=0x%llx %ux%u mip=%u",
                                      static_cast<unsigned long long>(ct.guest_address), ct.width, ct.height,
                                      ops[static_cast<size_t>(i - 1)].region.imageSubresource.mipLevel);
                        gpu_marker(cmd, marker);
                    }
                    vkCmdCopyBufferToImage(cmd, cur_buf, ct.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                           static_cast<uint32_t>(batch.size()), batch.data());
                }
                transition_image(cmd, ct, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                ct.uploaded = true;
                ct.guest_sourced = true;
                ++ct.write_epoch;
                if (!ct.in_cpu_upload_list) {
                    ct.in_cpu_upload_list = true;
                    cpu_uploaded_textures_.push_back(&ct);
                }
                if (linear) {
                    ct.linear_band_hashes.clear();
                    const size_t pitch = tex.layout.layer_size / std::max(ct.height, 1u);
                    if (pitch && ct.height <= tex_upload_scratch_.size() / pitch) {
                        // Seed the refresh with what we just uploaded, avoiding a second atlas upload.
                        for (uint32_t y = 0; y < ct.height; y += kLinearBandRows) {
                            const size_t bytes = size_t(std::min(kLinearBandRows, ct.height - y)) * pitch;
                            ct.linear_band_hashes.push_back(
                                linear_band_hash(tex_upload_scratch_.data() + size_t(y) * pitch, bytes));
                        }
                    }
                    ct.linear_ww_primed = false;
                }
                ct.linear_sync_epoch = submit_epoch_;
                ct.linear_sync_checked_epoch = submit_epoch_;
            }
        }
    }
    return &ct;
}

VkImageView VulkanNvnEngine::get_or_create_subview(CachedTexture &tex, const SubViewKey &key) {
    const VkImageAspectFlags base_aspect = (tex.stencil && (tex.aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
        ? VK_IMAGE_ASPECT_STENCIL_BIT
        : ((tex.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : tex.aspect);
    if (key.base_level == 0 && key.level_count == tex.levels &&
        key.base_layer == 0 && key.layer_count == tex.layers &&
        key.format == tex.vk_format && key.view_type == tex.view_type &&
        key.aspect == base_aspect && key.swizzle == tex.swizzle && !key.block_attachment &&
        tex.view != VK_NULL_HANDLE) {
        return tex.view;
    }
    if (const auto it = tex.sub_views.find(key); it != tex.sub_views.end()) return it->second;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = tex.image;
    vi.viewType = key.view_type;
    vi.format = key.format != VK_FORMAT_UNDEFINED ? key.format : tex.vk_format;
    vi.components = make_component_mapping(key.swizzle & 0xfffu, (key.swizzle & 0x1000u) != 0);
    vi.subresourceRange.aspectMask = key.aspect;
    const uint32_t base_mip = std::min(key.base_level, tex.levels - 1);
    const bool is_3d_as_2d = (tex.view_type == VK_IMAGE_VIEW_TYPE_3D &&
                              (key.view_type == VK_IMAGE_VIEW_TYPE_2D ||
                               key.view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY));
    const uint32_t slice_limit = is_3d_as_2d ? std::max(1u, tex.depth >> base_mip) : tex.layers;
    vi.subresourceRange.baseMipLevel = base_mip;
    vi.subresourceRange.levelCount = is_3d_as_2d
        ? 1u
        : std::min(std::max(1u, key.level_count), tex.levels - base_mip);
    vi.subresourceRange.baseArrayLayer = std::min(key.base_layer, slice_limit - 1);
    vi.subresourceRange.layerCount = std::min(std::max(1u, key.layer_count), slice_limit - vi.subresourceRange.baseArrayLayer);
    VkImageViewUsageCreateInfo view_usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    if (tex.block_attachment) {
        view_usage.usage = key.block_attachment ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT :
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        vi.pNext = &view_usage;
    }
    VkImageView sv = VK_NULL_HANDLE;
    vk_check(vkCreateImageView(device_, &vi, nullptr, &sv), "vkCreateImageView subview", &device_lost_);
    tex.sub_views.emplace(key, sv);
    return sv;
}

VkRenderPass VulkanNvnEngine::get_or_create_render_pass(const RenderPassKey &key) {
    if (const auto it = render_passes_.find(key); it != render_passes_.end()) return it->second;
    std::array<VkAttachmentDescription, 9> descs{};
    std::array<VkAttachmentReference, 8> color_refs{};
    uint32_t total = 0;
    for (uint32_t i = 0; i < key.color_count; ++i) {
        auto &a = descs[total];
        VkImageLayout cl = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if (key.color_feedback_mask & (1u << i)) cl = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;
        if (key.color_general_mask & (1u << i)) cl = VK_IMAGE_LAYOUT_GENERAL;
        a.format = key.color_formats[i];
        a.samples = sample_count(key.samples);
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = cl;
        a.finalLayout = cl;
        color_refs[i] = {total, cl};
        ++total;
    }
    VkAttachmentReference depth_ref{};
    const bool has_depth = key.depth_format != VK_FORMAT_UNDEFINED;
    if (has_depth) {
        auto &a = descs[total];
        VkImageLayout dl = key.depth_read_only
            ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        if (key.depth_feedback) dl = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;
        a.format = key.depth_format;
        a.samples = sample_count(key.samples);
        a.loadOp = (key.depth_clear_aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
            ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = (key.depth_clear_aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
            ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
#ifdef VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME
        if (key.depth_read_only && supports_attachment_store_none_) {
            a.storeOp = VK_ATTACHMENT_STORE_OP_NONE_EXT;
            a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_NONE_EXT;
        }
#endif
        a.initialLayout = dl;
        a.finalLayout = dl;
        depth_ref = {total, dl};
        ++total;
    }
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = key.color_count;
    sub.pColorAttachments = key.color_count ? color_refs.data() : nullptr;
    sub.pDepthStencilAttachment = has_depth ? &depth_ref : nullptr;

    // All attachments use LOAD, even when replay resumes a pass in the same layout.
    // Explicitly order those loads after earlier attachment stores on the queue.
    constexpr VkPipelineStageFlags attachment_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    VkSubpassDependency load_after_store{};
    load_after_store.srcSubpass = VK_SUBPASS_EXTERNAL;
    load_after_store.dstSubpass = 0;
    load_after_store.srcStageMask = attachment_stages;
    load_after_store.dstStageMask = attachment_stages;
    load_after_store.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    load_after_store.dstAccessMask = load_after_store.srcAccessMask |
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    load_after_store.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = total;
    rp.pAttachments = descs.data();
    rp.subpassCount = 1;
    rp.pSubpasses = &sub;
    rp.dependencyCount = 1;
    rp.pDependencies = &load_after_store;
    VkRenderPass pass = VK_NULL_HANDLE;
    vk_check(vkCreateRenderPass(device_, &rp, nullptr, &pass), "vkCreateRenderPass", &device_lost_);
    render_passes_.emplace(key, pass);
    return pass;
}

VkFramebuffer VulkanNvnEngine::get_or_create_framebuffer(const FramebufferKey &key) {
    if (const auto it = framebuffers_.find(key); it != framebuffers_.end()) return it->second;
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass = key.pass;
    fb.attachmentCount = key.count;
    fb.pAttachments = key.views.data();
    fb.width = key.width;
    fb.height = key.height;
    fb.layers = std::max(1u, key.layers);
    VkFramebuffer handle = VK_NULL_HANDLE;
    vk_check(vkCreateFramebuffer(device_, &fb, nullptr, &handle), "vkCreateFramebuffer", &device_lost_);
    framebuffers_.emplace(key, handle);
    return handle;
}

const char *VulkanNvnEngine::ensure_render_pass(VkCommandBuffer cmd) {
    if (in_render_pass_) return nullptr;
    if (!active_color_count_ && !active_depth_) return "No active NVN render target";

    RenderPassKey rp_key = active_pipeline_pass_;
    FramebufferKey fb_key{};
    rp_key.color_general_mask = active_color_general_mask_;
    rp_key.color_feedback_mask = active_color_feedback_mask_;
    for (uint32_t i = 0; i < active_color_count_; ++i) {
        if (staged_block_needs_load_mask_ & (1u << i)) {
            load_staged_block_rt(cmd, active_staged_block_rt_[i]);
            staged_block_needs_load_mask_ &= static_cast<uint8_t>(~(1u << i));
        }
        auto *ct = active_color_[i];
        VkImageLayout want_cl = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if (rp_key.color_feedback_mask & (1u << i)) want_cl = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;
        if (rp_key.color_general_mask & (1u << i)) want_cl = VK_IMAGE_LAYOUT_GENERAL;
        transition_image(cmd, *ct, want_cl);
        fb_key.views[fb_key.count++] = active_color_views_[i] ? active_color_views_[i] : ct->view;
    }
    if (active_depth_) {
        VkImageLayout want_dl = active_depth_read_only_
            ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        if (active_depth_feedback_) want_dl = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT;
        transition_image(cmd, *active_depth_, want_dl);
        rp_key.depth_read_only = active_depth_read_only_ ? 1u : 0u;
        rp_key.depth_feedback = active_depth_feedback_;
        fb_key.views[fb_key.count++] = active_depth_view_ ? active_depth_view_ : active_depth_->view;
    }
    fb_key.pass = get_or_create_render_pass(rp_key);
    fb_key.width = active_rt_extent_.width;
    fb_key.height = active_rt_extent_.height;
    fb_key.layers = active_rt_layers_;
    const VkFramebuffer fb = get_or_create_framebuffer(fb_key);

    if (active_depth_feedback_ || active_color_feedback_mask_) {
        // A new pass can read attachment writes from the prior pass even when its layout is unchanged.
        VkMemoryBarrier feedback{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        feedback.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        feedback.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        // Eden #3071: name attachment producers explicitly for Radeon drivers.
        constexpr VkPipelineStageFlags attachment_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        vkCmdPipelineBarrier(cmd, attachment_stages, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | attachment_stages,
                             0, 1, &feedback, 0, nullptr, 0, nullptr);
    }
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = fb_key.pass;
    bi.framebuffer = fb;
    bi.renderArea.extent = active_rt_extent_;
    gpu_marker(cmd, active_color_count_ && active_color_[0] ? "pass begin" : "pass begin depth-only");
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    ++acc_passes_;
    in_render_pass_ = true;
    last_bound_pipe_ = VK_NULL_HANDLE;
    dyn_valid_ = false;
    dyn_alpha_valid_ = false;
    dyn_depth_valid_ = false;
    dyn_color_valid_ = false;
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    dyn_vin_valid_ = false;
#endif
    dyn_vp_dirty_ = true;
    apply_viewport_and_scissor(cmd);
    dyn_vp_dirty_ = false;
    return nullptr;
}

void VulkanNvnEngine::end_render_pass(VkCommandBuffer cmd) {
    if (!in_render_pass_) return;
    if (occ_active_ && active_slot_ && active_slot_->occ_pool) {
        vkCmdEndQuery(cmd, active_slot_->occ_pool, occ_cur_query_);
        occ_active_ = false;
        occ_pending_queries_.push_back(occ_cur_query_);
    }
    gpu_marker(cmd, "pass end");
    vkCmdEndRenderPass(cmd);
    in_render_pass_ = false;
    for (uint32_t i = 0; i < active_color_count_; ++i) {
        if (written_linear_colors_ & (1u << i)) publish_linear_color(cmd, *active_color_[i]);
        if (active_staged_block_mask_ & (1u << i)) publish_staged_block_rt(cmd, active_staged_block_rt_[i]);
    }
    written_linear_colors_ = 0;
    last_bound_pipe_ = VK_NULL_HANDLE;
    last_bound_gfx_dset_ = VK_NULL_HANDLE;
    last_bound_gfx_layout_ = VK_NULL_HANDLE;
    last_bound_dyn_count_ = 0;
    invalidate_desc_fastpath();
    dyn_valid_ = false;
    dyn_alpha_valid_ = false;
    dyn_depth_valid_ = false;
    dyn_color_valid_ = false;
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    dyn_vin_valid_ = false;
#endif
    dyn_vp_dirty_ = true;
}

VulkanNvnEngine::CachedTexture *VulkanNvnEngine::get_or_create_staged_block_rt(
    VkFormat format, uint32_t width, uint32_t height, uint32_t layers, uint32_t slot) {
    const StagedBlockRtKey key{format, width, height, layers, slot};
    if (auto it = staged_block_rts_.find(key); it != staged_block_rts_.end()) return &it->second;

    CachedTexture ct{};
    ct.vk_format = format;
    ct.view_type = (layers > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    ct.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    ct.width = width;
    ct.height = height;
    ct.depth = 1;
    ct.levels = 1;
    ct.layers = layers;
    ct.samples = 1;
    ct.swizzle = kIdentitySwizzle;
    ct.uploaded = true;

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent = {width, height, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = layers;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    create_image_memory(ct, ii);

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = ct.image;
    vi.viewType = ct.view_type;
    vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    VkImageView view = VK_NULL_HANDLE;
    const VkResult res = vkCreateImageView(device_, &vi, nullptr, &view);
    if (res != VK_SUCCESS) {
        destroy_texture(ct);
        vk_check_dev(res, "vkCreateImageView staged block RT");
    }
    ct.view = view;
    auto [it, _] = staged_block_rts_.emplace(key, std::move(ct));
    return &it->second;
}

void VulkanNvnEngine::ensure_staged_block_buffer(VkDeviceSize bytes) {
    if (staged_block_buf_.buffer && staged_block_buf_.size >= bytes) return;
    retire_buffer_deferred(staged_block_buf_);
    const VkDeviceSize alloc_bytes = std::max<VkDeviceSize>(bytes, 4ull << 20);
    staged_block_buf_ = create_buffer(alloc_bytes,
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
}

void VulkanNvnEngine::load_staged_block_rt(VkCommandBuffer cmd, const ActiveStagedBlockRt &s) {
    if (!s.dst || !s.staging) return;
    if (s.dst->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        transition_image(cmd, *s.staging, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue zero{};
        VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, s.layer_count};
        vkCmdClearColorImage(cmd, s.staging->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &rng);
        return;
    }
    const VkDeviceSize layer_bytes = VkDeviceSize(s.blk_w) * s.blk_h * s.block_bytes;
    const VkDeviceSize total_bytes = layer_bytes * s.layer_count;
    ensure_staged_block_buffer(total_bytes);
    transition_image(cmd, *s.dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    std::vector<VkBufferImageCopy> i2b(s.layer_count);
    for (uint32_t l = 0; l < s.layer_count; ++l) {
        i2b[l].bufferOffset = layer_bytes * l;
        i2b[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, s.level, s.base_layer + l, 1};
        i2b[l].imageExtent = {s.mip_w, s.mip_h, 1};
    }
    vkCmdCopyImageToBuffer(cmd, s.dst->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           staged_block_buf_.buffer, static_cast<uint32_t>(i2b.size()), i2b.data());
    VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = staged_block_buf_.buffer;
    bb.offset = 0;
    bb.size = total_bytes;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &bb, 0, nullptr);
    transition_image(cmd, *s.staging, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy b2i{};
    b2i.bufferOffset = 0;
    b2i.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, s.layer_count};
    b2i.imageExtent = {s.blk_w, s.blk_h, 1};
    vkCmdCopyBufferToImage(cmd, staged_block_buf_.buffer, s.staging->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b2i);
}

void VulkanNvnEngine::publish_staged_block_rt(VkCommandBuffer cmd, const ActiveStagedBlockRt &s) {
    if (!s.dst || !s.staging) return;
    const VkDeviceSize layer_bytes = VkDeviceSize(s.blk_w) * s.blk_h * s.block_bytes;
    const VkDeviceSize total_bytes = layer_bytes * s.layer_count;
    ensure_staged_block_buffer(total_bytes);
    transition_image(cmd, *s.staging, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy i2b{};
    i2b.bufferOffset = 0;
    i2b.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, s.layer_count};
    i2b.imageExtent = {s.blk_w, s.blk_h, 1};
    vkCmdCopyImageToBuffer(cmd, s.staging->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           staged_block_buf_.buffer, 1, &i2b);
    VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = staged_block_buf_.buffer;
    bb.offset = 0;
    bb.size = total_bytes;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &bb, 0, nullptr);
    transition_image(cmd, *s.dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    std::vector<VkBufferImageCopy> b2i(s.layer_count);
    for (uint32_t l = 0; l < s.layer_count; ++l) {
        b2i[l].bufferOffset = layer_bytes * l;
        b2i[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, s.level, s.base_layer + l, 1};
        b2i[l].imageExtent = {s.mip_w, s.mip_h, 1};
    }
    vkCmdCopyBufferToImage(cmd, staged_block_buf_.buffer, s.dst->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(b2i.size()), b2i.data());
    s.dst->uploaded = true;
    s.dst->guest_sourced = false;
}

void VulkanNvnEngine::publish_linear_color(VkCommandBuffer cmd, CachedTexture &ct) {
    const auto &fmt = nvk::format(ct.nvn_format);
    const uint32_t row_bytes = ct.width * fmt.bytes;
    if (!active_slot_ || ct.samples > 1 || ct.layers != 1 || ct.levels != 1 || ct.depth != 1 ||
        ct.aspect != VK_IMAGE_ASPECT_COLOR_BIT || fmt.block_w != 1 || fmt.block_h != 1 ||
        !row_bytes || ct.linear_pitch < row_bytes)
        return;

    const uint64_t bytes = uint64_t(ct.linear_pitch) * (ct.height - 1) + row_bytes;
    const uint64_t addr = horizon_.virtual_memory.contiguous_backing(ct.guest_address, bytes);
    const auto next = pools_by_storage_.upper_bound(addr);
    if (!addr || next == pools_by_storage_.begin()) return;
    auto &pool = std::prev(next)->second;
    const uint64_t offset = addr - pool.storage_addr;
    if ((pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) || offset >= pool.size || bytes > pool.size - offset)
        return;
    if (pool.mirror.buffer || pool.mirror_wanted || !pool.mirror_ineligible)
        demote_pool_mirror(pool);

    // The guest CPU can read a pitch-linear attachment as soon as the queue fence signals.
    transition_image(cmd, ct, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {ct.width, ct.height, 1};
    if (pool.gpu.buffer && offset % fmt.bytes == 0 && ct.linear_pitch % fmt.bytes == 0) {
        VkBufferMemoryBarrier before{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        before.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before.buffer = pool.gpu.buffer;
        before.offset = offset;
        before.size = bytes;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &before, 0, nullptr);
        region.bufferOffset = offset;
        region.bufferRowLength = ct.linear_pitch / fmt.bytes;
        vkCmdCopyImageToBuffer(cmd, ct.image, ct.layout, pool.gpu.buffer, 1, &region);
        before.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, nullptr, 1, &before, 0, nullptr);
        if (pool.host_imported) return;
    }

    // Pools backed by a separate Vulkan allocation need a staging copy. Keep it
    // separate from the pool buffer so later submissions cannot overwrite it before the CPU reads.
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize staging_offset = 0;
    uint8_t *pixels = nullptr;
    if (!allocate_staging(*active_slot_, uint64_t(row_bytes) * ct.height + fmt.bytes - 1,
                          16, buffer, staging_offset, pixels))
        return;
    const VkDeviceSize padding = (fmt.bytes - staging_offset % fmt.bytes) % fmt.bytes;
    region.bufferOffset = staging_offset + padding;
    region.bufferRowLength = 0;
    vkCmdCopyImageToBuffer(cmd, ct.image, ct.layout, buffer, 1, &region);
    active_slot_->linear_readbacks.push_back({pixels + padding, addr, ct.linear_pitch, row_bytes, ct.height});
}

void VulkanNvnEngine::make_rt_substitute(VkCommandBuffer cmd) {
    if (rt_substitute_ready_) return;
    CachedTexture ct{};
    ct.vk_format = VK_FORMAT_R8G8B8A8_UNORM;
    ct.view_type = VK_IMAGE_VIEW_TYPE_2D;
    ct.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    ct.width = ct.height = 4;
    ct.depth = 1;
    ct.levels = 1;
    ct.layers = 1;
    ct.samples = 1;
    ct.nvn_format = 0x25; // NVN_FORMAT_RGBA8
    ct.guest_address = 0x7fffff8000; // inside the synthetic page, never read back
    ct.uploaded = true;

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = ct.vk_format;
    ii.extent = {4, 4, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    create_image_memory(ct, ii);
    ct.layout = ii.initialLayout;

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = ct.image;
    vi.viewType = ct.view_type;
    vi.format = ct.vk_format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device_, &vi, nullptr, &view) != VK_SUCCESS) {
        destroy_texture(ct);
        return;
    }
    ct.view = view;

    // Leave the stand-in a known value: the pass loading an undefined attachment would blend
    // against whatever was there, and zero is the plain ground the surface stands for.
    if (cmd) {
        transition_image(cmd, ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue zero{};
        VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, ct.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &rng);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        transition_image(cmd, ct, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
    rt_substitute_ = ct;
    rt_substitute_ready_ = true;
    std::cerr << "[PC Vulkan] render targets named 0x" << std::hex << rt_sub_addr << std::dec
              << " are drawn into a 4x4 stand-in instead (DM_PC_SUB_RT_TEX)\n";
}

void VulkanNvnEngine::apply_viewport_and_scissor(VkCommandBuffer cmd, bool fit_ui) {
    const float rt_w = static_cast<float>(active_rt_extent_.width);
    const float rt_h = static_cast<float>(active_rt_extent_.height);
    const AspectViewport guest_view = vp_custom_ ? AspectViewport{vp_x_, vp_y_, vp_w_, vp_h_}
                                                 : AspectViewport{0, 0, rt_w, rt_h};
    auto view = guest_view;
    VkRect2D sc = scissor_custom_ ? scissor_ : VkRect2D{{0, 0}, active_rt_extent_};
    if (fit_ui && view.width > 0 && view.height > 0) {
        const auto live = horizon_.live_render_extent.load(std::memory_order_relaxed);
        const float live_w = static_cast<float>(live >> 32);
        const float live_h = static_cast<float>(uint32_t(live));
        // A full attachment viewport and the legacy 1920x1080 UI viewport both
        // refer to the visible frame, which can be smaller than its backing image.
        if (view.x == 0 && view.y == 0 &&
            ((view.width == rt_w && view.height == rt_h) ||
             (view.width == 1920 && view.height == 1080))) {
            view.width = std::min(live_w, rt_w);
            view.height = std::min(live_h, rt_h);
        }
        view = fit_aspect(view, 16.0f / 9.0f);
        auto clip = scissor_custom_ ? map_viewport({float(sc.offset.x), float(sc.offset.y),
                                                    float(sc.extent.width), float(sc.extent.height)}, guest_view, view)
                                    : view;
        const auto edge = [](float value, float limit) { return int32_t(std::lround(std::clamp(value, 0.0f, limit))); };
        const auto x0 = edge(clip.x, rt_w), x1 = edge(clip.x + clip.width, rt_w);
        const auto y0 = edge(clip.y, rt_h), y1 = edge(clip.y + clip.height, rt_h);
        sc = {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }
    dyn_vp_fitted_ui_ = fit_ui;
    // Clamp the scissor (never the viewport, which is a coordinate transform) to the active
    // render target extent so fragments outside the framebuffer are always clipped.
    if (view.width <= 0.0f || view.height <= 0.0f) {
        view = {0.0f, 0.0f, rt_w, rt_h};
    }
    VkViewport vp{};
    if (current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        // Negative Vulkan viewport height maps NVN clip +Y up to the top of the viewport.
        vp = {view.x, rt_h - view.y, view.width, -view.height, depth_near_, depth_far_};
    } else {
        // NVN UPPER_LEFT puts window y=0 at the top while clip +Y is still up (matching Metal
        // positive viewport height), so Vulkan uses y + h with negative height -h.
        vp = {view.x, view.y + view.height, view.width, -view.height, depth_near_, depth_far_};
    }
    vkCmdSetViewport(cmd, 0, 1, &vp);

    if ((scissor_custom_ || fit_ui) && current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        const int32_t flipped_y = static_cast<int32_t>(active_rt_extent_.height) - sc.offset.y - static_cast<int32_t>(sc.extent.height);
        sc.offset.y = flipped_y;
    }
    {
        const int32_t x0 = std::clamp<int32_t>(sc.offset.x, 0, static_cast<int32_t>(active_rt_extent_.width));
        const int32_t y0 = std::clamp<int32_t>(sc.offset.y, 0, static_cast<int32_t>(active_rt_extent_.height));
        const int32_t x1 = std::clamp<int32_t>(sc.offset.x + static_cast<int32_t>(sc.extent.width), x0,
                                               static_cast<int32_t>(active_rt_extent_.width));
        const int32_t y1 = std::clamp<int32_t>(sc.offset.y + static_cast<int32_t>(sc.extent.height), y0,
                                               static_cast<int32_t>(active_rt_extent_.height));
        sc = {{x0, y0}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
    }
    vkCmdSetScissor(cmd, 0, 1, &sc);
    if (active_color_count_ && active_color_[0] && watched_tex(active_color_[0]->guest_address)) {
        // The scissor and viewport the game asked for against the target it renders into: a
        // rectangle larger than the target is what a GPU that does not clip writes past the image.
        std::cerr << "[WATCH] draw rt=" << active_rt_extent_.width << 'x' << active_rt_extent_.height
                  << " vp=(" << vp.x << ',' << vp.y << ',' << vp.width << 'x' << vp.height
                  << ") sc=(" << sc.offset.x << ',' << sc.offset.y << ',' << sc.extent.width
                  << 'x' << sc.extent.height << ") origin=" << current_origin_
                  << " custom_scissor=" << scissor_custom_ << " custom_vp=" << vp_custom_ << '\n';
    }
}

void VulkanNvnEngine::set_present_destination(VkCommandBuffer cmd, VkImage image, VkImageBlit &blit) const {
    const auto extent = swapchain_extent_;
    AspectViewport dst{0, 0, float(extent.width), float(extent.height)};
    if (config_.aspect_mode != 2) {
        const int32_t src_w = std::abs(blit.srcOffsets[1].x - blit.srcOffsets[0].x);
        const int32_t src_h = std::abs(blit.srcOffsets[1].y - blit.srcOffsets[0].y);
        if (src_w && src_h) dst = fit_aspect(dst, float(src_w) / float(src_h));
    }
    const auto x = int32_t(std::lround(dst.x));
    const auto y = int32_t(std::lround(dst.y));
    const auto w = std::max(1, int32_t(std::lround(dst.width)));
    const auto h = std::max(1, int32_t(std::lround(dst.height)));
    blit.dstOffsets[0] = {x, y, 0};
    blit.dstOffsets[1] = {std::min(x + w, int32_t(extent.width)),
                          std::min(y + h, int32_t(extent.height)), 1};
    if (x || y || uint32_t(w) < extent.width || uint32_t(h) < extent.height) {
        VkClearColorValue black{};
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
        VkImageMemoryBarrier order{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        order.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        order.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        order.oldLayout = order.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        order.srcQueueFamilyIndex = order.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        order.image = image;
        order.subresourceRange = range;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &order);
    }
}

void VulkanNvnEngine::snapshot_attachment(VkCommandBuffer cmd, CachedTexture &source,
                                          uint32_t base_level, uint32_t level_count) {
    auto [it, created] = feedback_snapshots_.try_emplace(&source);
    auto &entry = it->second;
    entry.last_use_ticket = active_submit_ticket_;
    auto &snapshot = entry.texture;
    const uint32_t clamped_base = std::min(base_level, source.levels > 0 ? source.levels - 1u : 0u);
    const uint32_t clamped_count = (level_count == UINT32_MAX || level_count == 0)
        ? (source.levels - clamped_base)
        : std::min(level_count, source.levels - clamped_base);
    const uint32_t level_end = clamped_base + clamped_count;

    const uint64_t want_epoch = (feedback_epoch_ << 1) ^ (source.write_epoch * 0x9e3779b97f4a7c15ull) ^ 1ull;
    if (!created) {
        bool all_fresh = true;
        for (uint32_t lvl = clamped_base; lvl < level_end; ++lvl) {
            const uint64_t lvl_ep = (lvl < entry.level_epochs.size()) ? entry.level_epochs[lvl] : entry.epoch;
            if (lvl_ep != want_epoch) { all_fresh = false; break; }
        }
        if (all_fresh) return;
    }

    if (created) {
        snapshot.vk_format = source.vk_format;
        snapshot.aspect = source.aspect;
        snapshot.view_type = source.view_type;
        snapshot.width = source.width;
        snapshot.height = source.height;
        snapshot.levels = source.levels;
        snapshot.layers = source.layers;
        snapshot.samples = source.samples;
        snapshot.swizzle = source.swizzle;
        snapshot.stencil = source.stencil;

        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = snapshot.vk_format;
        image.extent = {snapshot.width, snapshot.height, 1};
        image.mipLevels = snapshot.levels;
        image.arrayLayers = snapshot.layers;
        image.samples = sample_count(snapshot.samples);
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (snapshot.aspect == VK_IMAGE_ASPECT_COLOR_BIT)
            image.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        if (snapshot.view_type == VK_IMAGE_VIEW_TYPE_CUBE || snapshot.view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)
            image.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        create_image_memory(snapshot, image);
    }

    end_render_pass(cmd);
    if (has_gpu_markers_) {
        char marker[96];
        std::snprintf(marker, sizeof marker, "snapshot src=0x%llx %ux%u mips=%u+%u",
                      static_cast<unsigned long long>(source.guest_address), source.width, source.height,
                      clamped_base, clamped_count);
        gpu_marker(cmd, marker);
    }
    transition_image(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition_image(cmd, snapshot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (uint32_t level = clamped_base; level < level_end; ++level) {
        if (!created && level < entry.level_epochs.size() && entry.level_epochs[level] == want_epoch)
            continue;
        for (const auto aspect : {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
            if (!(source.aspect & aspect)) continue;
            VkImageCopy region{};
            region.srcSubresource = region.dstSubresource = {aspect, level, 0, source.layers};
            region.extent = {std::max(1u, source.width >> level), std::max(1u, source.height >> level), 1};
            vkCmdCopyImage(cmd, source.image, source.layout, snapshot.image, snapshot.layout, 1, &region);
        }
        if (level < entry.level_epochs.size()) entry.level_epochs[level] = want_epoch;
    }
    transition_image(cmd, snapshot, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (clamped_base == 0 && clamped_count >= source.levels) entry.epoch = want_epoch;
    ++stats_.feedback_copies;
    if (passdump_active_)
        std::cerr << "[PD] SNAPSHOT src=0x" << std::hex << source.guest_address
                  << " " << std::dec << source.width << "x" << source.height
                  << " mips=" << clamped_base << "+" << clamped_count
                  << " fmt=" << int(source.vk_format) << " epoch=" << feedback_epoch_ << "\n";
}

void VulkanNvnEngine::invalidate_pool_mru(const PoolEntry *target) {
    const auto invalidate = [target](auto &entries) {
        for (auto &entry : entries) {
            if (!target || entry.pool == target) entry = {};
        }
    };
    invalidate(pool_mru_);
    invalidate(pool_page_cache_);
}

void VulkanNvnEngine::invalidate_desc_fastpath() {
    last_desc_layout_ = nullptr;
    last_prep_has_rt_alias_ = true;
}

VkDescriptorSet VulkanNvnEngine::desc_cache_find(const FrameSlot &slot, uint64_t sig_lo, uint64_t sig_hi) {
    const size_t n = slot.desc_cache.size();
    if (!n) return VK_NULL_HANDLE;
    const size_t mask = n - 1;
    size_t i = static_cast<size_t>(sig_lo ^ (sig_lo >> 29) ^ (sig_hi >> 17)) & mask;
    const uint32_t gen = slot.desc_cache_gen;
    for (;;) {
        const auto &e = slot.desc_cache[i];
        if (e.gen != gen) return VK_NULL_HANDLE;
        if (e.key_lo == sig_lo && e.key_hi == sig_hi) return e.set;
        i = (i + 1) & mask;
    }
}

void VulkanNvnEngine::desc_cache_insert(FrameSlot &slot, uint64_t sig_lo, uint64_t sig_hi, VkDescriptorSet set) {
    if (slot.desc_cache.empty()) {
        slot.desc_cache.resize(4096);
    } else if (slot.desc_cache_count * 3 >= slot.desc_cache.size() * 2) {
        std::vector<FrameSlot::DescCacheEntry> next(slot.desc_cache.size() * 2);
        const size_t nmask = next.size() - 1;
        const uint32_t gen = slot.desc_cache_gen;
        for (const auto &old : slot.desc_cache) {
            if (old.gen != gen) continue;
            size_t j = static_cast<size_t>(old.key_lo ^ (old.key_lo >> 29) ^ (old.key_hi >> 17)) & nmask;
            while (next[j].gen == gen) j = (j + 1) & nmask;
            next[j] = old;
        }
        slot.desc_cache = std::move(next);
    }
    const size_t mask = slot.desc_cache.size() - 1;
    size_t i = static_cast<size_t>(sig_lo ^ (sig_lo >> 29) ^ (sig_hi >> 17)) & mask;
    const uint32_t gen = slot.desc_cache_gen;
    while (slot.desc_cache[i].gen == gen) {
        if (slot.desc_cache[i].key_lo == sig_lo && slot.desc_cache[i].key_hi == sig_hi) {
            slot.desc_cache[i].set = set;
            return;
        }
        i = (i + 1) & mask;
    }
    slot.desc_cache[i] = {sig_lo, sig_hi, set, gen};
    ++slot.desc_cache_count;
}

void VulkanNvnEngine::reset_slot_descriptors(FrameSlot &slot) {
    vk_check(vkResetDescriptorPool(device_, slot.desc_pool, 0), "reset frame descriptor pool", &device_lost_);
    for (VkDescriptorPool p : slot.overflow_desc_pools) vkDestroyDescriptorPool(device_, p, nullptr);
    slot.overflow_desc_pools.clear();
    for (auto &[l, vec] : slot.free_desc_sets) vec.clear();
    if (++slot.desc_cache_gen == 0) {
        for (auto &e : slot.desc_cache) e.gen = 0;
        slot.desc_cache_gen = 1;
    }
    slot.desc_cache_count = 0;
    slot.desc_resource_epoch = desc_resource_epoch_;
    slot.used_overflow_staging = false;
}

bool VulkanNvnEngine::allocate_descriptor_set_batched(FrameSlot &slot, VkDescriptorSetLayout set_layout,
                                                      VkDescriptorSet &out) {
    auto &free_list = slot.free_desc_sets[set_layout];
    if (!free_list.empty()) {
        out = free_list.back();
        free_list.pop_back();
        return true;
    }
    constexpr uint32_t kBatch = 16;
    VkDescriptorSetLayout layouts[kBatch];
    for (uint32_t i = 0; i < kBatch; ++i) layouts[i] = set_layout;
    VkDescriptorSet sets[kBatch];
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = slot.overflow_desc_pools.empty() ? slot.desc_pool : slot.overflow_desc_pools.back();
    ai.descriptorSetCount = kBatch;
    ai.pSetLayouts = layouts;
    VkResult res = vkAllocateDescriptorSets(device_, &ai, sets);
    if (res == VK_ERROR_OUT_OF_POOL_MEMORY || res == VK_ERROR_FRAGMENTED_POOL) {
        VkDescriptorPool extra = create_descriptor_pool();
        slot.overflow_desc_pools.push_back(extra);
        ai.descriptorPool = extra;
        res = vkAllocateDescriptorSets(device_, &ai, sets);
        if (res != VK_SUCCESS) {
            ai.descriptorSetCount = 1;
            res = vkAllocateDescriptorSets(device_, &ai, &out);
            return res == VK_SUCCESS;
        }
    }
    if (res != VK_SUCCESS) return false;
    out = sets[0];
    free_list.insert(free_list.end(), sets + 1, sets + kBatch);
    return true;
}

uint64_t VulkanNvnEngine::ubo_gen_sum() const noexcept {
    uint64_t sum = 0;
    for (uint64_t g : ubo_gen_) sum = sum * 0x9e3779b97f4a7c15ull + g;
    return sum;
}

uint64_t VulkanNvnEngine::layout_ub_range_gen(const ProgramLayout &layout) const {
    if (dirty_ub_pages_.empty()) return 0;
    // Draws of one material ask this same question every frame, and the answer only changes when a
    // bound uniform changes (ubo_gen_) or an inline write lands (ub_shadow_gen_); both are cheap to
    // compare, and a stale entry cannot survive them.
    const uint64_t gen_sum = ubo_gen_sum();
    auto &memo = layout_ub_memo_[(reinterpret_cast<uintptr_t>(&layout) >> 4) & (layout_ub_memo_.size() - 1)];
    if (memo.layout == &layout && memo.ubo_gen == gen_sum && memo.shadow_gen == ub_shadow_gen_)
        return memo.result;
    uint64_t combined = 0;
    for (uint32_t st = 0; st < 6; ++st) {
        uint16_t mask = layout.ubo_slot_masks[st];
        while (mask) {
            const uint32_t s = static_cast<uint32_t>(std::countr_zero(mask));
            mask &= static_cast<uint16_t>(mask - 1u);
            const auto &ub = bound_ubos_[st][s];
            if (ub.addr && ub.size && ub.size <= 65536) {
                const uint64_t g = pending_ub_range_gen(ub.addr, ub.size);
                if (g) combined = mix64(combined, g ^ (uint64_t(st) << 56) ^ (uint64_t(s) << 48));
            }
        }
    }
    memo = {&layout, gen_sum, ub_shadow_gen_, combined};
    return combined;
}

void VulkanNvnEngine::sync_samp_pool_cache() {
    if (!bound_samp_pool_) return;
    if (cur_samp_pool_ && cur_samp_pool_addr_ == bound_samp_pool_) {
        if (horizon_.sampler_pool_gen.load(std::memory_order_acquire) == cur_samp_pool_->gen) return;
    }
    std::lock_guard hlock(horizon_.mutex);
    ++stats_.samp_pool_syncs;
    SampPoolTable *table = nullptr;
    if (bound_samp_pool_ == cur_samp_pool_addr_) {
        table = cur_samp_pool_;
    } else {
        auto it = samp_pools_.find(bound_samp_pool_);
        if (it == samp_pools_.end()) {
            // Cap the number of remembered pools. Dropping a table is safe: its entries only cache
            // resolution results, and every object they name is owned elsewhere.
            if (samp_pools_.size() >= 8) {
                auto oldest = samp_pools_.begin();
                for (auto cur = samp_pools_.begin(); cur != samp_pools_.end(); ++cur)
                    if (cur->second.last_use < oldest->second.last_use) oldest = cur;
                samp_pools_.erase(oldest);
            }
            it = samp_pools_.emplace(bound_samp_pool_, SampPoolTable{}).first;
        }
        table = &it->second;
        cur_samp_pool_ = table;
        cur_samp_pool_addr_ = bound_samp_pool_;
        ++samp_cache_epoch_;
        invalidate_desc_fastpath();
    }
    table->last_use = ++pool_table_clock_;

    bool any_bound_change = false;
    const bool has_prepared_bindings = prepared_tex_layout_ != nullptr;
    const uint64_t cur_gen = horizon_.sampler_pool_gen.load(std::memory_order_relaxed);
    const bool full_reset = (horizon_.sampler_pool_reset_gen != table->reset_gen) ||
                            (cur_gen != horizon_.sampler_pool_dirty_gen);
    table->gen = cur_gen;
    bool any_invalidated = false;
    if (full_reset) {
        table->reset_gen = horizon_.sampler_pool_reset_gen;
        for (auto &[addr, other] : samp_pools_) {
            other.gen = cur_gen;
            other.reset_gen = horizon_.sampler_pool_reset_gen;
            ++other.epoch;
            if (other.epoch == 0) {
                for (auto &e : other.entries) e.gen = 0;
                other.epoch = 1;
            }
        }
        horizon_.dirty_sampler_slots.clear();
        any_invalidated = true;
    } else {
        // Apply the dirty slots to every remembered pool, then clear the shared list: a pool that
        // is not bound right now must not lose its invalidation to the bound one's sync.
        for (const auto &d : horizon_.dirty_sampler_slots) {
            const auto pit = samp_pools_.find(d.pool);
            if (pit == samp_pools_.end()) continue;
            auto &entries = pit->second.entries;
            if (d.index < entries.size()) {
                // Entry stamps compare against the table epoch, so zeroing one entry invalidates
                // exactly that descriptor slot; the rest of the pool stays resolved.
                entries[d.index].gen = 0;
                any_invalidated = true;
                if (!any_bound_change && d.pool == bound_samp_pool_)
                    any_bound_change = binding_uses_samp(d.index);
            }
        }
        horizon_.dirty_sampler_slots.clear();
    }
    // Only the slots the last prepared draw binds can make its descriptor set stale; a change
    // anywhere else leaves the descriptor fast path valid.
    if (full_reset || (any_invalidated && (any_bound_change || !has_prepared_bindings))) {
        ++samp_cache_epoch_;
        invalidate_desc_fastpath();
    }
}

bool VulkanNvnEngine::binding_uses_samp(uint32_t samp_id) const {
    if (!prepared_tex_layout_) return true;
    if (prepared_tex_layout_->has_standalone_sampler) return true;
    for (size_t index : prepared_tex_layout_->texture_binding_indices)
        if (prepared_tex_bindings_[index].samp_id == samp_id) return true;
    return false;
}

void VulkanNvnEngine::sync_tex_pool_cache() {
    if (!bound_tex_pool_) return;
    if (cur_tex_pool_ && cur_tex_pool_addr_ == bound_tex_pool_) {
        if (horizon_.texture_pool_gen.load(std::memory_order_acquire) == cur_tex_pool_->gen) return;
    }
    std::lock_guard hlock(horizon_.mutex);
    ++stats_.tex_pool_syncs;
    TexPoolTable *table = nullptr;
    if (bound_tex_pool_ == cur_tex_pool_addr_) {
        table = cur_tex_pool_;
    } else {
        auto it = tex_pools_.find(bound_tex_pool_);
        if (it == tex_pools_.end()) {
            // Cap the number of remembered pools. Dropping a table is safe: its entries only cache
            // resolution results, and every object they name is owned elsewhere.
            if (tex_pools_.size() >= 8) {
                auto oldest = tex_pools_.begin();
                for (auto cur = tex_pools_.begin(); cur != tex_pools_.end(); ++cur)
                    if (cur->second.last_use < oldest->second.last_use) oldest = cur;
                tex_pools_.erase(oldest);
            }
            it = tex_pools_.emplace(bound_tex_pool_, TexPoolTable{}).first;
        }
        table = &it->second;
        ++stats_.tex_pool_switches;
        cur_tex_pool_ = table;
        cur_tex_pool_addr_ = bound_tex_pool_;
        ++tex_cache_epoch_;
        invalidate_desc_fastpath();
    }
    table->last_use = ++pool_table_clock_;

    bool any_bound_change = false;
    const bool has_prepared_bindings = prepared_tex_layout_ != nullptr;
    const uint64_t cur_gen = horizon_.texture_pool_gen.load(std::memory_order_relaxed);
    const bool full_reset = (horizon_.texture_pool_reset_gen != table->reset_gen) ||
                            (cur_gen != horizon_.texture_pool_dirty_gen);
    table->gen = cur_gen;
    bool any_invalidated = false;
    if (full_reset) {
        table->reset_gen = horizon_.texture_pool_reset_gen;
        for (auto &[addr, other] : tex_pools_) {
            other.gen = cur_gen;
            other.reset_gen = horizon_.texture_pool_reset_gen;
            ++other.epoch;
            if (other.epoch == 0) {
                for (auto &e : other.entries) e.gen = 0;
                other.epoch = 1;
            }
        }
        horizon_.dirty_texture_slots.clear();
        any_invalidated = true;
    } else {
        // Apply the dirty slots to every remembered pool, then clear the shared list: a pool that
        // is not bound right now must not lose its invalidation to the bound one's sync.
        for (const auto &d : horizon_.dirty_texture_slots) {
            const auto pit = tex_pools_.find(d.pool);
            if (pit == tex_pools_.end()) continue;
            auto &entries = pit->second.entries;
            if (d.index < entries.size()) {
                // Entry stamps compare against the table epoch, so zeroing one entry invalidates
                // exactly that descriptor slot; the rest of the pool stays resolved.
                entries[d.index].gen = 0;
                any_invalidated = true;
                if (!any_bound_change && d.pool == bound_tex_pool_)
                    any_bound_change = binding_uses_tex(d.index);
            }
        }
        horizon_.dirty_texture_slots.clear();
    }
    // Only the slots the last prepared draw binds can make its descriptor set stale; a change
    // anywhere else leaves the descriptor fast path valid.
    if (full_reset || (any_invalidated && (any_bound_change || !has_prepared_bindings))) {
        ++tex_cache_epoch_;
        invalidate_desc_fastpath();
    }
}

bool VulkanNvnEngine::binding_uses_tex(uint32_t tex_id) const {
    if (!prepared_tex_layout_) return true;
    for (size_t index : prepared_tex_layout_->texture_binding_indices)
        if (prepared_tex_bindings_[index].tex_id == tex_id) return true;
    return false;
}

const VulkanNvnEngine::CachedSampPoolEntry *VulkanNvnEngine::resolve_samp_pool_entry(uint32_t samp_id) {
    if (!bound_samp_pool_ || samp_id >= 8192) return nullptr;
    sync_samp_pool_cache();
    SampPoolTable *table = cur_samp_pool_;
    if (!table) return nullptr;
    if (samp_id < table->entries.size() && table->entries[samp_id].gen == table->epoch)
        return &table->entries[samp_id];
    ++stats_.samp_slow_resolves;
    if (samp_id >= table->entries.size())
        table->entries.resize((size_t(samp_id) + 256) & ~size_t(255));
    pc_aot::SamplerState sstate{};
    bool found = false;
    {
        std::lock_guard hlock(horizon_.mutex);
        if (const auto pit = horizon_.sampler_descriptors.find(bound_samp_pool_);
            pit != horizon_.sampler_descriptors.end()) {
            if (const auto sit = pit->second.find(samp_id); sit != pit->second.end()) {
                sstate = sit->second;
                found = true;
            }
        }
    }
    auto &e = table->entries[samp_id];
    e.gen = table->epoch;
    e.has_desc = found;
    if (found) {
        e.sampler = sampler_cache_.get(sstate, false);
        e.sampler_3d = sampler_cache_.get(sstate, true);
        e.min_lod = sstate.min_lod;
        e.max_lod = sstate.max_lod;
        e.is_compare = sstate.compare_mode == NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE;
    } else {
        e.sampler = sampler_cache_.default_sampler();
        e.sampler_3d = e.sampler;
        e.min_lod = 0.0f;
        e.max_lod = 1000.0f;
        e.is_compare = false;
    }
    return &e;
}

VkSampler VulkanNvnEngine::get_sampler_by_id(uint32_t samp_id) {
    const auto *e = resolve_samp_pool_entry(samp_id);
    return e ? e->sampler : sampler_cache_.default_sampler();
}

const VulkanNvnEngine::CachedTexPoolEntry *VulkanNvnEngine::resolve_tex_pool_entry(uint32_t tex_id,
                                                                                   VkCommandBuffer cmd,
                                                                                   bool upload_from_guest) {
    if (!bound_tex_pool_ || tex_id >= 65536) return nullptr;
    sync_tex_pool_cache();
    TexPoolTable *table = cur_tex_pool_;
    if (!table) return nullptr;
    if (tex_id < table->entries.size() && table->entries[tex_id].gen == table->epoch) {
        auto &e = table->entries[tex_id];
        if (!e.valid || !e.ct) return &e;
        if (!upload_from_guest || e.ct->upload_retry_epoch == submit_epoch_ ||
            (e.ct->uploaded && (!e.ct->is_linear || e.ct->linear_sync_checked_epoch == submit_epoch_))) {
            return &e;
        }
        e.ct->upload_retry_epoch = submit_epoch_;
        // Slow path: texture was invalidated (e.g. WriteTexels / Flush) or is a linear font atlas needing per-submit sync.
        pc_aot::TextureDescriptor desc{};
        bool found = false;
        {
            std::lock_guard hlock(horizon_.mutex);
            if (const auto pit = horizon_.texture_descriptors.find(bound_tex_pool_);
                pit != horizon_.texture_descriptors.end()) {
                if (const auto tit = pit->second.find(tex_id); tit != pit->second.end()) {
                    desc = tit->second;
                    found = true;
                }
            }
        }
        if (found) get_or_create_texture(desc.texture, true, cmd);
        return &e;
    }
    ++stats_.tex_slow_resolves;
    if (tex_id >= table->entries.size())
        table->entries.resize((size_t(tex_id) + 256) & ~size_t(255));
    pc_aot::TextureDescriptor desc{};
    bool found = false;
    {
        std::lock_guard hlock(horizon_.mutex);
        if (const auto pit = horizon_.texture_descriptors.find(bound_tex_pool_);
            pit != horizon_.texture_descriptors.end()) {
            if (const auto tit = pit->second.find(tex_id); tit != pit->second.end()) {
                desc = tit->second;
                found = true;
            }
        }
    }
    auto &e = table->entries[tex_id];
    e = {};
    e.gen = table->epoch;
    if (!found) return &e;
    auto *ct = get_or_create_texture(desc.texture, upload_from_guest, cmd);
    if (!ct) return &e;
    e.ct = ct;
    e.view = desc.view;
    e.descriptor_swizzle = static_cast<uint16_t>((desc.texture.state.swizzle & 0xfffu) |
        (nvk::format(desc.texture.state.description.format).noalpha ? 0x1000u : 0u));
    e.stencil = desc.texture.state.stencil;
    e.valid = true;

    const auto &v = e.view;
    if (ct->view && !v.set_levels && !v.set_layers && !v.set_format &&
        !v.set_target && !v.set_swizzle && !v.set_dsmode &&
        e.descriptor_swizzle == ct->swizzle && e.stencil == ct->stencil) {
        e.default_view = ct->view;
        e.default_view_type = ct->view_type;
    } else {
        SubViewKey svk{};
        svk.base_level = v.set_levels ? std::min<uint32_t>(v.base_level, ct->levels - 1) : 0u;
        svk.level_count = (v.set_levels && v.nlevels)
            ? std::min<uint32_t>(v.nlevels, ct->levels - svk.base_level)
            : (ct->levels - svk.base_level);
        svk.view_type = v.set_target ? nvn_target_to_view_type(v.target) : ct->view_type;
        const bool is_3d_as_2d = (ct->view_type == VK_IMAGE_VIEW_TYPE_3D &&
                                  (svk.view_type == VK_IMAGE_VIEW_TYPE_2D ||
                                   svk.view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY));
        if (is_3d_as_2d) svk.level_count = 1u;
        const uint32_t slice_limit = is_3d_as_2d ? std::max(1u, ct->depth >> svk.base_level) : ct->layers;
        svk.base_layer = v.set_layers ? std::min<uint32_t>(v.min_layer, slice_limit - 1) : 0u;
        svk.layer_count = (v.set_layers && v.nlayers)
            ? std::min<uint32_t>(v.nlayers, slice_limit - svk.base_layer)
            : (slice_limit - svk.base_layer);
        if (svk.view_type == VK_IMAGE_VIEW_TYPE_CUBE) {
            if (svk.layer_count >= 6) svk.layer_count = 6;
            else svk.view_type = VK_IMAGE_VIEW_TYPE_2D;
        } else if (svk.view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && svk.layer_count >= 6) {
            svk.layer_count = (svk.layer_count / 6) * 6;
        }
        if (svk.view_type == VK_IMAGE_VIEW_TYPE_2D || svk.view_type == VK_IMAGE_VIEW_TYPE_1D)
            svk.layer_count = 1;
        svk.format = ct->vk_format;
        bool noalpha = (e.descriptor_swizzle & 0x1000u) != 0;
        if (v.set_format && v.format != 0) {
            const auto &vf = nvk::format(v.format);
            if (vf.kind == FmtKind::Astc) {
                bool astc_srgb = false;
                const VkFormat nat = astc_native_vk_format(v.format, astc_srgb);
                if (supports_astc_ldr_ && nat != VK_FORMAT_UNDEFINED) svk.format = nat;
                else svk.format = astc_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
            } else if (vf.vk != VK_FORMAT_UNDEFINED) {
                svk.format = resolve_depth_format(vf.vk);
            }
            noalpha = vf.noalpha;
        }
        uint16_t swz = e.descriptor_swizzle & 0xfffu;
        if (v.set_swizzle) {
            swz = static_cast<uint16_t>(
                (v.swz[0] & 7u) | ((v.swz[1] & 7u) << 3) |
                ((v.swz[2] & 7u) << 6) | ((v.swz[3] & 7u) << 9));
        }
        svk.swizzle = static_cast<uint16_t>(swz | (noalpha ? 0x1000u : 0u));
        const bool want_stencil = v.set_dsmode
            ? (v.dsmode == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL)
            : (e.stencil != 0);
        if (want_stencil && (ct->aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
            svk.aspect = VK_IMAGE_ASPECT_STENCIL_BIT;
        else if (ct->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
            svk.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        else
            svk.aspect = ct->aspect;
        e.default_view = get_or_create_subview(*ct, svk);
        e.default_view_type = svk.view_type;
    }
    return &e;
}

void VulkanNvnEngine::apply_window_icon() {
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    if (!glfw_window_ || config_.window_icon_path.empty()) return;
    std::error_code ec;
    if (!std::filesystem::exists(config_.window_icon_path, ec)) return;
    std::vector<uint8_t> rgba;
    int img_w = 0, img_h = 0;
#ifdef _WIN32
    const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool need_uninit = (hr_co == S_OK || hr_co == S_FALSE);
    IWICImagingFactory *factory = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory))) && factory) {
        IWICBitmapDecoder *decoder = nullptr;
        const std::wstring wpath = config_.window_icon_path.wstring();
        if (SUCCEEDED(factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ,
                                                         WICDecodeMetadataCacheOnLoad, &decoder)) && decoder) {
            IWICBitmapFrameDecode *frame = nullptr;
            if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
                UINT w = 0, h = 0;
                if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 2048 && h <= 2048) {
                    IWICFormatConverter *conv = nullptr;
                    if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv) {
                        if (SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                                       WICBitmapDitherTypeNone, nullptr, 0.0,
                                                       WICBitmapPaletteTypeCustom))) {
                            const UINT stride = w * 4u;
                            rgba.resize(size_t(stride) * h);
                            if (SUCCEEDED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(rgba.size()), rgba.data()))) {
                                img_w = static_cast<int>(w);
                                img_h = static_cast<int>(h);
                            } else {
                                rgba.clear();
                            }
                        }
                        conv->Release();
                    }
                }
                frame->Release();
            }
            decoder->Release();
        }
        factory->Release();
    }
    if (need_uninit) CoUninitialize();
#elif defined(INKYPAINT_HAS_LIBJPEG)
    if (FILE *fp = std::fopen(config_.window_icon_path.c_str(), "rb")) {
        jpeg_decompress_struct cinfo{};
        jpeg_error_mgr jerr{};
        cinfo.err = jpeg_std_error(&jerr);
        jpeg_create_decompress(&cinfo);
        jpeg_stdio_src(&cinfo, fp);
        if (jpeg_read_header(&cinfo, TRUE) == JPEG_HEADER_OK) {
            cinfo.out_color_space = JCS_RGB;
            if (jpeg_start_decompress(&cinfo) && cinfo.output_width > 0 && cinfo.output_height > 0 &&
                cinfo.output_width <= 2048 && cinfo.output_height <= 2048) {
                img_w = static_cast<int>(cinfo.output_width);
                img_h = static_cast<int>(cinfo.output_height);
                rgba.resize(size_t(img_w) * size_t(img_h) * 4u);
                std::vector<uint8_t> row(size_t(img_w) * 3u);
                while (cinfo.output_scanline < cinfo.output_height) {
                    JSAMPROW rp = row.data();
                    const JDIMENSION y = cinfo.output_scanline;
                    if (jpeg_read_scanlines(&cinfo, &rp, 1) != 1) break;
                    uint8_t *dst = rgba.data() + size_t(y) * size_t(img_w) * 4u;
                    for (int x = 0; x < img_w; ++x) {
                        dst[x * 4 + 0] = row[x * 3 + 0];
                        dst[x * 4 + 1] = row[x * 3 + 1];
                        dst[x * 4 + 2] = row[x * 3 + 2];
                        dst[x * 4 + 3] = 255;
                    }
                }
                jpeg_finish_decompress(&cinfo);
            }
        }
        jpeg_destroy_decompress(&cinfo);
        std::fclose(fp);
    }
#endif
    if (img_w > 0 && img_h > 0 && !rgba.empty()) {
        GLFWimage gimg{img_w, img_h, rgba.data()};
        glfwSetWindowIcon(glfw_window_, 1, &gimg);
    }
#endif
}

void VulkanNvnEngine::handle_window_close_if_requested() {
    if (!window_should_close()) return;
    if (window_closing_.exchange(true)) return;
    std::cerr << "[PC Vulkan] Window close requested, shutting down cleanly...\n";
    if (!config_.pipeline_cache_path.empty() && !device_lost_ &&
        pipeline_cache_changes_ > saved_pipeline_misses_) {
        shader_lib_.save_pipeline_cache(false);
    }
    pc_aot::plugins::on_exit();
    std::cerr.flush();
    std::_Exit(0);
}

void VulkanNvnEngine::prepare_textures_for_layout(VkCommandBuffer cmd, const ProgramLayout &layout,
                                                  const pc_nvn_pipeline_state *graphics_state,
                                                  uint32_t fragment_outputs) {
    const bool for_graphics = graphics_state != nullptr;
    draw_feedback_sources_.fill(nullptr);
    has_draw_feedback_ = false;
    if (prepared_tex_bindings_.size() < layout.bindings.size())
        prepared_tex_bindings_.resize(layout.bindings.size());
    prepared_tex_layout_ = &layout;

    struct LocalUboView {
        const uint8_t *ptr;
        uint64_t size;
    };
    std::array<std::array<LocalUboView, 16>, 6> local_ubos;
    std::array<uint16_t, 6> checked_slots{};
    auto read_guest_ubo_u32 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint32_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        auto &lv = local_ubos[stage][ubo_slot];
        const uint16_t bit = static_cast<uint16_t>(1u << ubo_slot);
        if (!(checked_slots[stage] & bit)) {
            checked_slots[stage] |= bit;
            lv = {};
            const auto &ub = bound_ubos_[stage][ubo_slot];
            if (ub.addr && ub.size) {
                lv.size = ub.size;
                if (pending_ub_range_gen(ub.addr, ub.size) == 0) {
                    uint64_t vs = 0, ve = 0, pb = 0;
                    if (horizon_.virtual_memory.lookup_contiguous_run(ub.addr, ub.size, vs, ve, pb)) {
                        const auto span = horizon_.arena.readable_prefix(pb + (ub.addr - vs), ub.size);
                        if (span.size() == ub.size) {
                            lv.ptr = span.data();
                        }
                    }
                }
            }
        }
        if (uint64_t(byte_off) + 4 > lv.size) return 0;
        uint32_t val = 0;
        if (lv.ptr) {
            std::memcpy(&val, lv.ptr + byte_off, 4);
            return val;
        }
        const auto &ub = bound_ubos_[stage][ubo_slot];
        read_guest_ubo_bytes(ub.addr + byte_off, &val, 4);
        return val;
    };

    auto active_color_mask_for = [&](const CachedTexture *ct) -> uint8_t {
        if (!for_graphics || !ct) return 0;
        uint8_t mask = 0;
        for (uint32_t i = 0; i < active_color_count_; ++i)
            if (active_color_[i] == ct) mask |= static_cast<uint8_t>(1u << i);
        return mask;
    };

    bool want_depth_ro = false;
    bool want_depth_feedback = false;
    uint8_t want_color_gen = 0;
    uint8_t want_color_feedback = 0;
    uint8_t color_writes = 0;
    bool depth_writes = false;
    bool any_rt_alias = false;
    if (for_graphics && !graphics_state->rasterizer_discard) {
        uint32_t channels = graphics_state->channels.mask;
        if (fragment_outputs) channels &= fragment_outputs;
        for (uint32_t i = 0; i < active_color_count_; ++i)
            if ((channels >> (4 * i)) & 0xfu) color_writes |= 1u << i;
    }
    if (for_graphics) {
        const auto &ds = graphics_state->depth_stencil;
        depth_writes = (ds.dt && ds.dw) || (ds.st &&
            ((graphics_state->stencil_write_mask[0] && (ds.fail_f != NVN_STENCIL_OP_KEEP ||
                 ds.zfail_f != NVN_STENCIL_OP_KEEP || ds.zpass_f != NVN_STENCIL_OP_KEEP)) ||
             (graphics_state->stencil_write_mask[1] && (ds.fail_b != NVN_STENCIL_OP_KEEP ||
                 ds.zfail_b != NVN_STENCIL_OP_KEEP || ds.zpass_b != NVN_STENCIL_OP_KEEP))));
    }
    std::array<CachedTexture *, 16> storage_bound_cts{};
    uint32_t storage_bound_count = 0;
    for (size_t bi : layout.texture_binding_indices) {
        const auto &b = layout.bindings[bi];
        const uint32_t stage = vk_stage_to_nvn(b.stages);
        uint64_t tex_handle = 0;
        uint64_t samp_handle = 0;
        if (b.kind == BindingKind::TextureBindless) {
            tex_handle = read_guest_ubo_u32(stage, b.slot, b.byte_offset);
            if (b.handle_type == 1) {
                if (b.sampler_cbuf == 2 && b.sampler_offset >= DMSH_C2_SAMP) {
                    const uint32_t sr = (b.sampler_offset - DMSH_C2_SAMP) / DMSH_C2_ROW;
                    if (sr < bound_samplers_[stage].size()) samp_handle = bound_samplers_[stage][sr];
                } else if (b.sampler_cbuf >= 3) {
                    samp_handle = read_guest_ubo_u32(stage, b.sampler_cbuf - 3, b.sampler_offset);
                }
            } else if (b.handle_type == 3) {
                samp_handle = uint64_t(b.sampler_offset / 4) << 20;
            } else {
                samp_handle = tex_handle;
            }
        } else if (b.kind == BindingKind::ImageSlot) {
            if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_images_[stage].size()))
                tex_handle = bound_images_[stage][b.slot];
        } else if (b.kind == BindingKind::ImageBindless) {
            tex_handle = read_guest_ubo_u32(stage, b.slot, b.byte_offset);
        } else if (b.kind == BindingKind::TextureSeparate) {
            if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_textures_[stage].size()))
                tex_handle = bound_textures_[stage][b.slot];
            if (b.sampler_slot >= 0 && b.sampler_slot < static_cast<int32_t>(bound_samplers_[stage].size()))
                samp_handle = bound_samplers_[stage][b.sampler_slot];
        } else {
            if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_textures_[stage].size()))
                tex_handle = samp_handle = bound_textures_[stage][b.slot];
        }
        const uint32_t tex_id = static_cast<uint32_t>(tex_handle & 0xfffffu);
        const uint32_t samp_id = static_cast<uint32_t>((samp_handle >> 20) & 0xfffu);
        auto &pb = prepared_tex_bindings_[bi];
        pb.tex_id = tex_id;
        pb.samp_id = samp_id;
        pb.valid = false;
        pb.ct = nullptr;
        const auto *te = resolve_tex_pool_entry(tex_id, cmd, true);
        if (!te || !te->valid || !te->ct) continue;
        auto *ct = te->ct;
        pb.ct = ct;
        pb.view = te->view;
        pb.default_view = te->default_view;
        pb.default_view_type = te->default_view_type;
        pb.descriptor_swizzle = te->descriptor_swizzle;
        pb.stencil = te->stencil;
        pb.valid = true;

        auto compute_snap_mips = [&](uint32_t &out_base, uint32_t &out_cnt) {
            out_base = 0;
            out_cnt = ct->levels;
            if (pb.view.set_levels) {
                out_base = std::min<uint32_t>(pb.view.base_level, ct->levels - 1);
                out_cnt = pb.view.nlevels ? std::min<uint32_t>(pb.view.nlevels, ct->levels - out_base)
                                          : (ct->levels - out_base);
                return;
            }
            if (ct->levels > 1) {
                if (const auto *se = resolve_samp_pool_entry(samp_id); se && se->has_desc) {
                    const float lo_f = se->min_lod;
                    const float hi_f = se->max_lod;
                    if (lo_f >= 0.0f && hi_f >= lo_f && hi_f < float(ct->levels)) {
                        const uint32_t lo = static_cast<uint32_t>(std::floor(lo_f));
                        const uint32_t hi = std::min<uint32_t>(static_cast<uint32_t>(std::ceil(hi_f)), ct->levels - 1);
                        if (lo < ct->levels && hi >= lo) {
                            out_base = lo;
                            out_cnt = hi - lo + 1;
                        }
                    }
                }
            }
        };

        auto compute_snap_layers = [&](uint32_t &out_base, uint32_t &out_cnt) {
            const uint32_t total_layers = (ct->view_type == VK_IMAGE_VIEW_TYPE_3D) ? ct->depth : ct->layers;
            if (pb.view.set_layers) {
                out_base = std::min<uint32_t>(pb.view.min_layer, total_layers > 0 ? total_layers - 1u : 0u);
                out_cnt = pb.view.nlayers ? std::min<uint32_t>(pb.view.nlayers, total_layers - out_base)
                                          : (total_layers - out_base);
                return;
            }
            out_base = 0;
            out_cnt = std::max(1u, total_layers);
        };

        const bool sampled = b.type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        const bool sampled_feedback = ct->feedback_attachment && sampled;
        const bool can_snapshot = sampled && !ct->block_attachment &&
            ct->view_type != VK_IMAGE_VIEW_TYPE_1D && ct->view_type != VK_IMAGE_VIEW_TYPE_1D_ARRAY &&
            ct->view_type != VK_IMAGE_VIEW_TYPE_3D;
        if (for_graphics && ct == active_depth_) {
            any_rt_alias = true;
            ++diag_depth_ro_hits_;
            if (sampled && !depth_writes && supports_attachment_store_none_) {
                // A shader can read the depth image outside the pixels covered by the draw.
                // Even an otherwise read-only pass must omit its attachment store.
                want_depth_ro = true;
                continue;
            }
            uint32_t sb = 0, sc = ct->levels;
            compute_snap_mips(sb, sc);
            uint32_t lb = 0, lc = ct->layers;
            compute_snap_layers(lb, lc);
            const bool mip_overlaps = active_depth_level_ >= sb && active_depth_level_ < sb + sc;
            const bool layer_overlaps =
                (lb < active_depth_base_layer_ + active_depth_layer_count_) &&
                (active_depth_base_layer_ < lb + lc);
            // Disjoint subresources (e.g. Hi-Z mip L-1 sampled while writing mip L) have no
            // read-after-write hazard on the same texel, so avoid full-image snapshot copies.
            if (sampled_feedback && (!mip_overlaps || !layer_overlaps)) {
                want_depth_feedback = true;
                continue;
            }
            if (can_snapshot) {
                snapshot_attachment(cmd, *ct, sb, sc);
                draw_feedback_sources_.back() = ct;
                has_draw_feedback_ = true;
                continue;
            }
            want_depth_feedback |= sampled_feedback;
            want_depth_ro |= !sampled_feedback;
            continue;
        }
        if (const uint8_t cm = active_color_mask_for(ct)) {
            any_rt_alias = true;
            if ((cm & color_writes) && can_snapshot) {
                uint32_t sb = 0, sc = ct->levels;
                compute_snap_mips(sb, sc);
                uint32_t lb = 0, lc = ct->layers;
                compute_snap_layers(lb, lc);
                bool any_subresource_overlap = false;
                uint8_t written_cm = cm & color_writes;
                while (written_cm) {
                    const uint32_t ci = static_cast<uint32_t>(std::countr_zero(uint32_t(written_cm)));
                    written_cm &= static_cast<uint8_t>(written_cm - 1u);
                    const bool mip_ov = active_color_levels_[ci] >= sb && active_color_levels_[ci] < sb + sc;
                    const bool lay_ov =
                        (lb < active_color_base_layers_[ci] + active_color_layer_counts_[ci]) &&
                        (active_color_base_layers_[ci] < lb + lc);
                    if (mip_ov && lay_ov) { any_subresource_overlap = true; break; }
                }
                if (!any_subresource_overlap && sampled_feedback) {
                    // Bloom / blur / mip-chain passes sample mip L-1 while writing mip L of the
                    // same VkImage. Use attachment feedback layout directly with zero copy.
                    want_color_feedback |= cm;
                    ++diag_color_fb_hits_;
                    continue;
                }
                // NVN texture fetches see the contents before the overlapping writes.
                // Retain that version until the next game barrier or submission.
                snapshot_attachment(cmd, *ct, sb, sc);
                draw_feedback_sources_[std::countr_zero(uint32_t(cm))] = ct;
                has_draw_feedback_ = true;
                continue;
            }
            if (sampled_feedback) want_color_feedback |= cm;
            else want_color_gen |= cm;
            ++diag_color_fb_hits_;
            continue;
        }
        bool aliased_storage = false;
        if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
            if (storage_bound_count < storage_bound_cts.size())
                storage_bound_cts[storage_bound_count++] = ct;
        } else if (storage_bound_count > 0) {
            for (uint32_t si = 0; si < storage_bound_count; ++si) {
                if (storage_bound_cts[si] == ct) { aliased_storage = true; break; }
            }
        }
        const VkImageLayout want = (b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || aliased_storage)
            ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (ct->layout != want) {
            end_render_pass(cmd);
            transition_image(cmd, *ct, want);
        }
        if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
            ct->uploaded = true;
            ct->guest_sourced = false;   // a compute or fragment write owns the contents now
        }
    }
    // If a sampled binding preceded a storage binding on the same texture, ensure it stays in GENERAL.
    for (uint32_t si = 0; si < storage_bound_count; ++si) {
        if (storage_bound_cts[si]->layout != VK_IMAGE_LAYOUT_GENERAL) {
            end_render_pass(cmd);
            transition_image(cmd, *storage_bound_cts[si], VK_IMAGE_LAYOUT_GENERAL);
        }
    }
    last_prep_has_rt_alias_ = any_rt_alias;
    want_color_feedback &= ~want_color_gen;
    want_depth_feedback &= !want_depth_ro;
    // Keep a read-only depth render pass alive across subsequent draws that don't write depth/stencil,
    // eliminating 50+ unnecessary render-pass breaks & full-screen depth transitions per battle frame.
    if (for_graphics && in_render_pass_ && active_depth_read_only_ && !depth_writes && !want_depth_feedback)
        want_depth_ro = true;
    if (for_graphics && (want_depth_ro != active_depth_read_only_ || want_color_gen != active_color_general_mask_ ||
                         want_color_feedback != active_color_feedback_mask_ ||
                         want_depth_feedback != active_depth_feedback_)) {
        end_render_pass(cmd);
        active_depth_read_only_ = active_depth_ ? want_depth_ro : false;
        active_color_general_mask_ = want_color_gen;
        active_color_feedback_mask_ = want_color_feedback;
        active_depth_feedback_ = want_depth_feedback;
    }
}

const char *VulkanNvnEngine::bind_descriptors_for_layout(VkCommandBuffer cmd, VkPipelineBindPoint bind_point,
                                                         const ProgramLayout &layout, const BoundProgram &prog,
                                                         VkPipelineLayout override_pipe_layout) {
    if (layout.bindings.empty() || !active_slot_) return nullptr;
    const VkPipelineLayout bind_pipe_layout = override_pipe_layout ? override_pipe_layout : layout.pipeline_layout;

    // Hash the exact set of bound Vulkan resources with a 128-bit signature so identical draws
    // (including across frames) reuse VkDescriptorSet without vkUpdateDescriptorSets.
    uint64_t sig_lo = 14695981039346656037ull ^ reinterpret_cast<uintptr_t>(layout.set_layout);
    uint64_t sig_hi = 0x9e3779b97f4a7c15ull ^ (reinterpret_cast<uintptr_t>(layout.set_layout) * 0xbf58476d1ce4e5b9ull);
    auto mix_buf = [&](const VkDescriptorBufferInfo &bi) {
        const uint64_t h = reinterpret_cast<uintptr_t>(bi.buffer);
        sig_lo = (sig_lo ^ h ^ (bi.offset * 0x9e3779b97f4a7c15ull)) * 0xbf58476d1ce4e5b9ull;
        sig_hi = (sig_hi ^ bi.range ^ (h * 0x94d049bb133111ebull) ^ bi.offset) * 0x94d049bb133111ebull;
    };
    auto mix_img = [&](const VkDescriptorImageInfo &ii) {
        const uint64_t sh = reinterpret_cast<uintptr_t>(ii.sampler);
        const uint64_t vh = reinterpret_cast<uintptr_t>(ii.imageView);
        const uint64_t lh = static_cast<uint64_t>(ii.imageLayout);
        sig_lo = (sig_lo ^ vh ^ (sh * 0x9e3779b97f4a7c15ull) ^ (lh << 48)) * 0xbf58476d1ce4e5b9ull;
        sig_hi = (sig_hi ^ sh ^ (vh * 0x94d049bb133111ebull) ^ lh) * 0x94d049bb133111ebull;
    };
    constexpr size_t kStackWrites = 64;
    DescUpdateSlot stack_slots[kStackWrites];
    std::vector<DescUpdateSlot> heap_slots;
    DescUpdateSlot *slots_ptr = stack_slots;
    const size_t write_count = layout.bindings.size();
    if (write_count > kStackWrites) {
        heap_slots.resize(write_count);
        slots_ptr = heap_slots.data();
    }

    struct LocalUboView {
        const uint8_t *ptr;
        uint64_t size;
    };
    std::array<std::array<LocalUboView, 16>, 6> local_ubos;
    std::array<uint16_t, 6> checked_slots{};
    auto read_guest_ubo_u32 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint32_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        auto &lv = local_ubos[stage][ubo_slot];
        const uint16_t bit = static_cast<uint16_t>(1u << ubo_slot);
        if (!(checked_slots[stage] & bit)) {
            checked_slots[stage] |= bit;
            lv = {};
            const auto &ub = bound_ubos_[stage][ubo_slot];
            if (ub.addr && ub.size) {
                lv.size = ub.size;
                if (pending_ub_range_gen(ub.addr, ub.size) == 0) {
                    uint64_t vs = 0, ve = 0, pb = 0;
                    if (horizon_.virtual_memory.lookup_contiguous_run(ub.addr, ub.size, vs, ve, pb)) {
                        const auto span = horizon_.arena.readable_prefix(pb + (ub.addr - vs), ub.size);
                        if (span.size() == ub.size) {
                            lv.ptr = span.data();
                        }
                    }
                }
            }
        }
        if (uint64_t(byte_off) + 4 > lv.size) return 0;
        uint32_t val = 0;
        if (lv.ptr) {
            std::memcpy(&val, lv.ptr + byte_off, 4);
            return val;
        }
        const auto &ub = bound_ubos_[stage][ubo_slot];
        read_guest_ubo_bytes(ub.addr + byte_off, &val, 4);
        return val;
    };

    auto read_guest_ubo_u64 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint64_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        auto &lv = local_ubos[stage][ubo_slot];
        const uint16_t bit = static_cast<uint16_t>(1u << ubo_slot);
        if (!(checked_slots[stage] & bit)) {
            checked_slots[stage] |= bit;
            lv = {};
            const auto &ub = bound_ubos_[stage][ubo_slot];
            if (ub.addr && ub.size) {
                lv.size = ub.size;
                if (pending_ub_range_gen(ub.addr, ub.size) == 0) {
                    uint64_t vs = 0, ve = 0, pb = 0;
                    if (horizon_.virtual_memory.lookup_contiguous_run(ub.addr, ub.size, vs, ve, pb)) {
                        const auto span = horizon_.arena.readable_prefix(pb + (ub.addr - vs), ub.size);
                        if (span.size() == ub.size) {
                            lv.ptr = span.data();
                        }
                    }
                }
            }
        }
        if (uint64_t(byte_off) + 8 > lv.size) return 0;
        uint64_t val = 0;
        if (lv.ptr) {
            std::memcpy(&val, lv.ptr + byte_off, 8);
            return val;
        }
        const auto &ub = bound_ubos_[stage][ubo_slot];
        read_guest_ubo_bytes(ub.addr + byte_off, &val, 8);
        return val;
    };

    auto stage_shader = [&](uint32_t stage) -> const CompiledShader * {
        switch (stage) {
        case NVN_SHADER_STAGE_VERTEX: return prog.vs;
        case NVN_SHADER_STAGE_FRAGMENT: return prog.fs;
        case NVN_SHADER_STAGE_GEOMETRY: return prog.gs;
        case NVN_SHADER_STAGE_TESS_CONTROL: return prog.tcs;
        case NVN_SHADER_STAGE_TESS_EVALUATION: return prog.tes;
        case NVN_SHADER_STAGE_COMPUTE: return prog.cs;
        default: return nullptr;
        }
    };

    const bool use_prepared = (prepared_tex_layout_ == &layout &&
                               prepared_tex_bindings_.size() >= layout.bindings.size());
    std::array<uint32_t, 16> dyn_offsets{};
    uint32_t dyn_count = 0;
    for (size_t bi = 0; bi < write_count; ++bi) {
        const auto &b = layout.bindings[bi];
        DescUpdateSlot &rw = slots_ptr[bi];
        const uint32_t stage = vk_stage_to_nvn(b.stages);
        const bool is_dyn_ubo = (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
        if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || is_dyn_ubo || b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            const bool is_ubo = (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || is_dyn_ubo);
            if (b.kind == BindingKind::CbufDriver0) {
                // Build NVN driver c[0] segment in staging ring (cached per-stage while SSBO/CS-UBO state is unchanged).
                const bool is_cs = (stage == NVN_SHADER_STAGE_COMPUTE);
                const uint64_t want_gen = ssbo_gen_ ^ (is_cs ? ubo_gen_[NVN_SHADER_STAGE_COMPUTE] : 0ull);
                auto &c0 = active_slot_->cached_c0[stage];
                if (!is_cs && c0.buf && c0.gen == want_gen) {
                    rw.buf = {c0.buf, c0.off, DMSH_DRV_SIZE};
                } else {
                    VkBuffer sb = VK_NULL_HANDLE;
                    VkDeviceSize so = 0;
                    uint8_t *ptr = nullptr;
                    if (allocate_staging(*active_slot_, DMSH_DRV_SIZE, std::max<VkDeviceSize>(min_ubo_align_, 256u), sb, so, ptr)) {
                        std::memset(ptr, 0, DMSH_DRV_SIZE);
                        auto write_ssbo_table = [&](uint32_t st, uint32_t base) {
                            for (uint32_t r = 0; r < DMSH_C0_SSBO_SLOTS; ++r) {
                                const auto &s = bound_ssbos_[st][r];
                                if (!s.addr) continue;
                                const uint32_t off = base + r * DMSH_C0_ROW;
                                if (off + 12 <= DMSH_DRV_SIZE) {
                                    std::memcpy(ptr + off, &s.addr, 8);
                                    const uint32_t sz32 = static_cast<uint32_t>(std::min<uint64_t>(s.size, UINT32_MAX));
                                    std::memcpy(ptr + off + 8, &sz32, 4);
                                }
                            }
                        };
                        write_ssbo_table(NVN_SHADER_STAGE_VERTEX, DMSH_C0_SSBO_VS);
                        write_ssbo_table(NVN_SHADER_STAGE_FRAGMENT, DMSH_C0_SSBO_PS);
                        write_ssbo_table(NVN_SHADER_STAGE_COMPUTE, DMSH_C0_SSBO_CS);
                        write_ssbo_table(NVN_SHADER_STAGE_GEOMETRY, DMSH_C0_SSBO_GS);
                        for (uint32_t r = 0; r < DMSH_C0_CS_UBO_SLOTS; ++r) {
                            const auto &u = bound_ubos_[NVN_SHADER_STAGE_COMPUTE][r];
                            const uint32_t off = DMSH_C0_CS_UBO + r * DMSH_C0_ROW;
                            if (u.addr && off + 12 <= DMSH_DRV_SIZE) {
                                std::memcpy(ptr + off, &u.addr, 8);
                                const uint32_t sz32 = static_cast<uint32_t>(std::min<uint64_t>(u.size, UINT32_MAX));
                                std::memcpy(ptr + off + 8, &sz32, 4);
                            }
                        }
                        const float max_pt = 2047.0f;
                        std::memcpy(ptr + DMSH_C0_POINT_SIZE, &max_pt, 4);
                        ptr[DMSH_C0_SAMPLE_TABLE] = 0x88u;
                        if (is_cs) {
                            ++diag_c0_cs_hits_;
                            std::memcpy(ptr + DMSH_C0_DISPATCH, dispatch_dim_.data(), 12);
                            if (dispatch_ind_buf_) {
                                VkBufferCopy dc{dispatch_ind_off_, so + DMSH_C0_DISPATCH, 12};
                                vkCmdCopyBuffer(cmd, dispatch_ind_buf_, sb, 1, &dc);
                                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                                mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                                mb.dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT;
                                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                                     0, 1, &mb, 0, nullptr, 0, nullptr);
                            }
                        } else {
                            c0 = {sb, so, want_gen};
                        }
                        rw.buf = {sb, so, DMSH_DRV_SIZE};
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, DMSH_DRV_SIZE};
                    }
                }
            } else if (b.kind == BindingKind::CbufDriver1) {
                const auto *sh = stage_shader(stage);
                if (sh && sh->c1_buffer) {
                    rw.buf = {sh->c1_buffer, sh->c1_offset, std::max<VkDeviceSize>(sh->c1_bytes.size(), 256)};
                } else {
                    rw.buf = {dummy_ubo_.buffer, 0, 4096};
                }
            } else if (b.kind == BindingKind::CbufDriver2) {
                // Build NVN driver c[2] handle tables (cached per-stage while handles are unchanged).
                auto &c2 = active_slot_->cached_c2[stage];
                if (c2.buf && c2.gen == handle_gen_[stage]) {
                    rw.buf = {c2.buf, c2.off, DMSH_DRV_SIZE};
                } else {
                    VkBuffer sb = VK_NULL_HANDLE;
                    VkDeviceSize so = 0;
                    uint8_t *ptr = nullptr;
                    if (allocate_staging(*active_slot_, DMSH_DRV_SIZE, std::max<VkDeviceSize>(min_ubo_align_, 256u), sb, so, ptr)) {
                        std::memset(ptr, 0, DMSH_DRV_SIZE);
                        for (uint32_t r = 0; r < DMSH_C2_TEX_SLOTS; ++r) {
                            const uint32_t h = static_cast<uint32_t>(bound_textures_[stage][r]);
                            if (h) std::memcpy(ptr + DMSH_C2_TEX + r * DMSH_C2_ROW, &h, 4);
                        }
                        for (uint32_t r = 0; r < DMSH_C2_IMG_SLOTS; ++r) {
                            const uint32_t h = static_cast<uint32_t>(bound_images_[stage][r]);
                            if (h) std::memcpy(ptr + DMSH_C2_IMG + r * DMSH_C2_ROW, &h, 4);
                        }
                        for (uint32_t r = 0; r < DMSH_C2_SEP_SLOTS; ++r) {
                            const uint32_t th = static_cast<uint32_t>(bound_textures_[stage][DMSH_SEPTEX_SLOT0 + r]);
                            if (th && DMSH_C2_SEPTEX + r * DMSH_C2_ROW + 4 <= DMSH_DRV_SIZE)
                                std::memcpy(ptr + DMSH_C2_SEPTEX + r * DMSH_C2_ROW, &th, 4);
                            const uint32_t sh_w = static_cast<uint32_t>(bound_samplers_[stage][r]);
                            if (sh_w && DMSH_C2_SAMP + r * DMSH_C2_ROW + 4 <= DMSH_DRV_SIZE)
                                std::memcpy(ptr + DMSH_C2_SAMP + r * DMSH_C2_ROW, &sh_w, 4);
                        }
                        c2 = {sb, so, handle_gen_[stage]};
                        rw.buf = {sb, so, DMSH_DRV_SIZE};
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, DMSH_DRV_SIZE};
                    }
                }
            } else if (b.kind == BindingKind::CbufSupport) {
                const float w = vp_custom_ && vp_w_ > 0.0f ? vp_w_ : static_cast<float>(std::max(1u, active_rt_extent_.width));
                const float h = vp_custom_ && vp_h_ > 0.0f ? vp_h_ : static_cast<float>(std::max(1u, active_rt_extent_.height));
                const float size = pipeline_state_.point_size;
                const float point_size = std::isfinite(size) && size > 0.0f
                    ? std::clamp(size, point_size_range_[0], point_size_range_[1]) : 1.0f;
                // The PC shader exporter uses viewport_size.z for the NVN default point size.
                const std::array<float, 4> viewport{w, h, point_size, 0.0f};
                constexpr VkDeviceSize SupportBytes = 2048;
                if (active_slot_->support_buf && active_slot_->support_viewport == viewport) {
                    rw.buf = {active_slot_->support_buf, active_slot_->support_off, SupportBytes};
                } else {
                    VkBuffer sb = VK_NULL_HANDLE;
                    VkDeviceSize so = 0;
                    uint8_t *ptr = nullptr;
                    if (allocate_staging(*active_slot_, SupportBytes, std::max<VkDeviceSize>(min_ubo_align_, 256u), sb, so, ptr)) {
                        std::memcpy(ptr, support_ubo_.mapped, SupportBytes);
                        const float vp_inv[4] = {1.0f / w, 1.0f / h, 0.0f, 0.0f};
                        std::memcpy(ptr + 144, vp_inv, sizeof vp_inv);
                        std::memcpy(ptr + 160, viewport.data(), sizeof viewport);
                        active_slot_->support_buf = sb;
                        active_slot_->support_off = so;
                        active_slot_->support_viewport = viewport;
                        rw.buf = {sb, so, SupportBytes};
                    } else {
                        rw.buf = {support_ubo_.buffer, 0, 65536};
                    }
                }
            } else if (b.kind == BindingKind::CbufSizes) {
                // The shader sees only rounded sizes here. Per-draw UBO address changes
                // must not create new staging offsets and break descriptor-set reuse.
                auto &slot = *active_slot_;
                auto &csz = slot.cached_cbsize[stage];
                constexpr VkDeviceSize SizeBytes = sizeof(FrameSlot::CbufSizes);
                if (!csz.buf || csz.gen != ubo_size_gen_[stage]) {
                    FrameSlot::CbufSizes sizes{};
                    for (uint32_t r = 0; r < DMSH_CBSIZE_SLOTS; ++r) {
                        const auto &u = bound_ubos_[stage][r];
                        if (u.addr && u.size) {
                            const uint64_t rounded = (u.size + 255ull) & ~255ull;
                            sizes[r] = static_cast<uint32_t>(std::min<uint64_t>(rounded, 65536ull));
                        }
                    }
                    auto table = slot.cbsize_tables.find(sizes);
                    if (table == slot.cbsize_tables.end()) {
                        FrameSlot::CachedDrvBuf storage;
                        uint8_t *ptr = nullptr;
                        if (allocate_staging(slot, SizeBytes, min_ubo_align_, storage.buf, storage.off, ptr)) {
                            std::memcpy(ptr, sizes.data(), SizeBytes);
                            table = slot.cbsize_tables.emplace(sizes, storage).first;
                        }
                    }
                    csz = table == slot.cbsize_tables.end() ? FrameSlot::CachedDrvBuf{}
                                                          : table->second;
                    csz.gen = ubo_size_gen_[stage];
                }
                rw.buf = csz.buf ? VkDescriptorBufferInfo{csz.buf, csz.off, SizeBytes}
                                 : VkDescriptorBufferInfo{dummy_ubo_.buffer, 0, SizeBytes};
            } else if (b.kind == BindingKind::CbufSblen) {
                // DMSH_SBLEN_BANK (slot 27): static UBO allocated once at init.
                constexpr VkDeviceSize LenBytes = DMSH_SBLEN_SLOTS * 8u;
                rw.buf = {sblen_ubo_.buffer, 0, LenBytes};
            } else if (b.kind == BindingKind::CbufTbias) {
                rw.buf = {dummy_ubo_.buffer, 0, DMSH_TBIAS_SLOTS * 4u};
            } else if (b.kind == BindingKind::SbufBindlessUbo) {
                const uint64_t addr = read_guest_ubo_u64(stage, b.slot, b.byte_offset);
                pc_nvn_buffer resolved{};
                if (addr) resolve_guest_buffer(addr, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &resolved);
                const VkDeviceSize range = resolved.buffer
                    ? std::min<VkDeviceSize>(resolved.available, max_ssbo_range_) : 0u;
                if (resolved.buffer && range > 0) rw.buf = {resolved.buffer, resolved.offset, range};
                else rw.buf = {dummy_ubo_.buffer, 0, 65536};
            } else {
                const bool use_ubo_table = is_ubo || b.kind == BindingKind::SbufCsUbo;
                auto &table = use_ubo_table ? bound_ubos_[stage] : bound_ssbos_[stage];
                const int32_t idx = (b.kind == BindingKind::CbufGame || b.kind == BindingKind::SbufSlot ||
                                     b.kind == BindingKind::SbufCsUbo)
                    ? b.slot : static_cast<int32_t>(b.binding);
                BufferBinding dummy_slot{};
                auto &slot_binding = (idx >= 0 && idx < static_cast<int32_t>(table.size()))
                    ? table[idx] : dummy_slot;
                const VkDeviceSize max_range = is_ubo ? max_ubo_range_ : max_ssbo_range_;
                const uint64_t range_gen = (is_ubo && slot_binding.addr && slot_binding.size && slot_binding.size <= max_ubo_range_)
                    ? pending_ub_range_gen(slot_binding.addr, slot_binding.size) : 0ull;
                if (range_gen != 0) {
                    // Longshot RX_VK_UB_SNAPSHOT: serve inline-updated UBOs directly from staging ring
                    // using per-page generation keys so updating one small UBO never invalidates other
                    // cached 64 KB UBO snapshots.
                    const uint64_t snap_key = (slot_binding.addr << 16) ^ slot_binding.size;
                    auto &se = ub_snap_cache_[(snap_key * 0x9e3779b97f4a7c15ull) >> 56];
                    const auto flush_gen = linear_pool_flush_gen_.load(std::memory_order_relaxed);
                    if (se.buf && se.key == snap_key && se.epoch == submit_epoch_ &&
                        se.gen == range_gen && se.flush_gen == flush_gen) {
                        rw.buf = {se.buf, se.off, slot_binding.size};
                    } else {
                        const uint64_t u0 = slot_binding.addr;
                        const uint64_t u1 = u0 + slot_binding.size;
                        if (se.key != snap_key || se.bytes.size() != slot_binding.size) {
                            se.key = snap_key;
                            se.bytes.resize(static_cast<size_t>(slot_binding.size));
                            se.ready = false;
                            se.applied_through = 0;
                        }
                        // Assemble the range once per submission (and again after any CPU flush,
                        // which is what can change guest memory behind our back). Later runs only
                        // patch the writes that landed since, instead of re-reading the whole range
                        // and re-walking its pages for every draw that binds it.
                        if (!se.ready || se.epoch != submit_epoch_ || se.flush_gen != flush_gen) {
                            if (!horizon_.virtual_memory.download(horizon_.arena, u0,
                                    std::span<uint8_t>(se.bytes.data(), se.bytes.size())))
                                std::memset(se.bytes.data(), 0, se.bytes.size());
                            se.applied_through = 0;
                            se.ready = true;
                            se.flush_gen = flush_gen;
                        }
                        for (size_t index = se.applied_through; index < pending_ub_updates_.size(); ++index) {
                            const auto &update = pending_ub_updates_[index];
                            const uint64_t lo = std::max(u0, update.addr);
                            const uint64_t hi = std::min(u1, update.addr + update.size);
                            if (lo < hi)
                                std::memcpy(se.bytes.data() + (lo - u0),
                                            pending_ub_data_.data() + update.data_off + (lo - update.addr),
                                            static_cast<size_t>(hi - lo));
                        }
                        se.applied_through = pending_ub_updates_.size();
                        VkBuffer sb = VK_NULL_HANDLE;
                        VkDeviceSize so = 0;
                        uint8_t *ptr = nullptr;
                        if (allocate_staging(*active_slot_, slot_binding.size, std::max<VkDeviceSize>(min_ubo_align_, 256u), sb, so, ptr)) {
                            std::memcpy(ptr, se.bytes.data(), se.bytes.size());
                            se.buf = sb;
                            se.off = so;
                            se.gen = range_gen;
                            se.epoch = submit_epoch_;
                            rw.buf = {sb, so, slot_binding.size};
                        } else {
                            rw.buf = {dummy_ubo_.buffer, 0, std::min<VkDeviceSize>(65536u, max_ubo_range_)};
                        }
                    }
                } else {
                    pc_nvn_buffer resolved{};
                    if (slot_binding.addr && slot_binding.size) {
                        const uint64_t cache_key = desc_resource_epoch_ ^ (horizon_.virtual_memory.generation() << 32) ^
                                                   (non_imported_cpu_pools_.load(std::memory_order_relaxed) ? submit_epoch_ : 0ull);
                        if (slot_binding.cached_buf && slot_binding.cached_epoch == cache_key && use_ubo_table) {
                            resolved = {slot_binding.cached_buf, slot_binding.cached_off, slot_binding.cached_avail};
                        } else {
                            resolve_guest_buffer(slot_binding.addr,
                                                 use_ubo_table
                                                     ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                                                     : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                 &resolved);
                            if (use_ubo_table && resolved.buffer) {
                                slot_binding.cached_buf = resolved.buffer;
                                slot_binding.cached_off = resolved.offset;
                                slot_binding.cached_avail = resolved.available;
                                slot_binding.cached_epoch = cache_key;
                            }
                        }
                    }
                    const VkDeviceSize clamped_range = resolved.buffer
                        ? std::min<VkDeviceSize>(std::min<VkDeviceSize>(slot_binding.size, resolved.available), max_range)
                        : 0u;
                    if (resolved.buffer && clamped_range > 0) {
                        if (is_ubo && (resolved.offset % min_ubo_align_) != 0) {
                            // Align UBO offset to minUniformBufferOffsetAlignment (256 B on NVIDIA) via staging.
                            VkBuffer sb = VK_NULL_HANDLE;
                            VkDeviceSize so = 0;
                            uint8_t *ptr = nullptr;
                            if (allocate_staging(*active_slot_, clamped_range, min_ubo_align_, sb, so, ptr)) {
                                if (!horizon_.virtual_memory.download(
                                        horizon_.arena, slot_binding.addr,
                                        std::span<uint8_t>(ptr, static_cast<size_t>(clamped_range)))) {
                                    std::memset(ptr, 0, static_cast<size_t>(clamped_range));
                                }
                                rw.buf = {sb, so, clamped_range};
                            } else {
                                rw.buf = {dummy_ubo_.buffer, 0, std::min<VkDeviceSize>(65536u, max_ubo_range_)};
                            }
                        } else {
                            rw.buf = {resolved.buffer, resolved.offset, clamped_range};
                        }
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, std::min<VkDeviceSize>(65536u, max_range)};
                    }
                }
            }
            if (is_dyn_ubo) {
                if (rw.buf.offset <= UINT32_MAX && (rw.buf.offset % min_ubo_align_) == 0) {
                    dyn_offsets[dyn_count++] = static_cast<uint32_t>(rw.buf.offset);
                    rw.buf.offset = 0;
                } else {
                    dyn_offsets[dyn_count++] = 0;
                }
            }
            if (!layout.uses_push_descriptor) mix_buf(rw.buf);
        } else {
            VkImageView view = dummy_texture_.view;
            VkImageLayout img_layout = VK_IMAGE_LAYOUT_GENERAL;
            VkSampler samp = VK_NULL_HANDLE;
            uint32_t tex_id = 0;
            uint32_t samp_id = 0;
            CachedTexture *ct = nullptr;
            view_t desc_view{};
            VkImageView cached_default_view = VK_NULL_HANDLE;
            VkImageViewType cached_default_view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
            uint16_t descriptor_swizzle = 0;
            uint8_t desc_stencil = 0;

            if (use_prepared && b.type != VK_DESCRIPTOR_TYPE_SAMPLER) {
                const auto &pb = prepared_tex_bindings_[bi];
                tex_id = pb.tex_id;
                samp_id = pb.samp_id;
                if (pb.valid && pb.ct) {
                    ct = pb.ct;
                    desc_view = pb.view;
                    cached_default_view = pb.default_view;
                    cached_default_view_type = pb.default_view_type;
                    descriptor_swizzle = pb.descriptor_swizzle;
                    desc_stencil = pb.stencil;
                }
            } else {
                uint64_t tex_handle = 0;
                uint64_t samp_handle = 0;
                if (b.kind == BindingKind::TextureBindless) {
                    tex_handle = read_guest_ubo_u32(stage, b.slot, b.byte_offset);
                    if (b.handle_type == 1) {
                        if (b.sampler_cbuf == 2 && b.sampler_offset >= DMSH_C2_SAMP) {
                            const uint32_t sr = (b.sampler_offset - DMSH_C2_SAMP) / DMSH_C2_ROW;
                            if (sr < bound_samplers_[stage].size()) samp_handle = bound_samplers_[stage][sr];
                        } else if (b.sampler_cbuf >= 3) {
                            samp_handle = read_guest_ubo_u32(stage, b.sampler_cbuf - 3, b.sampler_offset);
                        }
                    } else if (b.handle_type == 3) {
                        samp_handle = uint64_t(b.sampler_offset / 4) << 20;
                    } else {
                        samp_handle = tex_handle;
                    }
                } else if (b.kind == BindingKind::ImageSlot) {
                    if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_images_[stage].size()))
                        tex_handle = bound_images_[stage][b.slot];
                } else if (b.kind == BindingKind::ImageBindless) {
                    tex_handle = read_guest_ubo_u32(stage, b.slot, b.byte_offset);
                } else if (b.kind == BindingKind::TextureSeparate) {
                    if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_textures_[stage].size()))
                        tex_handle = bound_textures_[stage][b.slot];
                    if (b.sampler_slot >= 0 && b.sampler_slot < static_cast<int32_t>(bound_samplers_[stage].size()))
                        samp_handle = bound_samplers_[stage][b.sampler_slot];
                } else {
                    if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_textures_[stage].size()))
                        tex_handle = samp_handle = bound_textures_[stage][b.slot];
                }
                tex_id = static_cast<uint32_t>(tex_handle & 0xfffffu);
                samp_id = static_cast<uint32_t>((samp_handle >> 20) & 0xfffu);
                if (b.type != VK_DESCRIPTOR_TYPE_SAMPLER) {
                    if (const auto *te = resolve_tex_pool_entry(tex_id, nullptr, false); te && te->valid && te->ct) {
                        ct = te->ct;
                        desc_view = te->view;
                        cached_default_view = te->default_view;
                        cached_default_view_type = te->default_view_type;
                        descriptor_swizzle = te->descriptor_swizzle;
                        desc_stencil = te->stencil;
                    }
                }
            }

            if (ct) {
                bool replaced_by_snapshot = false;
                if (has_draw_feedback_ && bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS &&
                    b.type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE &&
                    std::ranges::find(draw_feedback_sources_, ct) != draw_feedback_sources_.end()) {
                    ct = &feedback_snapshots_.at(ct).texture;
                    replaced_by_snapshot = true;
                }
                const auto &v = desc_view;
                if (!replaced_by_snapshot && cached_default_view &&
                    (b.view_type == VK_IMAGE_VIEW_TYPE_MAX_ENUM || cached_default_view_type == b.view_type)) {
                    view = cached_default_view;
                } else if (ct->view && !v.set_levels && !v.set_layers && !v.set_format &&
                    !v.set_target && !v.set_swizzle && !v.set_dsmode &&
                    (b.view_type == VK_IMAGE_VIEW_TYPE_MAX_ENUM || ct->view_type == b.view_type) &&
                    descriptor_swizzle == ct->swizzle && desc_stencil == ct->stencil) {
                    view = ct->view;
                } else {
                    SubViewKey svk{};
                    svk.base_level = v.set_levels ? std::min<uint32_t>(v.base_level, ct->levels - 1) : 0u;
                    svk.level_count = (v.set_levels && v.nlevels)
                        ? std::min<uint32_t>(v.nlevels, ct->levels - svk.base_level)
                        : (ct->levels - svk.base_level);
                    svk.view_type = v.set_target ? nvn_target_to_view_type(v.target) : ct->view_type;
                    if (b.view_type != VK_IMAGE_VIEW_TYPE_MAX_ENUM && svk.view_type != b.view_type) {
                        if (b.view_type == VK_IMAGE_VIEW_TYPE_2D && ct->view_type != VK_IMAGE_VIEW_TYPE_1D && ct->view_type != VK_IMAGE_VIEW_TYPE_1D_ARRAY) {
                            svk.view_type = VK_IMAGE_VIEW_TYPE_2D;
                        } else if (b.view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY && ct->view_type != VK_IMAGE_VIEW_TYPE_1D && ct->view_type != VK_IMAGE_VIEW_TYPE_1D_ARRAY) {
                            svk.view_type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
                        } else if (b.view_type == VK_IMAGE_VIEW_TYPE_CUBE && ct->layers >= 6) {
                            svk.view_type = VK_IMAGE_VIEW_TYPE_CUBE;
                        } else if (b.view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && ct->layers >= 6) {
                            svk.view_type = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
                        } else if (b.view_type == VK_IMAGE_VIEW_TYPE_1D && (ct->view_type == VK_IMAGE_VIEW_TYPE_1D || ct->view_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY)) {
                            svk.view_type = VK_IMAGE_VIEW_TYPE_1D;
                        }
                    }
                    const bool is_3d_as_2d = (ct->view_type == VK_IMAGE_VIEW_TYPE_3D &&
                                              (svk.view_type == VK_IMAGE_VIEW_TYPE_2D ||
                                               svk.view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY));
                    if (is_3d_as_2d) svk.level_count = 1u;
                    const uint32_t slice_limit = is_3d_as_2d ? std::max(1u, ct->depth >> svk.base_level) : ct->layers;
                    svk.base_layer = v.set_layers ? std::min<uint32_t>(v.min_layer, slice_limit - 1) : 0u;
                    svk.layer_count = (v.set_layers && v.nlayers)
                        ? std::min<uint32_t>(v.nlayers, slice_limit - svk.base_layer)
                        : (slice_limit - svk.base_layer);
                    if (svk.view_type == VK_IMAGE_VIEW_TYPE_CUBE) {
                        if (svk.layer_count >= 6) svk.layer_count = 6;
                        else svk.view_type = VK_IMAGE_VIEW_TYPE_2D;
                    } else if (svk.view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && svk.layer_count >= 6) {
                        svk.layer_count = (svk.layer_count / 6) * 6;
                    }
                    if (svk.view_type == VK_IMAGE_VIEW_TYPE_2D || svk.view_type == VK_IMAGE_VIEW_TYPE_1D)
                        svk.layer_count = 1;
                    svk.format = ct->vk_format;
                    bool noalpha = (descriptor_swizzle & 0x1000u) != 0;
                    if (v.set_format && v.format != 0) {
                        const auto &vf = nvk::format(v.format);
                        if (vf.kind == FmtKind::Astc) {
                            bool astc_srgb = false;
                            const VkFormat nat = astc_native_vk_format(v.format, astc_srgb);
                            if (supports_astc_ldr_ && nat != VK_FORMAT_UNDEFINED) svk.format = nat;
                            else svk.format = astc_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
                        } else if (vf.vk != VK_FORMAT_UNDEFINED) {
                            svk.format = resolve_depth_format(vf.vk);
                        }
                        noalpha = vf.noalpha;
                    }
                    uint16_t swz = descriptor_swizzle & 0xfffu;
                    if (v.set_swizzle) {
                        swz = static_cast<uint16_t>(
                            (v.swz[0] & 7u) | ((v.swz[1] & 7u) << 3) |
                            ((v.swz[2] & 7u) << 6) | ((v.swz[3] & 7u) << 9));
                    }
                    svk.swizzle = static_cast<uint16_t>(swz | (noalpha ? 0x1000u : 0u));
                    const bool want_stencil = v.set_dsmode
                        ? (v.dsmode == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL)
                        : (desc_stencil != 0);
                    if (want_stencil && (ct->aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
                        svk.aspect = VK_IMAGE_ASPECT_STENCIL_BIT;
                    else if (ct->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
                        svk.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
                    else
                        svk.aspect = ct->aspect;
                    view = get_or_create_subview(*ct, svk);
                }
                if (ct->is_linear) {
                    static int lin_bind_log = 0;
                    if (lin_bind_log++ < 10)
                        std::cerr << "[LIN-BIND] #" << lin_bind_log
                                  << " addr=0x" << std::hex << ct->guest_address
                                  << " tid=" << tex_id << " kind=" << std::dec << int(b.kind)
                                  << " swz=0x" << std::hex << ct->swizzle
                                  << " vswz=" << int(v.set_swizzle)
                                  << "(" << int(v.swz[0]) << "," << int(v.swz[1]) << ","
                                  << int(v.swz[2]) << "," << int(v.swz[3]) << ")"
                                  << " vfmt=" << int(v.set_format) << "/0x" << v.format
                                  << " fs=" << (prog.fs ? prog.fs->key : "none") << std::dec << "\n";
                }
                if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
                    if (!ct->storage_capable) {
                        static int non_storage_warn = 0;
                        if (non_storage_warn++ < 10)
                            std::cerr << "[PC Vulkan] Skipping non-storage VkImage (vk_fmt=" << int(ct->vk_format)
                                      << ", nvn_fmt=0x" << std::hex << ct->nvn_format << std::dec
                                      << ") for STORAGE_IMAGE binding " << b.binding << "\n";
                        view = dummy_texture_.view;
                    }
                    img_layout = VK_IMAGE_LAYOUT_GENERAL;
                } else if (ct->layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) {
                    img_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
                } else if (ct->layout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT) {
                    img_layout = ct->layout;
                } else {
                    img_layout = (ct->layout == VK_IMAGE_LAYOUT_GENERAL)
                        ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                }
            }
            if (b.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b.type == VK_DESCRIPTOR_TYPE_SAMPLER) {
                const auto *se = resolve_samp_pool_entry(samp_id);
                if (se) {
                    if (se->is_compare && ct && (ct->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))
                        ct->shadow_map_frame = stats_.presents;
                    const bool allow_3d = ct && !ct->used_as_rt && !ct->is_linear &&
                                          ct->levels > 2 && ct->width >= 128 && ct->height >= 128 &&
                                          ct->view_type == VK_IMAGE_VIEW_TYPE_2D;
                    samp = allow_3d ? se->sampler_3d : se->sampler;
                } else {
                    samp = sampler_cache_.default_sampler();
                }
            }
            if (!ct && b.type != VK_DESCRIPTOR_TYPE_SAMPLER) ++stats_.tex_misses;
            if (!ct && tex_miss_log_ && b.type != VK_DESCRIPTOR_TYPE_SAMPLER) {
                const uint64_t slot_key = (bound_tex_pool_ * 0x9e3779b97f4a7c15ull) ^
                                          (uint64_t(tex_id) << 20) ^ uint64_t(b.binding);
                if (tex_miss_logged_.insert(slot_key).second) {
                    std::cerr << "[TEXMISS] pool=0x" << std::hex << bound_tex_pool_
                              << " id=0x" << tex_id << std::dec
                              << " binding=" << b.binding << " kind=" << int(b.kind)
                              << " type=" << int(b.type)
                              << " tex=" << (prog.vs ? prog.vs->key : "-")
                              << '/' << (prog.fs ? prog.fs->key : "-") << '\n';
                }
            }
            rw.img = {samp, view, img_layout};
            mix_img(rw.img);
        }
    }

    if (layout.uses_push_descriptor && pfn_cmd_push_descriptor_set_) {
        VkWriteDescriptorSet stack_vk[kStackWrites];
        std::vector<VkWriteDescriptorSet> heap_vk;
        VkWriteDescriptorSet *vk_ptr = stack_vk;
        if (write_count > kStackWrites) {
            heap_vk.resize(write_count);
            vk_ptr = heap_vk.data();
        }
        for (size_t wi = 0; wi < write_count; ++wi) {
            const auto &b = layout.bindings[wi];
            auto &w = vk_ptr[wi];
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = b.binding;
            w.descriptorCount = 1;
            w.descriptorType = b.type;
            if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                w.pBufferInfo = &slots_ptr[wi].buf;
            else
                w.pImageInfo = &slots_ptr[wi].img;
        }
        pfn_cmd_push_descriptor_set_(cmd, bind_point, bind_pipe_layout, 0,
                                     static_cast<uint32_t>(write_count), vk_ptr);
        ++stats_.descriptor_sets_written;
        return nullptr;
    }

    VkDescriptorSet dset = desc_cache_find(*active_slot_, sig_lo, sig_hi);
    if (dset != VK_NULL_HANDLE) {
        ++stats_.descriptor_cache_hits;
    } else {
        if (!allocate_descriptor_set_batched(*active_slot_, layout.set_layout, dset))
            return "Frame descriptor pool exhausted";
        if (layout.update_template != VK_NULL_HANDLE) {
            vkUpdateDescriptorSetWithTemplate(device_, dset, layout.update_template, slots_ptr);
        } else {
            VkWriteDescriptorSet stack_vk[kStackWrites];
            std::vector<VkWriteDescriptorSet> heap_vk;
            VkWriteDescriptorSet *vk_ptr = stack_vk;
            if (write_count > kStackWrites) {
                heap_vk.resize(write_count);
                vk_ptr = heap_vk.data();
            }
            for (size_t wi = 0; wi < write_count; ++wi) {
                const auto &b = layout.bindings[wi];
                auto &w = vk_ptr[wi];
                w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w.dstSet = dset;
                w.dstBinding = b.binding;
                w.descriptorCount = 1;
                w.descriptorType = b.type;
                if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                    b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                    b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                    w.pBufferInfo = &slots_ptr[wi].buf;
                else
                    w.pImageInfo = &slots_ptr[wi].img;
            }
            vkUpdateDescriptorSets(device_, static_cast<uint32_t>(write_count), vk_ptr, 0, nullptr);
        }
        desc_cache_insert(*active_slot_, sig_lo, sig_hi, dset);
        ++stats_.descriptor_sets_written;
    }
    const uint32_t *dyn_ptr = dyn_count ? dyn_offsets.data() : nullptr;
    if (bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        const bool same_dyn = (dyn_count == last_bound_dyn_count_) &&
            (!dyn_count || std::memcmp(dyn_ptr, last_bound_dyn_offsets_.data(), dyn_count * sizeof(uint32_t)) == 0);
        if (dset != last_bound_gfx_dset_ || bind_pipe_layout != last_bound_gfx_layout_ || !same_dyn) {
            vkCmdBindDescriptorSets(cmd, bind_point, bind_pipe_layout, 0, 1, &dset, dyn_count, dyn_ptr);
            last_bound_gfx_dset_ = dset;
            last_bound_gfx_layout_ = bind_pipe_layout;
            last_bound_dyn_count_ = dyn_count;
            if (dyn_count)
                std::memcpy(last_bound_dyn_offsets_.data(), dyn_ptr, dyn_count * sizeof(uint32_t));
        }
    } else {
        vkCmdBindDescriptorSets(cmd, bind_point, bind_pipe_layout, 0, 1, &dset, dyn_count, dyn_ptr);
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_bind_program(VkCommandBuffer, const void *program, int32_t stages) {
    const uint64_t id = reinterpret_cast<uintptr_t>(program);
    if (stages & NVN_SHADER_STAGE_COMPUTE_BIT) bound_cs_program_ = id;
    if (stages & ~NVN_SHADER_STAGE_COMPUTE_BIT) {
        if (id != bound_gfx_program_ || !bound_gfx_prog_) {
            bound_gfx_program_ = id;
            const auto it = programs_.find(id);
            bound_gfx_prog_ = (it != programs_.end()) ? &it->second : nullptr;
        }
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_prepare_draw(VkCommandBuffer cmd, uint32_t primitive,
                                             const pc_nvn_pipeline_state *ps) {
    // DM_PC_NO_MIP_RT=1 drops draws into a mip level, to place a fault that follows rendering into
    // a mip chain on the level renders or somewhere else.
    RecPhase rec_front(rec_prof_sample_, &rec_prof_front_ms_);
    static const bool no_mip_rt = std::getenv("DM_PC_NO_MIP_RT") != nullptr;
    if (no_mip_rt && active_rt_level_) { ++stats_.skip_env; return PC_NVN_SKIP_DRAW; }
    // DM_PC_SKIP_PROGRAM=<hex key> drops the draws of one translated program, to place a fault on
    // the program that triggers it.
    static const std::string skip_program = [] {
        const char *env = std::getenv("DM_PC_SKIP_PROGRAM");
        return env && *env ? std::string(env) : std::string();
    }();
    if (!skip_program.empty() && bound_gfx_prog_) {
        const auto *vs = bound_gfx_prog_->vs;
        const auto *fs = bound_gfx_prog_->fs;
        if ((vs && vs->key == skip_program) || (fs && fs->key == skip_program)) {
            ++stats_.skip_env;
            return PC_NVN_SKIP_DRAW;
        }
    }
    if (!bound_gfx_prog_ && bound_gfx_program_) {
        const auto it = programs_.find(bound_gfx_program_);
        if (it != programs_.end()) bound_gfx_prog_ = &it->second;
    }
    if (!bound_gfx_prog_ || !bound_gfx_prog_->vs || !bound_gfx_prog_->gfx_layout) {
        if (skip_missing_shaders_) {
            if (missing_programs_.insert(bound_gfx_program_).second)
                std::cerr << "[RED] Skipping draws for NVN program " << bound_gfx_program_
                          << " without translated SPIR-V\n";
            ++stats_.skip_program;
            return PC_NVN_SKIP_DRAW;
        }
        return "Unregistered or missing SPIR-V graphics program";
    }
    // The game declared a stage whose SPIR-V is missing, so the program cannot produce what it was
    // written to produce. Drawing it with the remaining stages writes whatever an absent stage
    // leaves behind (a fragment stage that never ran stores nothing, and a driver may keep the
    // attachment's old bytes or the cleared value), which shows up as black or stale surfaces.
    // A missing fragment stage only matters when the draw writes a colour attachment: a depth-only
    // pass needs none, and NVN programs may declare VS alone for exactly that.
    // NVNshaderStage: vertex 0, fragment 1, geometry 2, tess control 3, tess evaluation 4.
    constexpr uint32_t kVsTesTcsGsBits = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4);
    constexpr uint32_t kFsBit = 1u << 1;
    const uint32_t missing = bound_gfx_prog_->missing_stages;
    if (missing != 0 &&
        ((missing & kVsTesTcsGsBits) != 0 || ((missing & kFsBit) != 0 && active_color_count_ > 0))) {
        if (skip_missing_shaders_) {
            static thread_local std::unordered_set<uint64_t> logged_incomplete;
            if (logged_incomplete.insert(bound_gfx_program_).second)
                std::cerr << "[RED] Skipping draws for NVN program " << bound_gfx_program_
                          << ": a declared stage has no translated SPIR-V\n";
            ++stats_.skip_program;
            return PC_NVN_SKIP_DRAW;
        }
        return "NVN program declares a shader stage without translated SPIR-V";
    }
    auto &prog = *bound_gfx_prog_;
    if (!active_color_count_ && !active_depth_) return "No active NVN render target";

    // shadows=0: skip depth-only draws into shadow maps and clear each shadow map once per frame
    // to 1.0 (far = fully lit) so lighting shaders never read stale or all-zero shadow depth.
    if (!config_.shadows && active_color_count_ == 0 && active_depth_ &&
        active_depth_->shadow_map_frame != UINT64_MAX &&
        stats_.presents >= active_depth_->shadow_map_frame &&
        (stats_.presents - active_depth_->shadow_map_frame) <= 60ull) {
        if (active_depth_->shadow_cleared_frame != stats_.presents) {
            active_depth_->shadow_cleared_frame = stats_.presents;
            end_render_pass(cmd);
            transition_image(cmd, *active_depth_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkClearDepthStencilValue far_depth{1.0f, 0};
            VkImageSubresourceRange rng{active_depth_->aspect, 0, active_depth_->levels, 0, active_depth_->layers};
            vkCmdClearDepthStencilImage(cmd, active_depth_->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        &far_depth, 1, &rng);
        }
        ++stats_.skip_shadow;
        return PC_NVN_SKIP_DRAW;
    }

    const float cur_vp_w = vp_custom_ && vp_w_ > 0.0f ? vp_w_ : static_cast<float>(std::max(1u, active_rt_extent_.width));
    const float cur_vp_h = vp_custom_ && vp_h_ > 0.0f ? vp_h_ : static_cast<float>(std::max(1u, active_rt_extent_.height));
    const float cur_pt_raw = ps->point_size;
    const float cur_pt = std::isfinite(cur_pt_raw) && cur_pt_raw > 0.0f
        ? std::clamp(cur_pt_raw, point_size_range_[0], point_size_range_[1]) : 1.0f;
    const std::array<float, 4> cur_vp{cur_vp_w, cur_vp_h, cur_pt, 0.0f};
    // Both syncs early-return on an unchanged generation, and each pool address keeps its own
    // resolution table, so a new pool costs one table lookup rather than every texture rebinding.
    sync_tex_pool_cache();
    sync_samp_pool_cache();
    // Recheck depth/stencil writes even when descriptors match. A draw without
    // a depth texture can inherit the preceding read-only pass, and consecutive
    // non-depth-writing draws inside a read-only depth pass can reuse descriptors.
    const auto &cur_ds = ps->depth_stencil;
    const bool cur_depth_writes = (cur_ds.dt && cur_ds.dw) || (cur_ds.st &&
        ((ps->stencil_write_mask[0] && (cur_ds.fail_f != NVN_STENCIL_OP_KEEP ||
             cur_ds.zfail_f != NVN_STENCIL_OP_KEEP || cur_ds.zpass_f != NVN_STENCIL_OP_KEEP)) ||
         (ps->stencil_write_mask[1] && (cur_ds.fail_b != NVN_STENCIL_OP_KEEP ||
             cur_ds.zfail_b != NVN_STENCIL_OP_KEEP || cur_ds.zpass_b != NVN_STENCIL_OP_KEEP))));
    const uint32_t live_integer_targets = active_integer_targets_;
    const uint32_t alpha_func = ps->color.alpha_func;
    const bool alpha_test_active = prog.fs &&
        alpha_func >= NVN_ALPHA_FUNC_NEVER && alpha_func <= NVN_ALPHA_FUNC_GEQUAL &&
        (live_integer_targets & 3u) == 0u;
    const VkPipelineLayout active_pipe_layout = alpha_test_active
        ? shader_lib_.alpha_test_layout_for(*prog.gfx_layout)
        : prog.gfx_layout->pipeline_layout;
    const bool depth_ro_ok = !active_depth_read_only_ || !cur_depth_writes;
    const bool base_desc_match =
        in_render_pass_ && depth_ro_ok && !last_prep_has_rt_alias_ && !has_draw_feedback_ &&
        last_desc_layout_ == prog.gfx_layout &&
        last_desc_vs_ == prog.vs && last_desc_fs_ == prog.fs &&
        !prog.gs && !prog.tcs && !prog.tes &&
        last_bound_gfx_layout_ == active_pipe_layout &&
        last_bound_gfx_dset_ != VK_NULL_HANDLE &&
        last_desc_ubo_gen_ == ubo_gen_ &&
        last_desc_ssbo_gen_ == ssbo_gen_ &&
        last_desc_handle_gen_ == handle_gen_ &&
        last_desc_tex_pool_ == bound_tex_pool_ &&
        last_desc_samp_pool_ == bound_samp_pool_ &&
        last_desc_tex_epoch_ == tex_cache_epoch_ &&
        last_desc_samp_epoch_ == samp_cache_epoch_ &&
        last_desc_rt_gen_ == active_rt_gen_ &&
        last_desc_vp_ == cur_vp;
    bool skip_desc_prep = false;
    if (base_desc_match) {
        if (last_desc_ub_gen_ == ub_shadow_gen_) {
            skip_desc_prep = true;
        } else {
            const uint64_t cur_rg = layout_ub_range_gen(*prog.gfx_layout);
            if (cur_rg == last_desc_ub_range_gen_) {
                skip_desc_prep = true;
                last_desc_ub_gen_ = ub_shadow_gen_;
            }
        }
    }

    const bool skip_tex_prep = skip_desc_prep ||
        (in_render_pass_ && !last_prep_has_rt_alias_ && !has_draw_feedback_ &&
         depth_ro_ok && !prog.gfx_layout->has_bindless_ubo_refs &&
         prepared_tex_layout_ == prog.gfx_layout &&
         last_desc_layout_ == prog.gfx_layout &&
         last_desc_handle_gen_ == handle_gen_ &&
         last_desc_tex_pool_ == bound_tex_pool_ &&
         last_desc_samp_pool_ == bound_samp_pool_ &&
         last_desc_tex_epoch_ == tex_cache_epoch_ &&
         last_desc_samp_epoch_ == samp_cache_epoch_ &&
         last_desc_rt_gen_ == active_rt_gen_);
    rec_front.stop();
    if (!skip_tex_prep) {
        RecPhase ph(rec_prof_sample_, &rec_prof_tex_ms_);
        prepare_textures_for_layout(cmd, *prog.gfx_layout, ps, prog.fs ? prog.fs->frag_out_map : 0u);
    }

    const nvk::CompiledShader *prev_stage = prog.gs ? prog.gs : (prog.tes ? prog.tes : prog.vs);
    const VkShaderModule fs_mod = !prog.fs ? VK_NULL_HANDLE
        : (!alpha_test_active && live_integer_targets == 0 && prog.default_fs_module
               ? prog.default_fs_module
               : shader_lib_.fragment_module(*prog.fs, live_integer_targets, prev_stage, alpha_test_active));
    VkPipelineCreateFlags live_fb_flags = 0;
    if (active_color_feedback_mask_) live_fb_flags |= VK_PIPELINE_CREATE_COLOR_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
    if (active_depth_feedback_) live_fb_flags |= VK_PIPELINE_CREATE_DEPTH_STENCIL_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
    const auto live_topo_info = nvk::topology(primitive);
    const VkPrimitiveTopology live_vk_topo = live_topo_info.supported ? live_topo_info.topo : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    uint32_t key_prim = primitive;
    if (dyn_caps_.eds1) {
        if (primitive == NVN_DRAW_PRIMITIVE_PATCHES) {
            key_prim = NVN_DRAW_PRIMITIVE_PATCHES;
        } else if (dyn_caps_.eds1_topo_unrestricted) {
            key_prim = NVN_DRAW_PRIMITIVE_TRIANGLES;
        } else {
            switch (live_vk_topo) {
            case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: key_prim = NVN_DRAW_PRIMITIVE_POINTS; break;
            case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
            case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
            case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
            case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: key_prim = NVN_DRAW_PRIMITIVE_LINES; break;
            default: key_prim = NVN_DRAW_PRIMITIVE_TRIANGLES; break;
            }
        }
    }
    const uint32_t live_depth_minus_one =
        (horizon_.nvn_depth_mode.load(std::memory_order_relaxed) == NVN_DEPTH_MODE_NEAR_IS_MINUS_W) ? 1u : 0u;
    const uint32_t key_dm1 = dyn_caps_.eds3_depth_clip_neg_one ? 0u : live_depth_minus_one;
    const uint32_t key_patch = primitive == NVN_DRAW_PRIMITIVE_PATCHES ? static_cast<uint32_t>(ps->patch_size) : 0u;
    const uint32_t live_frag_out_map = prog.fs ? prog.fs->frag_out_map : 0u;
    const uint32_t live_has_depth = active_depth_ ? 1u : 0u;
    uint32_t live_channels_mask = 0;
    if (linear_color_mask_) {
        for (uint32_t i = 0; i < active_color_count_; ++i)
            live_channels_mask |= ps->channels.mask & (0xfu << (4 * i));
    }

    VkPipeline pipe = VK_NULL_HANDLE;
    if (all_eds_dynamic_ && prog.fast_pipe.pipe != VK_NULL_HANDLE &&
        prog.fast_pipe.fs_mod == fs_mod &&
        prog.fast_pipe.pipe_layout == active_pipe_layout &&
        prog.fast_pipe.rp_hash == active_pipeline_pass_hash_ &&
        prog.fast_pipe.fb_flags == live_fb_flags &&
        prog.fast_pipe.prim == key_prim &&
        prog.fast_pipe.int_targets == live_integer_targets &&
        prog.fast_pipe.dm1 == key_dm1 &&
        prog.fast_pipe.patch == key_patch) {
        pipe = prog.fast_pipe.pipe;
    }

    uint32_t offset_mode = supports_fill_non_solid_ ? ps->polygon.mode : NVN_POLYGON_MODE_FILL;
    switch (primitive) {
    case NVN_DRAW_PRIMITIVE_POINTS: offset_mode = NVN_POLYGON_MODE_POINT; break;
    case NVN_DRAW_PRIMITIVE_LINES:
    case NVN_DRAW_PRIMITIVE_LINE_LOOP:
    case NVN_DRAW_PRIMITIVE_LINE_STRIP:
    case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY:
    case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: offset_mode = NVN_POLYGON_MODE_LINE; break;
    }
    const bool live_offset_en = (ps->polygon.offset_en & (1u << offset_mode)) != 0;

    PipelineKey &key = pipe_key_scratch_;
    if (!pipe) {
    const size_t key_bytes = all_eds_dynamic_ ? offsetof(PipelineKey, blend)
        : (dyn_caps_.vertex_input_dynamic ? offsetof(PipelineKey, vertex) : sizeof key);
    std::memset(&key, 0, key_bytes);
    key.integer_targets = live_integer_targets;
    key.shader_modules = {prog.vs->module, prog.tcs ? prog.tcs->module : VK_NULL_HANDLE,
                          prog.tes ? prog.tes->module : VK_NULL_HANDLE, prog.gs ? prog.gs->module : VK_NULL_HANDLE,
                          fs_mod};
    key.layout = active_pipe_layout;
    key.render_pass_hash = active_pipeline_pass_hash_;
    key.feedback_flags = live_fb_flags;
    key.primitive = key_prim;
    key.color_attachments = active_color_count_;
    key.has_depth = live_has_depth;
    key.rp_samples = active_rt_samples_ ? active_rt_samples_ : 1u;
    key.y_flip = dyn_caps_.eds1 ? 0u : (current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT ? 1u : 0u);
    key.depth_minus_one = key_dm1;
    key.prim_restart = dyn_caps_.eds2 ? 0u : ps->prim_restart_enable;
    key.depth_clamp = dyn_caps_.eds3_depth_clamp ? 0u : ps->depth_clamp_enable;
    key.rasterizer_discard = dyn_caps_.eds2 ? 0u : ps->rasterizer_discard;
    key.patch_size = key_patch;
    key.frag_out_map = dyn_caps_.eds3_color_write_mask ? 0u : live_frag_out_map;
    if (!all_eds_dynamic_) {
        if (!dyn_caps_.vertex_input_dynamic) {
            uint32_t streams = 0;
            uint32_t loc_mask = prog.vs->vertex_locations;
            while (loc_mask) {
                const uint32_t i = static_cast<uint32_t>(std::countr_zero(loc_mask));
                loc_mask &= loc_mask - 1u;
                const auto &attr = ps->vertex.attributes[i];
                if (!attr.format) continue;
                key.vertex.attributes[i] = attr;
                if (attr.stream < PC_NVN_STREAMS) streams |= 1u << attr.stream;
            }
            while (streams) {
                const uint32_t i = static_cast<uint32_t>(std::countr_zero(streams));
                streams &= streams - 1u;
                key.vertex.streams[i] = ps->vertex.streams[i];
            }
        }
        if (dyn_caps_.eds2_logic_op && dyn_caps_.eds3_logic_op_enable)
            key.color.logic_op = NVN_LOGIC_OP_COPY;
        else if (dyn_caps_.eds2_logic_op)
            key.color.logic_op = (ps->color.logic_op != NVN_LOGIC_OP_COPY) ? NVN_LOGIC_OP_AND : NVN_LOGIC_OP_COPY;
        else
            key.color.logic_op = ps->color.logic_op;
        for (uint32_t i = 0; i < active_color_count_; ++i) {
            const uint32_t channels = 0xfu << (4 * i);
            if (!dyn_caps_.eds3_color_write_mask)
                key.channels.mask |= ps->channels.mask & channels;
            if ((ps->color.blend_en & (1u << i)) && !(live_integer_targets & (3u << (2 * i)))) {
                if (!dyn_caps_.eds3_color_blend_enable) key.color.blend_en |= 1u << i;
                if (!dyn_caps_.eds3_color_blend_equation) {
                    key.blend[i].src_rgb = ps->blend[i].src_rgb;
                    key.blend[i].dst_rgb = ps->blend[i].dst_rgb;
                    key.blend[i].eq_rgb = ps->blend[i].eq_rgb;
                    key.blend[i].src_a = ps->blend[i].src_a;
                    key.blend[i].dst_a = ps->blend[i].dst_a;
                    key.blend[i].eq_a = ps->blend[i].eq_a;
                }
            }
        }
        key.multisample.a2c = dyn_caps_.eds3_alpha_to_coverage ? 0u : ps->multisample.a2c;
        // Copy only defined bitfields (never whole-struct assignment) so uninitialized
        // upper padding bits in poly_st / ds_st cannot pollute memcmp-based PipelineKey.
        key.polygon.offset_en = dyn_caps_.eds2 ? 0u : (live_offset_en ? 1u : 0u);
        if (!dyn_caps_.eds1) {
            key.polygon.cull = ps->polygon.cull;
            key.polygon.front = ps->polygon.front;
        }
        if (!dyn_caps_.eds3_polygon_mode) key.polygon.mode = ps->polygon.mode;
        if (key.has_depth && !dyn_caps_.eds1) {
            key.depth_stencil.dt = ps->depth_stencil.dt;
            key.depth_stencil.dw = active_depth_read_only_ ? 0u : ps->depth_stencil.dw;
            if (key.depth_stencil.dt) key.depth_stencil.df = ps->depth_stencil.df;
            key.depth_stencil.st = ps->depth_stencil.st;
            if (key.depth_stencil.st) {
                key.depth_stencil.sf_f = ps->depth_stencil.sf_f;
                key.depth_stencil.sf_b = ps->depth_stencil.sf_b;
                key.depth_stencil.fail_f = ps->depth_stencil.fail_f;
                key.depth_stencil.zfail_f = ps->depth_stencil.zfail_f;
                key.depth_stencil.zpass_f = ps->depth_stencil.zpass_f;
                key.depth_stencil.fail_b = ps->depth_stencil.fail_b;
                key.depth_stencil.zfail_b = ps->depth_stencil.zfail_b;
                key.depth_stencil.zpass_b = ps->depth_stencil.zpass_b;
            }
        }
    }

    // Per-frame scene, post-process, and shadow-map draws compile non-blockingly on background threads
    // so first-time shader misses never freeze gameplay (especially on AMD/Polaris where a cold compile
    // can take 100-160 ms). Cubemaps/layered bakes, storage writes, linear targets, tiny <=256 LUT/env
    // targets, and initial boot frames still wait synchronously so one-shot bakes are never lost.
    const bool single_layer_2d = active_rt_layers_ == 1 && (
        (active_color_count_ > 0 && active_color_[0] && active_color_[0]->layers == 1 && active_color_[0]->depth == 1) ||
        (active_color_count_ == 0 && active_depth_ && active_depth_->layers == 1 && active_depth_->depth == 1));
    const bool skippable_extent =
        (active_rt_extent_.width > active_rt_extent_.height &&
         active_rt_extent_.width >= 320 && active_rt_extent_.height >= 180) ||
        (active_color_count_ == 0 && active_depth_ &&
         active_rt_extent_.width >= 512 && active_rt_extent_.height >= 512);
    const bool can_skip_async = config_.async_pipelines && !config_.prewarm_frames && async_skip_draws_ &&
        !prog.writes_storage && !ps->rasterizer_discard &&
        linear_color_mask_ == 0 && stats_.presents >= 2 &&
        single_layer_2d && skippable_extent;

    PipelineResult result;
    bool cache_ready = false;
    // Dynamic vertex input (and all EDS1/2/3 state when all_eds_dynamic_) is recorded separately.
    // Its static key suffix is always empty for this device, so skip it on cache hits.
    const auto matches_key = [&key, key_bytes](const PipelineKey &cached) {
        return std::memcmp(&cached, &key, key_bytes) == 0;
    };
    if (last_graphics_pipeline_ && matches_key(last_graphics_pipeline_->first)) {
        pipe = last_graphics_pipeline_->second;
    } else {
        const size_t kh = PipelineKeyHash::hash_bytes(key, key_bytes);
        auto &hc = pipe_hot_cache_[kh & 63u];
        if (hc.entry && hc.hash == kh && matches_key(hc.entry->first)) {
            pipe = hc.entry->second;
            last_graphics_pipeline_ = hc.entry;
        } else if (const auto pit = graphics_pipelines_.find(key); pit != graphics_pipelines_.end()) {
            pipe = pit->second;
            last_graphics_pipeline_ = &*pit;
            hc = {kh, last_graphics_pipeline_};
        }
    }
    if (!pipe) {
    RecPhase rec_pipe_phase(rec_prof_sample_, &rec_prof_pipe_ms_);
    if (const auto pend = pending_pipelines_.find(key); pend != pending_pipelines_.end()) {
        if (pend->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            result = pend->second.get();
            pending_pipelines_.erase(pend);
            if (result.error) return result.error;
            pipe = result.pipeline;
            last_graphics_pipeline_ = &*graphics_pipelines_.emplace(key, pipe).first;
            record_pipeline_creation(result.elapsed, result.feedback);
        } else if (can_skip_async) {
            ++stats_.skip_async;
            return PC_NVN_SKIP_DRAW;
        }
    } else {
        std::array<VkPipelineShaderStageCreateInfo, 5> stages{};
        uint32_t count = 0;
#ifdef VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME
        static constexpr VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT kSubgroup32{
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT, nullptr, 32};
#endif
        auto add = [&](VkShaderModule module, VkShaderStageFlagBits stage) {
            if (!module) return;
            auto &s = stages[count++];
            s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            s.stage = stage;
            s.module = module;
            s.pName = "main";
#ifdef VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME
            if (subgroup32_stages_ & stage) s.pNext = &kSubgroup32;
#endif
        };
        add(key.shader_modules[0], VK_SHADER_STAGE_VERTEX_BIT);
        add(key.shader_modules[1], VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);
        add(key.shader_modules[2], VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT);
        add(key.shader_modules[3], VK_SHADER_STAGE_GEOMETRY_BIT);
        add(key.shader_modules[4], VK_SHADER_STAGE_FRAGMENT_BIT);
        const VkRenderPass pass = get_or_create_render_pass(active_pipeline_pass_);
        auto compile = [this, pass, stages, count, key](VkPipelineCreateFlags flags, GraphicsPipelineLibraries *libraries) {
            PipelineResult result;
            std::unique_lock driver_lock(pipeline_driver_mutex_, std::defer_lock);
            if (!enter_pipeline_driver(driver_lock, flags)) return result;
            const auto start = std::chrono::steady_clock::now();
            result.error = create_graphics_pipeline(
                gpu_, device_, shader_lib_.pipeline_cache(), pass, key.layout, stages.data(), count, key,
                max_vertex_divisor_, supports_logic_op_, supports_depth_clamp_,
                supports_fill_non_solid_, supports_depth_clip_control_, dyn_caps_, &result.pipeline,
                supports_pipeline_feedback_ ? &result.feedback : nullptr, flags, libraries);
            result.elapsed = std::chrono::steady_clock::now() - start;
            // A refused creation is where a device that died earlier first shows itself, so ask the
            // driver what went wrong while the engine still has the last draw and targets.
            if (result.error && !device_lost_) log_device_fault("create graphics pipeline");
            return result;
        };
        auto *libraries = supports_graphics_libraries_ && prog.fs && !key.rasterizer_discard && !key.feedback_flags
            ? &graphics_libraries_ : nullptr;
        auto compile_new = [compile, libraries] {
            if (libraries) {
                auto linked = compile(0, libraries);
                if (!linked.error) return linked;
            }
            return compile(0, nullptr);
        };
        if (supports_pipeline_cache_control_ && (config_.async_pipelines || libraries)) {
            constexpr auto cache_only = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
            result = compile(cache_only, nullptr);
            if (result.error) return result.error;
            if (!result.pipeline && libraries) {
                auto linked = compile(cache_only, libraries);
                if (!linked.error) result = linked;
            }
            if (result.pipeline) {
                cache_ready = true;
                if (config_.async_pipelines) ++stats_.async_cache_ready;
            } else if (config_.async_pipelines) {
                // Prioritize UI/font/2D overlay pipelines ahead of heavy 3D PBR shaders so text
                // and menus never vanish waiting at the back of the async compile queue.
                const bool high_priority_ui = prog.screen_ui ||
                    (active_color_count_ == 1 && !ps->depth_stencil.dt && !ps->depth_stencil.dw &&
                     prog.fs && prog.fs->spirv_words <= 1500u);
                std::packaged_task<PipelineResult()> job(compile_new);
                auto future = job.get_future();
                if (enqueue_pipeline_work(std::packaged_task<void()>(std::move(job)), high_priority_ui)) {
                    pending_pipelines_.emplace(key, std::move(future));
                    ++stats_.async_pipeline_jobs;
                    if (can_skip_async) {
                        ++stats_.skip_async;
                        return PC_NVN_SKIP_DRAW;
                    }
                } else {
                    result = compile_new();
                }
            } else {
                result = compile_new();
            }
        } else {
            result = compile_new();
        }
        if (result.error) return result.error;
        if (result.pipeline) {
            pipe = result.pipeline;
            last_graphics_pipeline_ = &*graphics_pipelines_.emplace(key, pipe).first;
            record_pipeline_creation(result.elapsed, result.feedback, cache_ready);
        }
    }
    }
    }

    // A cache miss can compile during texture uploads and descriptor setup.
    // Wait at the draw if needed so later passes always see its results.
    {
        RecPhase ph_pass(rec_prof_sample_, &rec_prof_pass_begin_ms_);
        if (const char *err = ensure_render_pass(cmd)) return err;
    }
    if (!skip_desc_prep) {
        RecPhase ph(rec_prof_sample_, &rec_prof_desc_ms_);
        if (const char *err = bind_descriptors_for_layout(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, *prog.gfx_layout, prog, active_pipe_layout))
            return err;
        if (!last_prep_has_rt_alias_ && !has_draw_feedback_ && !prog.gs && !prog.tcs && !prog.tes &&
            !prog.gfx_layout->uses_push_descriptor) {
            last_desc_layout_ = prog.gfx_layout;
            last_desc_vs_ = prog.vs;
            last_desc_fs_ = prog.fs;
            last_desc_ubo_gen_ = ubo_gen_;
            last_desc_ssbo_gen_ = ssbo_gen_;
            last_desc_handle_gen_ = handle_gen_;
            last_desc_ub_gen_ = ub_shadow_gen_;
            last_desc_ub_range_gen_ = layout_ub_range_gen(*prog.gfx_layout);
            last_desc_tex_pool_ = bound_tex_pool_;
            last_desc_samp_pool_ = bound_samp_pool_;
            last_desc_tex_epoch_ = tex_cache_epoch_;
            last_desc_samp_epoch_ = samp_cache_epoch_;
            last_desc_rt_gen_ = active_rt_gen_;
            last_desc_vp_ = cur_vp;
        } else {
            last_desc_layout_ = nullptr;
        }
    }
    if (!pipe) {
        const auto pending = pending_pipelines_.find(key);
        if (pending == pending_pipelines_.end()) return "Vulkan graphics pipeline was not created";
        // A background compile can take seconds on a large shader (a pathological one takes far
        // longer with a spilled register allocation). Blocking the frame for it freezes the whole
        // game and lets the guest run away, so the draw waits only a short while and is skipped for
        // the frames still waiting: the pipeline keeps compiling and the draw returns when it lands.
        // Only the first draw to find it still compiling waits: every later draw on the same
        // pipeline would wait as long again and then be skipped anyway, N times a frame.
        const bool known_slow = slow_pipelines_.contains(key);
        const auto wait_ms = std::chrono::milliseconds(known_slow ? 0 : async_pipeline_wait_ms_);
        if (pending->second.wait_for(wait_ms) != std::future_status::ready) {
            if (slow_pipelines_.insert(key).second)
                std::cerr << "[PC Vulkan] draw skipped: pipeline still compiling after "
                          << async_pipeline_wait_ms_ << " ms ("
                          << (prog.vs ? prog.vs->key : "-") << '/' << (prog.fs ? prog.fs->key : "-")
                          << ")\n";
            ++stats_.async_pipeline_skips;
            return PC_NVN_SKIP_DRAW;
        }
        const auto start = std::chrono::steady_clock::now();
        const auto res = pending->second.get();
        stats_.async_pipeline_wait_ms += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        pending_pipelines_.erase(pending);
        if (known_slow) slow_pipelines_.erase(key);
        if (res.error) return res.error;
        pipe = res.pipeline;
        last_graphics_pipeline_ = &*graphics_pipelines_.emplace(key, pipe).first;
        record_pipeline_creation(res.elapsed, res.feedback);
    }
    if (all_eds_dynamic_) {
        prog.fast_pipe = {fs_mod, active_pipe_layout, active_pipeline_pass_hash_, live_fb_flags, key_prim,
                          live_integer_targets, key_dm1, key_patch, pipe};
    }

    if (pipe != last_bound_pipe_) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        last_bound_pipe_ = pipe;
    }
    if (alpha_test_active &&
        (!dyn_alpha_valid_ || dyn_alpha_layout_ != active_pipe_layout ||
         dyn_alpha_func_ != alpha_func || dyn_alpha_ref_ != ps->alpha_ref)) {
        struct AlphaTestPush {
            uint32_t func;
            float ref;
        } pc{alpha_func, ps->alpha_ref};
        vkCmdPushConstants(cmd, active_pipe_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        dyn_alpha_valid_ = true;
        dyn_alpha_layout_ = active_pipe_layout;
        dyn_alpha_func_ = alpha_func;
        dyn_alpha_ref_ = ps->alpha_ref;
    }
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    RecPhase ph_vin(rec_prof_sample_, &rec_prof_vin_ms_);
    if (dyn_caps_.vertex_input_dynamic && pfn_cmd_set_vertex_input_ &&
        (!dyn_vin_valid_ || dyn_vin_locations_ != prog.vs->vertex_locations ||
         dyn_vin_gen_ != ps->vertex_gen)) {
        VkVertexInputAttributeDescription2EXT vattrs[PC_NVN_ATTRIBUTES];
        VkVertexInputBindingDescription2EXT vbinds[PC_NVN_STREAMS];
        uint32_t attr_cnt = 0;
        uint32_t bind_cnt = 0;
        uint32_t used_streams = 0;
        uint32_t loc_mask = prog.vs->vertex_locations;
        while (loc_mask) {
            const uint32_t loc = static_cast<uint32_t>(std::countr_zero(loc_mask));
            loc_mask &= loc_mask - 1u;
            const auto &a = ps->vertex.attributes[loc];
            if (!a.format || a.stream >= max_vertex_bindings_ || a.offset > max_vertex_attr_offset_) continue;
            if (a.format < vertex_fmt_supported_.size() && !vertex_fmt_supported_[a.format]) continue;
            const VkFormat vf = pc_nvn_vertex_format(a.format);
            if (vf == VK_FORMAT_UNDEFINED) continue;
            auto &dst = vattrs[attr_cnt++];
            dst.sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT;
            dst.pNext = nullptr;
            dst.location = loc;
            dst.binding = a.stream;
            dst.format = vf;
            dst.offset = a.offset;
            used_streams |= 1u << a.stream;
        }
        while (used_streams) {
            const uint32_t slot = static_cast<uint32_t>(std::countr_zero(used_streams));
            used_streams &= used_streams - 1u;
            const auto &s = ps->vertex.streams[slot];
            auto &dst = vbinds[bind_cnt++];
            dst.sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT;
            dst.pNext = nullptr;
            dst.binding = slot;
            dst.stride = std::min<uint32_t>(s.stride, max_vertex_stride_);
            dst.inputRate = s.divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            dst.divisor = s.divisor ? std::min(s.divisor, max_vertex_divisor_) : 1u;
        }
        const auto equal_binding = [](const auto &a, const auto &b) {
            return a.binding == b.binding && a.stride == b.stride &&
                   a.inputRate == b.inputRate && a.divisor == b.divisor;
        };
        const auto equal_attribute = [](const auto &a, const auto &b) {
            return a.location == b.location && a.binding == b.binding &&
                   a.format == b.format && a.offset == b.offset;
        };
        const bool changed = !dyn_vin_valid_ || bind_cnt != dyn_vin_bind_cnt_ || attr_cnt != dyn_vin_attr_cnt_ ||
            !std::equal(vbinds, vbinds + bind_cnt, dyn_vin_bindings_.begin(), equal_binding) ||
            !std::equal(vattrs, vattrs + attr_cnt, dyn_vin_attrs_.begin(), equal_attribute);
        if (changed) {
            pfn_cmd_set_vertex_input_(cmd, bind_cnt, bind_cnt ? vbinds : nullptr,
                                      attr_cnt, attr_cnt ? vattrs : nullptr);
            dyn_vin_bind_cnt_ = bind_cnt;
            dyn_vin_attr_cnt_ = attr_cnt;
            if (bind_cnt) std::memcpy(dyn_vin_bindings_.data(), vbinds, bind_cnt * sizeof(vbinds[0]));
            if (attr_cnt) std::memcpy(dyn_vin_attrs_.data(), vattrs, attr_cnt * sizeof(vattrs[0]));
            dyn_vin_valid_ = true;
        }
        dyn_vin_gen_ = ps->vertex_gen;
        dyn_vin_locations_ = prog.vs->vertex_locations;
    }
#endif
    // The news set and other layout-to-texture passes keep their authored viewport.
    bool fit_ui = false;
    if (prog.screen_ui && active_color_count_ > 0 && horizon_.has_dynamic_backing()) {
        const auto extent = (uint64_t(active_rt_extent_.width) << 32) | active_rt_extent_.height;
        fit_ui = (active_rt_extent_.width == horizon_.backing_render_w &&
                  active_rt_extent_.height == horizon_.backing_render_h) ||
                 extent == horizon_.live_render_extent.load(std::memory_order_relaxed);
    }
    if (dyn_vp_dirty_ || dyn_vp_fitted_ui_ != fit_ui) {
        apply_viewport_and_scissor(cmd, fit_ui);
        dyn_vp_dirty_ = false;
    }
    ph_vin.stop();
    RecPhase ph_vp(rec_prof_sample_, &rec_prof_vp_ms_);
    const bool need_dyn_state = !dyn_valid_ ||
        dyn_state_gen_ != ps->state_gen ||
        dyn_topo_ != live_vk_topo ||
        dyn_depth_neg1_ != (live_depth_minus_one ? VK_TRUE : VK_FALSE) ||
        (live_has_depth && !dyn_depth_valid_) ||
        (active_color_count_ > 0 && (!dyn_color_valid_ || dyn_color_cnt_ != active_color_count_)) ||
        dyn_last_frag_out_map_ != live_frag_out_map ||
        dyn_last_int_targets_ != live_integer_targets ||
        dyn_last_origin_ != current_origin_ ||
        dyn_last_depth_fmt_ != active_depth_format_ ||
        dyn_last_depth_ro_ != active_depth_read_only_;
    ph_vp.stop();
    if (need_dyn_state) {
    RecPhase ph(rec_prof_sample_, &rec_prof_state_ms_);
    const float lw = ps->line_width > 0.0f ? ps->line_width : 1.0f;
    if (!dyn_valid_ || std::memcmp(dyn_blend_color_, ps->blend_color, sizeof dyn_blend_color_) != 0) {
        vkCmdSetBlendConstants(cmd, ps->blend_color);
        std::memcpy(dyn_blend_color_, ps->blend_color, sizeof dyn_blend_color_);
    }
    const float db_u = ps->depth_bias_units;
    const float db_c = supports_depth_bias_clamp_ ? ps->depth_bias_clamp : 0.0f;
    const float db_f = ps->depth_bias_factor;
    const bool db_float = (active_depth_format_ == VK_FORMAT_D32_SFLOAT ||
                           active_depth_format_ == VK_FORMAT_D32_SFLOAT_S8_UINT);
    if (!dyn_valid_ || dyn_depth_bias_[0] != db_u ||
        dyn_depth_bias_[1] != db_c || dyn_depth_bias_[2] != db_f ||
        dyn_depth_bias_float_ != db_float) {
#ifdef VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME
        if (pfn_cmd_set_depth_bias2_ && supports_depth_bias_unorm_ && db_float) {
            VkDepthBiasRepresentationInfoEXT rep{VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT};
            rep.depthBiasRepresentation = VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT;
            rep.depthBiasExact = VK_FALSE;
            VkDepthBiasInfoEXT info{VK_STRUCTURE_TYPE_DEPTH_BIAS_INFO_EXT, &rep};
            info.depthBiasConstantFactor = db_u;
            info.depthBiasClamp = db_c;
            info.depthBiasSlopeFactor = db_f;
            pfn_cmd_set_depth_bias2_(cmd, &info);
        } else
#endif
        {
            vkCmdSetDepthBias(cmd, db_u, db_c, db_f);
        }
        dyn_depth_bias_[0] = db_u;
        dyn_depth_bias_[1] = db_c;
        dyn_depth_bias_[2] = db_f;
        dyn_depth_bias_float_ = db_float;
    }
    if (!dyn_valid_ || dyn_stencil_cmp_[0] != ps->stencil_compare_mask[0]) {
        vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_BIT, ps->stencil_compare_mask[0]);
        dyn_stencil_cmp_[0] = ps->stencil_compare_mask[0];
    }
    if (!dyn_valid_ || dyn_stencil_cmp_[1] != ps->stencil_compare_mask[1]) {
        vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_BACK_BIT, ps->stencil_compare_mask[1]);
        dyn_stencil_cmp_[1] = ps->stencil_compare_mask[1];
    }
    if (!dyn_valid_ || dyn_stencil_wr_[0] != ps->stencil_write_mask[0]) {
        vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_BIT, ps->stencil_write_mask[0]);
        dyn_stencil_wr_[0] = ps->stencil_write_mask[0];
    }
    if (!dyn_valid_ || dyn_stencil_wr_[1] != ps->stencil_write_mask[1]) {
        vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_BACK_BIT, ps->stencil_write_mask[1]);
        dyn_stencil_wr_[1] = ps->stencil_write_mask[1];
    }
    if (!dyn_valid_ || dyn_stencil_ref_[0] != ps->stencil_ref[0]) {
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_BIT, ps->stencil_ref[0]);
        dyn_stencil_ref_[0] = ps->stencil_ref[0];
    }
    if (!dyn_valid_ || dyn_stencil_ref_[1] != ps->stencil_ref[1]) {
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_BACK_BIT, ps->stencil_ref[1]);
        dyn_stencil_ref_[1] = ps->stencil_ref[1];
    }
    if (!dyn_valid_ || dyn_line_width_ != lw) {
        vkCmdSetLineWidth(cmd, lw);
        dyn_line_width_ = lw;
    }
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME
    if (dyn_caps_.eds1) {
        const VkCullModeFlags cm = cull_mode(ps->polygon.cull);
        if (!dyn_valid_ || dyn_cull_ != cm) { pfn_cmd_set_cull_mode_(cmd, cm); dyn_cull_ = cm; }
        const VkFrontFace ff = front_face(ps->polygon.front, current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT);
        if (!dyn_valid_ || dyn_front_ != ff) { pfn_cmd_set_front_face_(cmd, ff); dyn_front_ = ff; }
        if (!dyn_valid_ || dyn_topo_ != live_vk_topo) { pfn_cmd_set_primitive_topology_(cmd, live_vk_topo); dyn_topo_ = live_vk_topo; }
        if (live_has_depth) {
            const VkBool32 dt = ps->depth_stencil.dt ? VK_TRUE : VK_FALSE;
            const VkBool32 dw = (ps->depth_stencil.dw && !active_depth_read_only_) ? VK_TRUE : VK_FALSE;
            const VkCompareOp df = compare_op(ps->depth_stencil.df);
            const VkBool32 st = ps->depth_stencil.st ? VK_TRUE : VK_FALSE;
            if (!dyn_depth_valid_ || dyn_dt_ != dt) { pfn_cmd_set_depth_test_enable_(cmd, dt); dyn_dt_ = dt; }
            if (!dyn_depth_valid_ || dyn_dw_ != dw) { pfn_cmd_set_depth_write_enable_(cmd, dw); dyn_dw_ = dw; }
            if (!dyn_depth_valid_ || dyn_df_ != df) { pfn_cmd_set_depth_compare_op_(cmd, df); dyn_df_ = df; }
            if (!dyn_depth_valid_ || dyn_st_ != st) { pfn_cmd_set_stencil_test_enable_(cmd, st); dyn_st_ = st; }
            const std::array<uint32_t, 4> sop_f = {
                static_cast<uint32_t>(stencil_op(ps->depth_stencil.fail_f)),
                static_cast<uint32_t>(stencil_op(ps->depth_stencil.zpass_f)),
                static_cast<uint32_t>(stencil_op(ps->depth_stencil.zfail_f)),
                static_cast<uint32_t>(compare_op(ps->depth_stencil.sf_f)),
            };
            const std::array<uint32_t, 4> sop_b = {
                static_cast<uint32_t>(stencil_op(ps->depth_stencil.fail_b)),
                static_cast<uint32_t>(stencil_op(ps->depth_stencil.zpass_b)),
                static_cast<uint32_t>(stencil_op(ps->depth_stencil.zfail_b)),
                static_cast<uint32_t>(compare_op(ps->depth_stencil.sf_b)),
            };
            if (!dyn_depth_valid_ || dyn_sop_f_ != sop_f) {
                pfn_cmd_set_stencil_op_(cmd, VK_STENCIL_FACE_FRONT_BIT,
                                        static_cast<VkStencilOp>(sop_f[0]), static_cast<VkStencilOp>(sop_f[1]),
                                        static_cast<VkStencilOp>(sop_f[2]), static_cast<VkCompareOp>(sop_f[3]));
                dyn_sop_f_ = sop_f;
            }
            if (!dyn_depth_valid_ || dyn_sop_b_ != sop_b) {
                pfn_cmd_set_stencil_op_(cmd, VK_STENCIL_FACE_BACK_BIT,
                                        static_cast<VkStencilOp>(sop_b[0]), static_cast<VkStencilOp>(sop_b[1]),
                                        static_cast<VkStencilOp>(sop_b[2]), static_cast<VkCompareOp>(sop_b[3]));
                dyn_sop_b_ = sop_b;
            }
            dyn_depth_valid_ = true;
        } else {
            dyn_depth_valid_ = false;
        }
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME
    if (dyn_caps_.eds2) {
        const VkBool32 rd = ps->rasterizer_discard ? VK_TRUE : VK_FALSE;
        const VkBool32 dbe = live_offset_en ? VK_TRUE : VK_FALSE;
        const bool list_topo =
            live_vk_topo == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ||
            live_vk_topo == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
            live_vk_topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
            live_vk_topo == VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY ||
            live_vk_topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY ||
            live_vk_topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        const VkBool32 pre = (ps->prim_restart_enable && !list_topo) ? VK_TRUE : VK_FALSE;
        if (!dyn_valid_ || dyn_rast_discard_ != rd) { pfn_cmd_set_rasterizer_discard_enable_(cmd, rd); dyn_rast_discard_ = rd; }
        if (!dyn_valid_ || dyn_depth_bias_en_ != dbe) { pfn_cmd_set_depth_bias_enable_(cmd, dbe); dyn_depth_bias_en_ = dbe; }
        if (!dyn_valid_ || dyn_prim_restart_ != pre) { pfn_cmd_set_primitive_restart_enable_(cmd, pre); dyn_prim_restart_ = pre; }
    }
    if (dyn_caps_.eds2_logic_op) {
        const VkLogicOp lo = logic_op(ps->color.logic_op);
        if (!dyn_valid_ || dyn_logic_op_ != lo) { pfn_cmd_set_logic_op_(cmd, lo); dyn_logic_op_ = lo; }
    }
#endif
#ifdef VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
    if (dyn_caps_.eds3_depth_clamp) {
        const VkBool32 dc = ps->depth_clamp_enable ? VK_TRUE : VK_FALSE;
        if (!dyn_valid_ || dyn_depth_clamp_ != dc) { pfn_cmd_set_depth_clamp_enable_(cmd, dc); dyn_depth_clamp_ = dc; }
    }
    if (dyn_caps_.eds3_polygon_mode) {
        const VkPolygonMode pm = polygon_mode(ps->polygon.mode);
        if (!dyn_valid_ || dyn_poly_mode_ != pm) { pfn_cmd_set_polygon_mode_(cmd, pm); dyn_poly_mode_ = pm; }
    }
    if (dyn_caps_.eds3_alpha_to_coverage) {
        const VkBool32 a2c = ps->multisample.a2c ? VK_TRUE : VK_FALSE;
        if (!dyn_valid_ || dyn_a2c_ != a2c) { pfn_cmd_set_alpha_to_coverage_enable_(cmd, a2c); dyn_a2c_ = a2c; }
    }
    if (dyn_caps_.eds3_logic_op_enable) {
        const VkBool32 loe = (ps->color.logic_op != NVN_LOGIC_OP_COPY) ? VK_TRUE : VK_FALSE;
        if (!dyn_valid_ || dyn_logic_op_en_ != loe) { pfn_cmd_set_logic_op_enable_(cmd, loe); dyn_logic_op_en_ = loe; }
    }
    if (dyn_caps_.eds3_depth_clip_neg_one) {
        const VkBool32 neg1 = live_depth_minus_one ? VK_TRUE : VK_FALSE;
        if (!dyn_valid_ || dyn_depth_neg1_ != neg1) { pfn_cmd_set_depth_clip_neg_one_(cmd, neg1); dyn_depth_neg1_ = neg1; }
    }
    if (active_color_count_ > 0) {
        const bool cnt_changed = !dyn_color_valid_ || dyn_color_cnt_ != active_color_count_;
        if (dyn_caps_.eds3_color_blend_enable) {
            std::array<VkBool32, 8> ben{};
            for (uint32_t i = 0; i < active_color_count_; ++i)
                ben[i] = ((ps->color.blend_en >> i) & 1u) && !(live_integer_targets & (3u << (i * 2))) ? VK_TRUE : VK_FALSE;
            if (cnt_changed || std::memcmp(dyn_blend_en_.data(), ben.data(), active_color_count_ * sizeof(VkBool32)) != 0) {
                pfn_cmd_set_color_blend_enable_(cmd, 0, active_color_count_, ben.data());
                dyn_blend_en_ = ben;
            }
        }
        if (dyn_caps_.eds3_color_blend_equation) {
            std::array<VkColorBlendEquationEXT, 8> beq{};
            for (uint32_t i = 0; i < active_color_count_; ++i) {
                const auto &b = ps->blend[i];
                beq[i].srcColorBlendFactor = blend_factor(b.src_rgb);
                beq[i].dstColorBlendFactor = blend_factor(b.dst_rgb);
                beq[i].colorBlendOp = blend_op(b.eq_rgb);
                beq[i].srcAlphaBlendFactor = blend_factor(b.src_a);
                beq[i].dstAlphaBlendFactor = blend_factor(b.dst_a);
                beq[i].alphaBlendOp = blend_op(b.eq_a);
            }
            if (cnt_changed || std::memcmp(dyn_blend_eq_.data(), beq.data(), active_color_count_ * sizeof(VkColorBlendEquationEXT)) != 0) {
                pfn_cmd_set_color_blend_equation_(cmd, 0, active_color_count_, beq.data());
                dyn_blend_eq_ = beq;
            }
        }
        if (dyn_caps_.eds3_color_write_mask) {
            std::array<VkColorComponentFlags, 8> cmask{};
            for (uint32_t i = 0; i < active_color_count_; ++i) {
                uint32_t m = (ps->channels.mask >> (4 * i)) & 0xfu;
                if (live_frag_out_map != 0) m &= (live_frag_out_map >> (4 * i)) & 0xfu;
                cmask[i] =
                    ((m & 1u) ? VK_COLOR_COMPONENT_R_BIT : 0u) |
                    ((m & 2u) ? VK_COLOR_COMPONENT_G_BIT : 0u) |
                    ((m & 4u) ? VK_COLOR_COMPONENT_B_BIT : 0u) |
                    ((m & 8u) ? VK_COLOR_COMPONENT_A_BIT : 0u);
            }
            if (cnt_changed || std::memcmp(dyn_color_mask_.data(), cmask.data(), active_color_count_ * sizeof(VkColorComponentFlags)) != 0) {
                pfn_cmd_set_color_write_mask_(cmd, 0, active_color_count_, cmask.data());
                dyn_color_mask_ = cmask;
            }
        }
        dyn_color_cnt_ = active_color_count_;
        dyn_color_valid_ = true;
    } else {
        dyn_color_valid_ = false;
    }
#endif
    dyn_valid_ = true;
    dyn_state_gen_ = ps->state_gen;
    dyn_topo_ = live_vk_topo;
    dyn_depth_neg1_ = live_depth_minus_one ? VK_TRUE : VK_FALSE;
    dyn_last_frag_out_map_ = live_frag_out_map;
    dyn_last_int_targets_ = live_integer_targets;
    dyn_last_origin_ = current_origin_;
    dyn_last_depth_fmt_ = active_depth_format_;
    dyn_last_depth_ro_ = active_depth_read_only_;
    }
    // Everything after the dynamic state: attachment clearing for linear colors, the pass keep-alive
    // checks and the per-draw bookkeeping.
    RecPhase rec_tail(rec_prof_sample_, &rec_prof_tail_ms_);

    if (linear_color_mask_) {
        for (uint32_t i = 0; i < active_color_count_; ++i)
            if (live_channels_mask & (0xfu << (4 * i)))
                written_linear_colors_ |= linear_color_mask_ & (1u << i);
    }
    if (passdump_active_) {
        std::cerr << "[PD] DRAW #" << stats_.draws
                  << " vs=" << (prog.vs ? prog.vs->key : "-")
                  << " fs=" << (prog.fs ? prog.fs->key : "-")
                  << " prim=" << primitive
                  << " rt=" << active_rt_extent_.width << "x" << active_rt_extent_.height
                  << " nc=" << active_color_count_
                  << " c0=0x" << std::hex << (active_color_count_ && active_color_[0] ? active_color_[0]->guest_address : 0)
                  << "(f" << std::dec << (active_color_count_ ? int(active_color_formats_[0]) : 0) << ")"
                  << " d=0x" << std::hex << (active_depth_ ? active_depth_->guest_address : 0)
                  << "(f" << std::dec << int(active_depth_format_) << ")"
                  << " dt=" << int(ps->depth_stencil.dt) << " dw=" << int(ps->depth_stencil.dw)
                  << " df=" << int(ps->depth_stencil.df) << " st=" << int(ps->depth_stencil.st)
                  << " sf=" << int(ps->depth_stencil.sf_f) << "/" << int(ps->depth_stencil.sf_b)
                  << " sop=" << int(ps->depth_stencil.fail_f) << "," << int(ps->depth_stencil.zfail_f) << "," << int(ps->depth_stencil.zpass_f)
                  << " sref=" << ps->stencil_ref[0] << "/" << ps->stencil_compare_mask[0] << "/" << ps->stencil_write_mask[0]
                  << " cull=" << int(ps->polygon.cull) << " ff=" << int(ps->polygon.front)
                  << " po=" << int(ps->polygon.offset_en) << "(" << ps->depth_bias_units << "," << ps->depth_bias_factor << "," << ps->depth_bias_clamp << ")"
                  << " bl=0x" << std::hex << ps->color.blend_en
                  << " b0=(" << std::dec << ps->blend[0].src_rgb << "," << ps->blend[0].dst_rgb << "," << ps->blend[0].eq_rgb
                  << "|" << ps->blend[0].src_a << "," << ps->blend[0].dst_a << "," << ps->blend[0].eq_a
                  << "|adv=" << ps->blend[0].adv << ")"
                  << " cm=0x" << std::hex << ps->channels.mask
                  << " af=" << std::dec << int(ps->color.alpha_func) << "(" << ps->alpha_ref << ")"
                  << " a2c=" << int(ps->multisample.a2c)
                  << " dm1=" << live_depth_minus_one << " dc=" << ps->depth_clamp_enable
                  << " fb=0x" << std::hex << int(active_color_feedback_mask_) << "/d" << int(active_depth_feedback_)
                  << " dro=" << int(active_depth_read_only_) << " cgen=0x" << int(active_color_general_mask_)
                  << std::dec;
        for (const auto &b : prog.gfx_layout->bindings) {
            if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
                b.type == VK_DESCRIPTOR_TYPE_SAMPLER)
                continue;
            const uint32_t stage = vk_stage_to_nvn(b.stages);
            uint64_t th = 0;
            if (b.kind == BindingKind::TextureBindless || b.kind == BindingKind::ImageBindless) {
                if (b.slot >= 0 && b.slot < 16) {
                    const auto &ub = bound_ubos_[stage][b.slot];
                    if (ub.addr && b.byte_offset + 4 <= ub.size) {
                        uint32_t v = 0;
                        read_guest_ubo_bytes(ub.addr + b.byte_offset, &v, 4);
                        th = v;
                    }
                }
            } else if (b.kind == BindingKind::ImageSlot) {
                if (b.slot >= 0 && b.slot < 16) th = bound_images_[stage][b.slot];
            } else if (b.slot >= 0 && b.slot < 256) {
                th = bound_textures_[stage][b.slot];
            }
            const uint32_t tid = static_cast<uint32_t>(th & 0xfffffu);
            const uint32_t sid = static_cast<uint32_t>((th >> 20) & 0xfffu);
            std::cerr << " T[b" << b.binding << ",s" << b.slot << ",k" << int(b.kind) << ",vt" << int(b.view_type)
                      << "=id" << tid << "/s" << sid;
            std::optional<pc_aot::TextureDescriptor> descriptor;
            {
                std::lock_guard lock(horizon_.mutex);
                const auto pool = horizon_.texture_descriptors.find(bound_tex_pool_);
                if (pool != horizon_.texture_descriptors.end()) {
                    if (const auto entry = pool->second.find(tid); entry != pool->second.end())
                        descriptor = entry->second;
                }
            }
            if (descriptor) {
                const auto &d = descriptor->texture.state.description;
                const auto &v = descriptor->view;
                const auto cached = tex_by_serial_.find(descriptor->texture.serial);
                const bool snapped = cached != tex_by_serial_.end() &&
                    std::ranges::find(draw_feedback_sources_, cached->second) != draw_feedback_sources_.end();
                std::cerr << ":" << d.width << "x" << d.height << "x" << std::max(1u, d.depth)
                          << ",nf0x" << std::hex << d.format << std::dec
                          << ",nt" << d.target << ",vf" << int(v.set_format) << "/0x" << std::hex << v.format
                          << ",vt" << int(v.set_target) << "/" << int(v.target)
                          << ",vs" << int(v.set_swizzle)
                          << ",a0x" << descriptor->texture.address << std::dec
                          << (snapped ? ",SNAP" : "");
            } else {
                std::cerr << ":MISS";
            }
            std::cerr << "]";
        }
        std::cerr << "\n";
    }
    last_draw_vs_ = prog.vs;
    last_draw_fs_ = prog.fs;
    if (has_gpu_markers_) {
        char marker[96];
        std::snprintf(marker, sizeof marker, "draw prim=%u vs=%s fs=%s rt=%ux%u lvl=%u", primitive,
                      prog.vs ? prog.vs->key.c_str() : "-", prog.fs ? prog.fs->key.c_str() : "-",
                      active_rt_extent_.width, active_rt_extent_.height, active_rt_level_);
        gpu_marker(cmd, marker);
    }
    // The occlusion query opens only now: a draw whose pipeline is still compiling, or that any
    // other check above drops, must not leave a query running with no draw inside it.
    if (occ_needed_ && !occ_active_ && active_slot_ && active_slot_->occ_pool &&
        active_slot_->occ_next < OccQueriesPerSlot) {
        occ_cur_query_ = active_slot_->occ_next++;
        vkCmdBeginQuery(cmd, active_slot_->occ_pool, occ_cur_query_,
                        supports_occlusion_query_precise_ ? VK_QUERY_CONTROL_PRECISE_BIT : 0u);
        occ_active_ = true;
    }
    if (active_color_count_ > 0) ++prog.draws_color;
    else ++prog.draws_depth_only;
    ++stats_.draws;
    ++part_draws_;
    ++gpu_work_epoch_;
    return nullptr;
}

VkCommandBuffer VulkanNvnEngine::cb_maybe_split(VkCommandBuffer cmd, int *out_rebind_vb_ib) {
    if (out_rebind_vb_ib) *out_rebind_vb_ib = 0;
    const uint32_t max_parts = std::min(max_submit_parts_, MaxSubmitParts);
    if (!split_submit_enabled_ || !active_slot_ || part_idx_ + 1 >= max_parts)
        return cmd;
    // Longshot maybe_split(): flush Part 0 early at the first natural pass boundary so the GPU
    // starts executing immediately while the CPU records the rest of the frame, then flush
    // subsequent parts every split_draws_ (capped to max_parts).
    const uint32_t first_draws = (max_parts <= 2) ? 128u : 64u;
    constexpr uint32_t kPartMaxDraws = 640;
    const uint32_t threshold = (part_idx_ == 0) ? first_draws : split_draws_;
    const bool at_natural_boundary = !in_render_pass_ && part_draws_ >= threshold;
    const bool at_giant_pass_cap = in_render_pass_ && part_draws_ >= kPartMaxDraws;
    if (!at_natural_boundary && !at_giant_pass_cap)
        return cmd;
#ifdef INKYPAINT_PC_WINDOW
    // A split is a scheduling hint. Keep recording while WSI still owns the
    // queue so the first split doesn't give the overlap back.
    if (present_queue_ == queue_ && present_pending_.load(std::memory_order_acquire)) return cmd;
#endif

    if (in_render_pass_) end_render_pass(cmd);
    if (active_slot_->ts_pool) {
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, active_slot_->ts_pool, part_idx_ * 2u + 1u);
    }
    vk_check_dev(vkEndCommandBuffer(cmd), "vkEndCommandBuffer (split part)");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vk_check_dev(submit_graphics(si, VK_NULL_HANDLE), "vkQueueSubmit (split part)");

    ++part_idx_;
    ++acc_parts_;
    part_draws_ = 0;
    VkCommandBuffer next = active_slot_->part_cmds[part_idx_];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(next, &bi), "vkBeginCommandBuffer (split part)", &device_lost_);
    if (active_slot_->ts_pool) {
        vkCmdWriteTimestamp(next, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, active_slot_->ts_pool, part_idx_ * 2u);
    }
    active_cmd_ = next;
    last_barrier_cmd_ = VK_NULL_HANDLE;
    last_barrier_epoch_ = 0;
    last_barrier_bits_ = 0;
    last_bound_pipe_ = VK_NULL_HANDLE;
    last_bound_gfx_dset_ = VK_NULL_HANDLE;
    last_bound_gfx_layout_ = VK_NULL_HANDLE;
    last_bound_dyn_count_ = 0;
    prepared_tex_layout_ = nullptr;
    invalidate_desc_fastpath();
    dyn_valid_ = false;
    dyn_alpha_valid_ = false;
    dyn_depth_valid_ = false;
    dyn_color_valid_ = false;
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    dyn_vin_valid_ = false;
#endif
    dyn_vp_dirty_ = true;
    if (out_rebind_vb_ib) *out_rebind_vb_ib = 1;
    return next;
}

const char *VulkanNvnEngine::cb_set_rt(VkCommandBuffer cmd, const p_set_rt *rt,
                                       const uint8_t *snaps, size_t snap_bytes) {
    RecPhase ph(rec_prof_sample_, &rec_prof_pass_ms_);
    auto read_snap = [&](const tex_t *tag) -> CachedTexture * {
        const size_t idx = reinterpret_cast<uintptr_t>(tag);
        if (!idx || idx * 0x80 > snap_bytes) return nullptr;
        pc_aot::NvnTexture tex{};
        std::memcpy(&tex, snaps + (idx - 1) * 0x80, sizeof tex);
        return get_or_create_texture(tex, false, cmd);
    };

    auto make_rt_view = [&](CachedTexture *&ct, bool has_v, const view_t &v,
                            uint32_t &out_w, uint32_t &out_h, uint32_t &out_level,
                            uint32_t &out_base_layer, uint32_t &out_layers, VkFormat &out_fmt,
                            ActiveStagedBlockRt *out_staged, uint32_t slot) -> VkImageView {
        if (out_staged) *out_staged = {};
        ct->used_as_rt = true;
        const uint32_t level = (has_v && v.set_levels) ? std::min<uint32_t>(v.base_level, ct->levels - 1) : 0u;
        const bool is_3d = (ct->view_type == VK_IMAGE_VIEW_TYPE_3D);
        const uint32_t total_slices = is_3d ? std::max(1u, ct->depth >> level) : ct->layers;
        const uint32_t layer = (has_v && v.set_layers) ? std::min<uint32_t>(v.min_layer, total_slices - 1) : 0u;
        uint32_t layer_count = 1u;
        if (has_v && v.set_layers && v.nlayers > 0) {
            layer_count = std::min<uint32_t>(v.nlayers, total_slices - layer);
        } else if (has_v && v.set_target &&
                   (v.target == NVN_TEXTURE_TARGET_2D || v.target == NVN_TEXTURE_TARGET_2D_MULTISAMPLE ||
                    v.target == NVN_TEXTURE_TARGET_1D)) {
            layer_count = 1u;
        } else {
            layer_count = total_slices - layer;
        }
        layer_count = std::max(1u, layer_count);
        out_level = level;
        out_base_layer = layer;
        out_layers = layer_count;
        out_w = std::max(1u, ct->width >> level);
        out_h = std::max(1u, ct->height >> level);
        VkFormat view_fmt = ct->vk_format;
        bool block_attachment = false;
        const auto &base_fmt = nvk::format(ct->nvn_format);
        if (has_v && v.set_format && v.format != 0) {
            const auto &f = nvk::format(v.format);
            if (f.vk != VK_FORMAT_UNDEFINED) {
                view_fmt = resolve_depth_format(f.vk);
                if (base_fmt.block_w > 1 && f.block_w == 1 && f.block_h == 1) {
                    const VkFormatProperties props = cached_format_props(view_fmt);
                    if (base_fmt.bytes != f.bytes ||
                        !(props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
                        return VK_NULL_HANDLE;
                    const uint32_t mip_w = out_w;
                    const uint32_t mip_h = out_h;
                    out_w = (out_w + base_fmt.block_w - 1) / base_fmt.block_w;
                    out_h = (out_h + base_fmt.block_h - 1) / base_fmt.block_h;
                    if (!ct->block_attachment && out_staged && ct->samples == 1 &&
                        ct->view_type != VK_IMAGE_VIEW_TYPE_3D && base_fmt.kind != FmtKind::Astc) {
                        CachedTexture *stg = get_or_create_staged_block_rt(view_fmt, out_w, out_h, layer_count, slot);
                        if (!stg || !stg->view) return VK_NULL_HANDLE;
                        out_staged->dst = ct;
                        out_staged->staging = stg;
                        out_staged->level = level;
                        out_staged->base_layer = layer;
                        out_staged->layer_count = layer_count;
                        out_staged->mip_w = mip_w;
                        out_staged->mip_h = mip_h;
                        out_staged->blk_w = out_w;
                        out_staged->blk_h = out_h;
                        out_staged->block_bytes = base_fmt.bytes;
                        ct->uploaded = true;
                        ct = stg;
                        out_fmt = view_fmt;
                        return stg->view;
                    }
                    if (!ct->block_attachment) return VK_NULL_HANDLE;
                    block_attachment = true;
                }
            }
        }
        if (base_fmt.block_w > 1 && !block_attachment) return VK_NULL_HANDLE;
        out_fmt = view_fmt;
        SubViewKey svk{};
        svk.base_level = level;
        svk.level_count = 1;
        svk.base_layer = layer;
        svk.layer_count = layer_count;
        if (ct->view_type == VK_IMAGE_VIEW_TYPE_1D || ct->view_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY)
            svk.view_type = (layer_count > 1) ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        else
            svk.view_type = (layer_count > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        svk.format = view_fmt;
        svk.aspect = ct->aspect;
        svk.swizzle = kIdentitySwizzle;
        svk.block_attachment = block_attachment;
        return get_or_create_subview(*ct, svk);
    };

    std::array<CachedTexture *, 8> new_color{};
    std::array<VkImageView, 8> new_color_views{};
    std::array<VkFormat, 8> new_color_formats{};
    std::array<uint32_t, 8> new_color_levels{};
    std::array<uint32_t, 8> new_color_base_layers{};
    std::array<uint32_t, 8> new_color_layer_counts{};
    std::array<ActiveStagedBlockRt, 8> new_staged_block{};
    uint8_t new_staged_block_mask = 0;
    uint32_t new_color_count = 0;
    CachedTexture *new_depth = nullptr;
    VkImageView new_depth_view = VK_NULL_HANDLE;
    VkFormat new_depth_format = VK_FORMAT_UNDEFINED;
    uint32_t new_depth_level = 0;
    uint32_t new_depth_base_layer = 0;
    uint32_t new_depth_layer_count = 1;
    uint32_t new_samples = 1;
    uint32_t new_rt_layers = UINT32_MAX;
    VkExtent2D new_extent = active_rt_extent_;

    bool extent_set = false;
    auto add_attachment_extent = [&](uint32_t width, uint32_t height, uint32_t samples) {
        if (!extent_set) {
            new_extent = {width, height};
            new_samples = samples;
            extent_set = true;
        } else {
            new_extent.width = std::min(new_extent.width, width);
            new_extent.height = std::min(new_extent.height, height);
        }
    };
    for (int32_t i = 0; i < rt->n && i < 8; ++i) {
        if (auto *ct = read_snap(rt->color[i])) {
            // DM_PC_SUB_RT_TEX=0x<addr> renders into a small stand-in image instead of the named
            // texture, as a workaround for a driver that faults storing that surface.
            if (rt_sub_addr && ct->guest_address == rt_sub_addr) {
                make_rt_substitute(cmd);
                if (rt_substitute_ready_) ct = &rt_substitute_;
            }
            uint32_t w = ct->width, h = ct->height, lvl = 0, bl = 0, lc = 1;
            VkFormat fmt = ct->vk_format;
            ActiveStagedBlockRt staged{};
            const VkImageView v = make_rt_view(ct, rt->has_cview[i] != 0, rt->cview[i], w, h, lvl, bl, lc, fmt, &staged, i);
            if (!v) return "Unsupported NVN color attachment view";
            if (staged.dst) {
                new_staged_block[new_color_count] = staged;
                new_staged_block_mask |= static_cast<uint8_t>(1u << new_color_count);
            }
            new_color[new_color_count] = ct;
            new_color_views[new_color_count] = v;
            new_color_formats[new_color_count] = fmt;
            new_color_levels[new_color_count] = lvl;
            new_color_base_layers[new_color_count] = bl;
            new_color_layer_counts[new_color_count] = lc;
            new_rt_layers = std::min(new_rt_layers, lc);
            ct->uploaded = true; // GPU render target: never overwrite with zero guest RAM on first sample.
            ct->guest_sourced = false;
            ct->is_linear = false;
            ++new_color_count;
            add_attachment_extent(w, h, ct->samples);
        }
    }
    if (rt->depth) {
        new_depth = read_snap(rt->depth);
        if (new_depth) {
            uint32_t w = new_depth->width, h = new_depth->height, lvl = 0, bl = 0, lc = 1;
            VkFormat dfmt = new_depth->vk_format;
            new_depth_view = make_rt_view(new_depth, rt->has_dview != 0, rt->dview, w, h, lvl, bl, lc, dfmt, nullptr, 0);
            if (!new_depth_view) return "Unsupported NVN depth attachment view";
            new_depth_format = dfmt;
            new_depth_level = lvl;
            new_depth_base_layer = bl;
            new_depth_layer_count = lc;
            new_rt_layers = std::min(new_rt_layers, lc);
            new_depth->uploaded = true;
            new_depth->guest_sourced = false;
            add_attachment_extent(w, h, new_depth->samples);
        }
    }
    if (new_rt_layers == UINT32_MAX || new_rt_layers == 0) new_rt_layers = 1u;
    for (uint32_t i = 0; i < new_color_count; ++i) {
        if (!watched_tex(new_color[i]->guest_address)) continue;
        const uint32_t level = (rt->has_cview[i] && rt->cview[i].set_levels)
            ? std::min<uint32_t>(rt->cview[i].base_level, new_color[i]->levels - 1) : 0u;
        std::cerr << "[WATCH] set_rt c" << i << " tex=0x" << std::hex << new_color[i]->guest_address << std::dec
                  << " image_extent=" << new_color[i]->width << 'x' << new_color[i]->height
                  << " levels=" << new_color[i]->levels << " level=" << level
                  << " view_extent=" << (new_color[i]->width >> level) << 'x' << (new_color[i]->height >> level)
                  << " fb_extent=" << new_extent.width << 'x' << new_extent.height
                  << " image=0x" << std::hex << reinterpret_cast<uintptr_t>(new_color[i]->image)
                  << " view=0x" << reinterpret_cast<uintptr_t>(new_color_views[i]) << std::dec << '\n';
    }

    // Skip ending/restarting the render pass when the game rebinds the exact same targets.
    if (in_render_pass_ &&
        new_color_count == active_color_count_ &&
        new_staged_block_mask == active_staged_block_mask_ &&
        new_depth == active_depth_ &&
        new_depth_view == active_depth_view_ &&
        new_depth_format == active_depth_format_ &&
        new_depth_level == active_depth_level_ &&
        new_depth_base_layer == active_depth_base_layer_ &&
        new_depth_layer_count == active_depth_layer_count_ &&
        new_samples == active_rt_samples_ &&
        new_rt_layers == active_rt_layers_ &&
        new_extent.width == active_rt_extent_.width &&
        new_extent.height == active_rt_extent_.height) {
        bool same_colors = true;
        for (uint32_t i = 0; i < new_color_count; ++i) {
            if (new_color[i] != active_color_[i] ||
                new_color_views[i] != active_color_views_[i] ||
                new_color_formats[i] != active_color_formats_[i] ||
                new_color_levels[i] != active_color_levels_[i] ||
                new_color_base_layers[i] != active_color_base_layers_[i] ||
                new_color_layer_counts[i] != active_color_layer_counts_[i] ||
                ((new_staged_block_mask & (1u << i)) && !(new_staged_block[i] == active_staged_block_rt_[i]))) {
                same_colors = false;
                break;
            }
        }
        if (same_colors) return nullptr;
    }

    end_render_pass(cmd);
    ++active_rt_gen_;
    active_color_ = new_color;
    active_color_views_ = new_color_views;
    active_color_formats_ = new_color_formats;
    active_color_levels_ = new_color_levels;
    active_color_base_layers_ = new_color_base_layers;
    active_color_layer_counts_ = new_color_layer_counts;
    active_color_count_ = new_color_count;
    active_integer_targets_ = 0;
    for (uint32_t i = 0; i < new_color_count; ++i)
        active_integer_targets_ |= integer_color_output(new_color_formats[i]) << (i * 2);
    active_staged_block_rt_ = new_staged_block;
    active_staged_block_mask_ = new_staged_block_mask;
    staged_block_needs_load_mask_ = new_staged_block_mask;
    linear_color_mask_ = 0;
    for (uint32_t i = 0; i < active_color_count_; ++i)
        if (active_color_[i]->linear_pitch) linear_color_mask_ |= 1u << i;
    active_depth_ = new_depth;
    active_depth_view_ = new_depth_view;
    active_depth_format_ = new_depth_format;
    active_depth_level_ = new_depth_level;
    active_depth_base_layer_ = new_depth_base_layer;
    active_depth_layer_count_ = new_depth_layer_count;
    active_depth_read_only_ = false;
    active_depth_feedback_ = false;
    active_color_general_mask_ = 0;
    active_color_feedback_mask_ = 0;
    active_rt_samples_ = new_samples;
    active_rt_layers_ = new_rt_layers;
    active_rt_extent_ = new_extent;
    active_rt_level_ = (active_staged_block_mask_ & 1u)
        ? active_staged_block_rt_[0].level
        : ((rt->n > 0 && rt->has_cview[0] && rt->cview[0].set_levels)
            ? std::min<uint32_t>(rt->cview[0].base_level, new_color[0] ? new_color[0]->levels - 1 : 0u) : 0u);
    // Pipeline compatibility only needs attachment formats and sample counts.
    active_pipeline_pass_ = {};
    active_pipeline_pass_.color_count = new_color_count;
    active_pipeline_pass_.color_formats = new_color_formats;
    active_pipeline_pass_.depth_format = new_depth_format;
    active_pipeline_pass_.samples = new_samples;
    active_pipeline_pass_hash_ = RenderPassKeyHash{}(active_pipeline_pass_);
    if (passdump_active_) {
        std::cerr << "[PD] SET_RT nc=" << new_color_count << " ext=" << new_extent.width << "x" << new_extent.height;
        for (uint32_t i = 0; i < new_color_count; ++i)
            std::cerr << " c" << i << "=0x" << std::hex << new_color[i]->guest_address << "(f" << std::dec << int(new_color_formats[i]) << ")";
        if (new_depth)
            std::cerr << " d=0x" << std::hex << new_depth->guest_address << "(f" << std::dec << int(new_depth_format) << ")";
        std::cerr << "\n";
    }
    return nullptr;
}

void VulkanNvnEngine::draw_partial_clear(VkCommandBuffer cmd, const VkRect2D &rect,
                                         int32_t color_index, uint8_t color_mask, const float rgba[4],
                                         bool write_depth, float depth,
                                         bool write_stencil, uint8_t stencil_ref, uint8_t stencil_mask) {
    if (!clear_pipe_layout_) {
        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pcr.offset = 0;
        pcr.size = sizeof(ClearPushConstants);
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
        vk_check(vkCreatePipelineLayout(device_, &plci, nullptr, &clear_pipe_layout_), "create clear pipe layout", &device_lost_);
    }
    if (!clear_vs_module_) {
        const auto spv = build_clear_vs_spirv();
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = spv.size() * sizeof(uint32_t);
        smci.pCode = spv.data();
        vk_check(vkCreateShaderModule(device_, &smci, nullptr, &clear_vs_module_), "create clear VS", &device_lost_);
    }
    const bool write_color = (color_index >= 0 && static_cast<uint32_t>(color_index) < active_color_count_ && (color_mask & 0xfu) != 0);
    if (write_color && !clear_fs_modules_[color_index]) {
        const auto spv = build_clear_fs_spirv(static_cast<uint32_t>(color_index));
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = spv.size() * sizeof(uint32_t);
        smci.pCode = spv.data();
        vk_check(vkCreateShaderModule(device_, &smci, nullptr, &clear_fs_modules_[color_index]), "create clear FS", &device_lost_);
    }

    ClearPipeKey ckey{};
    ckey.render_pass_hash = active_pipeline_pass_hash_;
    ckey.color_count = active_color_count_;
    ckey.samples = active_rt_samples_ ? active_rt_samples_ : 1u;
    ckey.has_depth = active_depth_ ? 1u : 0u;
    ckey.color_index = write_color ? static_cast<uint8_t>(color_index) : 0u;
    ckey.color_mask = write_color ? static_cast<uint8_t>(color_mask & 0xfu) : 0u;
    ckey.write_depth = write_depth ? 1u : 0u;
    ckey.write_stencil = write_stencil ? 1u : 0u;

    VkPipeline pipe = VK_NULL_HANDLE;
    if (const auto it = clear_pipelines_.find(ckey); it != clear_pipelines_.end()) {
        pipe = it->second;
    } else {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
        uint32_t stage_cnt = 0;
        stages[stage_cnt].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[stage_cnt].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[stage_cnt].module = clear_vs_module_;
        stages[stage_cnt].pName = "main";
        ++stage_cnt;
        if (write_color) {
            stages[stage_cnt].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[stage_cnt].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[stage_cnt].module = clear_fs_modules_[color_index];
            stages[stage_cnt].pName = "main";
            ++stage_cnt;
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = sample_count(ckey.samples);
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        if (ckey.has_depth) {
            ds.depthTestEnable = write_depth ? VK_TRUE : VK_FALSE;
            ds.depthWriteEnable = write_depth ? VK_TRUE : VK_FALSE;
            ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
            ds.stencilTestEnable = write_stencil ? VK_TRUE : VK_FALSE;
            if (write_stencil) {
                VkStencilOpState st{};
                st.failOp = VK_STENCIL_OP_REPLACE;
                st.passOp = VK_STENCIL_OP_REPLACE;
                st.depthFailOp = VK_STENCIL_OP_REPLACE;
                st.compareOp = VK_COMPARE_OP_ALWAYS;
                st.compareMask = 0xffu;
                st.writeMask = 0xffu;
                st.reference = 0u;
                ds.front = ds.back = st;
            }
        }
        std::array<VkPipelineColorBlendAttachmentState, 8> blends{};
        for (uint32_t i = 0; i < active_color_count_; ++i) {
            blends[i].colorWriteMask = (write_color && static_cast<int32_t>(i) == color_index)
                ? static_cast<VkColorComponentFlags>(color_mask & 0xfu) : 0u;
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = active_color_count_;
        cb.pAttachments = active_color_count_ ? blends.data() : nullptr;
        constexpr VkDynamicState dyn_states[] = {
            VK_DYNAMIC_STATE_VIEWPORT,
            VK_DYNAMIC_STATE_SCISSOR,
            VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        };
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = static_cast<uint32_t>(std::size(dyn_states));
        dyn.pDynamicStates = dyn_states;

        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pci.stageCount = stage_cnt;
        pci.pStages = stages.data();
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pDepthStencilState = ckey.has_depth ? &ds : nullptr;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dyn;
        pci.layout = clear_pipe_layout_;
        pci.renderPass = get_or_create_render_pass(active_pipeline_pass_);
        std::unique_lock driver_lock(pipeline_driver_mutex_, std::defer_lock);
        enter_pipeline_driver(driver_lock, 0);
        vk_check(vkCreateGraphicsPipelines(device_, shader_lib_.pipeline_cache(), 1, &pci, nullptr, &pipe),
                 "create partial clear pipeline", &device_lost_);
        clear_pipelines_.emplace(ckey, pipe);
    }

    if (occ_active_ && active_slot_ && active_slot_->occ_pool) {
        vkCmdEndQuery(cmd, active_slot_->occ_pool, occ_cur_query_);
        occ_active_ = false;
        occ_pending_queries_.push_back(occ_cur_query_);
    }

    ClearPushConstants pc{};
    if (rgba) std::memcpy(pc.rgba, rgba, sizeof pc.rgba);
    pc.depth = depth;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdPushConstants(cmd, clear_pipe_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof pc, &pc);
    VkViewport full_vp{0.0f, 0.0f,
                       static_cast<float>(active_rt_extent_.width),
                       static_cast<float>(active_rt_extent_.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &full_vp);
    vkCmdSetScissor(cmd, 0, 1, &rect);
    if (write_stencil) {
        vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_mask);
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_ref);
    }
    vkCmdDraw(cmd, 3, 1, 0, 0);

    last_bound_pipe_ = VK_NULL_HANDLE;
    last_bound_gfx_dset_ = VK_NULL_HANDLE;
    last_bound_gfx_layout_ = VK_NULL_HANDLE;
    last_bound_dyn_count_ = 0;
    invalidate_desc_fastpath();
    dyn_valid_ = false;
    dyn_alpha_valid_ = false;
    dyn_depth_valid_ = false;
    dyn_color_valid_ = false;
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    dyn_vin_valid_ = false;
#endif
    apply_viewport_and_scissor(cmd);
    dyn_vp_dirty_ = false;
}

const char *VulkanNvnEngine::cb_clear_color(VkCommandBuffer cmd, const p_clear_color *clear) {
    if (const char *err = ensure_render_pass(cmd)) return err;
    if (clear->index < 0 || static_cast<uint32_t>(clear->index) >= active_color_count_) return nullptr;
    VkClearAttachment att{};
    att.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    att.colorAttachment = static_cast<uint32_t>(clear->index);
    std::memcpy(att.clearValue.color.float32, clear->rgba, sizeof clear->rgba);
    VkClearRect rect{};
    rect.rect = scissor_custom_ ? scissor_ : VkRect2D{{0, 0}, active_rt_extent_};
    if (scissor_custom_ && current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        const int32_t fy = static_cast<int32_t>(active_rt_extent_.height) - rect.rect.offset.y - static_cast<int32_t>(rect.rect.extent.height);
        rect.rect.offset.y = std::max(0, fy);
    }
    // Clamp clear rect to active render-target extent (Vulkan forbids clearing outside renderArea).
    const int32_t rx0 = std::clamp<int32_t>(rect.rect.offset.x, 0, static_cast<int32_t>(active_rt_extent_.width));
    const int32_t ry0 = std::clamp<int32_t>(rect.rect.offset.y, 0, static_cast<int32_t>(active_rt_extent_.height));
    const int32_t rx1 = std::clamp<int32_t>(rect.rect.offset.x + static_cast<int32_t>(rect.rect.extent.width), rx0, static_cast<int32_t>(active_rt_extent_.width));
    const int32_t ry1 = std::clamp<int32_t>(rect.rect.offset.y + static_cast<int32_t>(rect.rect.extent.height), ry0, static_cast<int32_t>(active_rt_extent_.height));
    rect.rect = {{rx0, ry0}, {static_cast<uint32_t>(rx1 - rx0), static_cast<uint32_t>(ry1 - ry0)}};
    rect.layerCount = active_rt_layers_;
    const uint8_t mask4 = static_cast<uint8_t>(clear->mask & 0xfu);
    if (mask4 == 0 || rect.rect.extent.width == 0 || rect.rect.extent.height == 0) return nullptr;
    if (passdump_active_) {
        std::cerr << "[PD] CLEAR_COLOR idx=" << clear->index << " mask=0x" << std::hex << clear->mask << std::dec
                  << " rgba=(" << clear->rgba[0] << "," << clear->rgba[1] << "," << clear->rgba[2] << "," << clear->rgba[3] << ")"
                  << " rect=(" << rect.rect.offset.x << "," << rect.rect.offset.y << "," << rect.rect.extent.width << "x" << rect.rect.extent.height << ")\n";
    }
    if (mask4 == 0xfu) {
        vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
    } else {
        draw_partial_clear(cmd, rect.rect, clear->index, mask4, clear->rgba, false, 0.0f, false, 0, 0);
    }
    written_linear_colors_ |= linear_color_mask_ & (1u << clear->index);
    if (clear->index >= 0 && static_cast<uint32_t>(clear->index) < active_color_count_ && active_color_[clear->index])
        ++active_color_[clear->index]->write_epoch;
    ++gpu_work_epoch_;
    return nullptr;
}

void VulkanNvnEngine::clear_depth_with_load_op(VkCommandBuffer cmd, const VkRect2D &rect,
                                               VkImageAspectFlags aspects, VkClearDepthStencilValue value) {
    // AMD's Windows driver can fault while recording vkCmdClearAttachments for
    // depth/stencil. A depth-only pass clears the same scissor and layers through load ops.
    end_render_pass(cmd);
    transition_image(cmd, *active_depth_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

    RenderPassKey pass{};
    pass.depth_format = active_depth_format_;
    pass.samples = active_depth_->samples;
    pass.depth_clear_aspects = static_cast<uint8_t>(aspects);

    FramebufferKey fb{};
    fb.pass = get_or_create_render_pass(pass);
    fb.count = 1;
    // A depth target the game binds without an explicit view keeps its own default view.
    fb.views[0] = active_depth_view_ ? active_depth_view_ : active_depth_->view;
    fb.width = active_rt_extent_.width;
    fb.height = active_rt_extent_.height;
    fb.layers = active_rt_layers_;

    VkClearValue clear{};
    clear.depthStencil = value;
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = fb.pass;
    begin.framebuffer = get_or_create_framebuffer(fb);
    begin.renderArea = rect;
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(cmd);
    ++acc_passes_;
}

const char *VulkanNvnEngine::cb_clear_ds(VkCommandBuffer cmd, const p_clear_ds *clear) {
    if (!active_depth_) return nullptr;
    const bool clear_d = clear->depth_mask != 0 && (active_depth_->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
    const uint8_t smask = static_cast<uint8_t>(clear->stencil_mask & 0xffu);
    const bool clear_s = smask != 0 && (active_depth_->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    if (!clear_d && !clear_s) return nullptr;
    VkClearRect rect{};
    rect.rect = scissor_custom_ ? scissor_ : VkRect2D{{0, 0}, active_rt_extent_};
    if (scissor_custom_ && current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        const int32_t fy = static_cast<int32_t>(active_rt_extent_.height) - rect.rect.offset.y - static_cast<int32_t>(rect.rect.extent.height);
        rect.rect.offset.y = std::max(0, fy);
    }
    const int32_t rx0 = std::clamp<int32_t>(rect.rect.offset.x, 0, static_cast<int32_t>(active_rt_extent_.width));
    const int32_t ry0 = std::clamp<int32_t>(rect.rect.offset.y, 0, static_cast<int32_t>(active_rt_extent_.height));
    const int32_t rx1 = std::clamp<int32_t>(rect.rect.offset.x + static_cast<int32_t>(rect.rect.extent.width), rx0, static_cast<int32_t>(active_rt_extent_.width));
    const int32_t ry1 = std::clamp<int32_t>(rect.rect.offset.y + static_cast<int32_t>(rect.rect.extent.height), ry0, static_cast<int32_t>(active_rt_extent_.height));
    rect.rect = {{rx0, ry0}, {static_cast<uint32_t>(rx1 - rx0), static_cast<uint32_t>(ry1 - ry0)}};
    rect.layerCount = active_rt_layers_;
    if (rect.rect.extent.width == 0 || rect.rect.extent.height == 0) return nullptr;
    if (passdump_active_) {
        std::cerr << "[PD] CLEAR_DS d=" << clear->depth << "(m=" << clear->depth_mask << ") s=" << clear->stencil
                  << "(m=0x" << std::hex << clear->stencil_mask << std::dec << ")"
                  << " rect=(" << rect.rect.offset.x << "," << rect.rect.offset.y << "," << rect.rect.extent.width << "x" << rect.rect.extent.height << ")\n";
    }
    const bool full_aspect_clear = !clear_s || smask == 0xffu;
    const VkImageAspectFlags aspects = (clear_d ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) |
        (clear_s ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
    // AMD's Windows driver faults at one address while recording a depth or stencil clear, reached
    // both through vkCmdClearAttachments and through a clear-only render pass (the load-op path).
    // The engine's draw-based clear is the third way, the one a partial stencil mask already takes:
    // it records ordinary draw state, which every other command in the same submission uses without
    // faulting. `DM_PC_DEPTH_LOAD_CLEAR=1` asks for the load-op pass on AMD Windows for comparison,
    // `DM_PC_NO_CLEAR_DRAW=1` asks for vkCmdClearAttachments there instead.
    const char *load_clear_env = std::getenv("DM_PC_DEPTH_LOAD_CLEAR");
    const bool clear_draw = amd_clear_draw_ && !load_clear_env && !std::getenv("DM_PC_NO_CLEAR_DRAW");
    const bool want_load_op = use_depth_load_clear_ && (!amd_clear_draw_ || load_clear_env);
    if (want_load_op && full_aspect_clear && !clear_draw) {
        clear_depth_with_load_op(cmd, rect.rect, aspects, {clear->depth, static_cast<uint32_t>(clear->stencil)});
        ++active_depth_->write_epoch;
        ++gpu_work_epoch_;
        return nullptr;
    }

    if (active_depth_read_only_) {
        end_render_pass(cmd);
        active_depth_read_only_ = false;
    }
    if (const char *err = ensure_render_pass(cmd)) return err;
    if (full_aspect_clear && !clear_draw) {
        VkClearAttachment att{};
        att.aspectMask = aspects;
        att.clearValue.depthStencil = {clear->depth, static_cast<uint32_t>(clear->stencil)};
        vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
    } else {
        // A partial stencil mask always took the draw path, and with the clear-draw rule the
        // full-aspect clear takes it too. The draw writes the depth value with the stencil write
        // mask as NVN's clear does: bits the mask holds get the value, the others keep theirs.
        draw_partial_clear(cmd, rect.rect, -1, 0, nullptr, clear_d, clear->depth,
                           clear_s, clear->stencil & 0xffu, smask);
    }
    ++active_depth_->write_epoch;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_set_viewports(VkCommandBuffer cmd, const p_viewports *vp) {
    if (vp->n > 0 && vp->first == 0) {
        vp_x_ = vp->v[0][0];
        vp_y_ = vp->v[0][1];
        vp_w_ = vp->v[0][2];
        vp_h_ = vp->v[0][3];
        vp_custom_ = true;
        if (vp->origin > 0) current_origin_ = static_cast<uint32_t>(vp->origin - 1);
        dyn_vp_dirty_ = true;
        if (in_render_pass_) { apply_viewport_and_scissor(cmd); dyn_vp_dirty_ = false; }
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_set_scissor(VkCommandBuffer cmd, const p_scissor *sc) {
    if (sc->w >= 0 && sc->h >= 0) {
        scissor_ = {{std::max(0, sc->x), std::max(0, sc->y)}, {static_cast<uint32_t>(sc->w), static_cast<uint32_t>(sc->h)}};
        scissor_custom_ = true;
        dyn_vp_dirty_ = true;
        if (in_render_pass_) { apply_viewport_and_scissor(cmd); dyn_vp_dirty_ = false; }
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_set_depth_range(VkCommandBuffer cmd, const p_depth_range *dr) {
    depth_near_ = dr->n;
    depth_far_ = dr->f;
    dyn_vp_dirty_ = true;
    if (in_render_pass_) { apply_viewport_and_scissor(cmd); dyn_vp_dirty_ = false; }
    return nullptr;
}

const char *VulkanNvnEngine::cb_update_ub(VkCommandBuffer cmd, uint64_t dst_addr, const void *data, uint64_t size) {
    if (!size) return nullptr;
    (void)cmd;
    // Longshot RX_VK_UB_SNAPSHOT: record inline UBO update in the page-indexed shadow without
    // breaking the active render pass or stalling the GPU pipeline. UBO draws read the snapshot
    // directly from the staging ring; non-UBO consumers & submit end flush to the real pool buffer.
    const size_t data_off = pending_ub_data_.size();
    const auto *source = static_cast<const uint8_t *>(data);
    pending_ub_data_.insert(pending_ub_data_.end(), source, source + size);
    const size_t idx = pending_ub_updates_.size();
    pending_ub_updates_.push_back({dst_addr, size, data_off, false});
    const uint64_t p0 = dst_addr >> 12;
    const uint64_t p1 = (dst_addr + size - 1) >> 12;
    if (p0 < dirty_ub_min_page_) dirty_ub_min_page_ = p0;
    if (p1 > dirty_ub_max_page_) dirty_ub_max_page_ = p1;
    for (uint64_t p = p0; p <= p1; ++p) {
        const uint32_t bucket_id = ub_page_insert(p);
        auto &b = ub_page_buckets_[bucket_id];
        ++b.gen;
        b.idxs.push_back(idx);
    }
    ++ub_shadow_gen_;
    ++pending_unflushed_ubs_;
    ++acc_ub_updates_;
    return nullptr;
}

uint64_t VulkanNvnEngine::cpu_readback_address(uint64_t addr, uint64_t size, const char *operation) {
    const bool trace = readback_trace_start_ && submit_epoch_ >= readback_trace_start_ && readback_trace_count_ < 128;
    if (!active_slot_ || (!trace && !non_imported_cpu_pools_.load(std::memory_order_acquire))) return 0;
    VkDeviceSize offset = 0, available = 0;
    const auto *pool = find_buffer_pool(addr, offset, available);
    if (!pool || size > available || (pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) return 0;
    const auto backing = horizon_.virtual_memory.contiguous_backing(addr, size);
    if (trace) {
        ++readback_trace_count_;
        std::cerr << "[PC Vulkan] readback " << operation << " submit=" << submit_epoch_
                  << " ticket=" << active_submit_ticket_ << " dst=0x" << std::hex << addr
                  << " backing=0x" << backing << std::dec << " bytes=" << size
                  << " imported=" << pool->host_imported << '\n';
    }
    return pool->host_imported ? 0 : backing;
}

const char *VulkanNvnEngine::cb_copy_b2b(VkCommandBuffer cmd, uint64_t src_addr, uint64_t dst_addr, uint64_t size) {
    if (!size) return nullptr;
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    pc_nvn_buffer src{}, dst{};
    // Resolve the destination first. It can demote the mirror for a pool shared with the source.
    resolve_guest_buffer(dst_addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    resolve_guest_buffer(src_addr, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src);
    if (!src.buffer || !dst.buffer || size > src.available || size > dst.available) return nullptr;
    invalidate_known_counters(dst_addr, size);
    VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    pre.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    pre.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &pre, 0, nullptr, 0, nullptr);
    VkBufferCopy copy{src.offset, dst.offset, size};
    vkCmdCopyBuffer(cmd, src.buffer, dst.buffer, 1, &copy);
    if (const auto backing = cpu_readback_address(dst_addr, size, "buffer copy")) {
        // Snapshot this write in command order. A later submission can reuse the GPU destination.
        VkBuffer staging = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        uint8_t *bytes = nullptr;
        if (!allocate_staging(*active_slot_, size, 16, staging, offset, bytes))
            return "Could not allocate NVN buffer readback staging";
        const VkBufferCopy readback{src.offset, offset, size};
        vkCmdCopyBuffer(cmd, src.buffer, staging, 1, &readback);
        active_slot_->linear_readbacks.push_back({bytes, backing, size, size, 1});
    }
    VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    post.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                         VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                         VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &post, 0, nullptr, 0, nullptr);
    if (!dirty_ub_pages_.empty()) {
        // The page gen only exists to invalidate cached snapshots of that page: the writes just
        // landed in the real buffer, so a later snapshot must read guest memory again.
        const uint64_t p0 = dst_addr >> 12;
        const uint64_t p1 = (dst_addr + size - 1) >> 12;
        for (uint64_t p = p0; p <= p1; ++p) {
            const uint32_t bid = ub_page_lookup(p);
            if (bid != UINT32_MAX) ++ub_page_buckets_[bid].gen;
        }
    }
    // Drop the staging references (they belong to this submission's ring) but keep each entry's CPU
    // shadow allocation: the next run of draws patches it instead of re-reading guest memory.
    for (auto &se : ub_snap_cache_) {
        se.buf = VK_NULL_HANDLE;
        se.off = 0;
        se.gen = 0;
        se.epoch = 0;
        se.key = 0;
        se.ready = false;
        se.applied_through = 0;
        se.flush_gen = 0;
    }
    ++ub_shadow_gen_;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::describe_buffer_image_copy(const CachedTexture &ct, uint32_t target,
                                                        const p_copy_b2t &cp, const p_copy_strides *strides,
                                                        const pc_nvn_buffer &buffer, BufferImageCopy &copy) {
    const auto &fmt = nvk::format(ct.nvn_format);
    const bool decoded_astc = fmt.kind == FmtKind::Astc &&
        (ct.vk_format == VK_FORMAT_R8G8B8A8_UNORM || ct.vk_format == VK_FORMAT_R8G8B8A8_SRGB);
    if (!fmt.bytes || ct.samples > 1 || decoded_astc)
        return "Unsupported NVN buffer-image copy format or sample count";

    const bool is_3d = target == NVN_TEXTURE_TARGET_3D;
    const uint32_t mip = (cp.has_view && cp.view.set_levels) ? cp.view.base_level : 0u;
    const uint32_t base_layer = (cp.has_view && cp.view.set_layers) ? cp.view.min_layer : 0u;
    if (mip >= ct.levels || cp.r.xoffset < 0 || cp.r.yoffset < 0 || cp.r.zoffset < 0)
        return "Invalid NVN buffer-image copy offset or mip";

    const uint32_t mip_width = std::max(1u, ct.width >> mip);
    const uint32_t mip_height = std::max(1u, ct.height >> mip);
    const uint32_t slice_count = is_3d ? std::max(1u, ct.depth >> mip) : ct.layers;
    const uint64_t first_slice = uint64_t(base_layer) + static_cast<uint32_t>(cp.r.zoffset);
    copy.slices = static_cast<uint32_t>(std::max(1, cp.r.depth));
    const uint32_t width = static_cast<uint32_t>(std::max(1, cp.r.width));
    const uint32_t height = static_cast<uint32_t>(std::max(1, cp.r.height));
    const auto x = static_cast<uint32_t>(cp.r.xoffset);
    const auto y = static_cast<uint32_t>(cp.r.yoffset);
    if (x >= mip_width || y >= mip_height || width > mip_width - x || height > mip_height - y ||
        first_slice >= slice_count || copy.slices > slice_count - first_slice ||
        x % fmt.block_w || y % fmt.block_h ||
        (width % fmt.block_w && width != mip_width - x) ||
        (height % fmt.block_h && height != mip_height - y))
        return "NVN buffer-image copy exceeds the image subresource or breaks texel block alignment";

    auto &region = copy.region;
    region.bufferOffset = buffer.offset;
    const bool want_stencil = (cp.has_view && cp.view.set_dsmode) ? (cp.view.dsmode != 0) : (ct.stencil != 0);
    const auto aspect = (want_stencil && (ct.aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
        ? VK_IMAGE_ASPECT_STENCIL_BIT
        : ((ct.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : ct.aspect);
    region.imageSubresource = {aspect, mip, is_3d ? 0u : static_cast<uint32_t>(first_slice),
                               is_3d ? 1u : copy.slices};
    region.imageOffset = {cp.r.xoffset, cp.r.yoffset, is_3d ? static_cast<int32_t>(first_slice) : 0};
    region.imageExtent = {width, height, is_3d ? copy.slices : 1u};

    copy.texel_bytes = aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? 1u :
        (ct.vk_format == VK_FORMAT_D32_SFLOAT_S8_UINT ? 4u : fmt.bytes);
    copy.rows = (height + fmt.block_h - 1) / fmt.block_h;
    copy.row_bytes = VkDeviceSize((width + fmt.block_w - 1) / fmt.block_w) * copy.texel_bytes;
    copy.row_pitch = strides && strides->row > 0 ? VkDeviceSize(strides->row) : copy.row_bytes;
    if (copy.row_pitch < copy.row_bytes || copy.row_pitch % copy.texel_bytes || copy.row_pitch > INT32_MAX ||
        buffer.offset % (aspect == VK_IMAGE_ASPECT_COLOR_BIT ? copy.texel_bytes : 4u) ||
        copy.row_pitch / copy.texel_bytes > UINT32_MAX / fmt.block_w)
        return "Invalid NVN buffer-image copy row pitch or buffer offset";

    const VkDeviceSize min_slice_pitch = copy.row_pitch * copy.rows;
    copy.slice_pitch = strides && strides->image > 0 ? VkDeviceSize(strides->image) : min_slice_pitch;
    if (copy.slices > 1 && (copy.slice_pitch < min_slice_pitch || copy.slice_pitch % copy.row_pitch ||
                           copy.slice_pitch / copy.row_pitch > UINT32_MAX / fmt.block_h))
        return "Invalid NVN buffer-image copy slice pitch";
    const VkDeviceSize last_slice_bytes = copy.row_pitch * (copy.rows - 1) + copy.row_bytes;
    if (last_slice_bytes > buffer.available ||
        (copy.slices > 1 && copy.slice_pitch > (buffer.available - last_slice_bytes) / (copy.slices - 1)))
        return "NVN buffer-image copy exceeds the buffer range";

    if (copy.row_pitch != copy.row_bytes)
        region.bufferRowLength = static_cast<uint32_t>(copy.row_pitch / copy.texel_bytes) * fmt.block_w;
    if (copy.slices > 1 && copy.slice_pitch != min_slice_pitch)
        region.bufferImageHeight = static_cast<uint32_t>(copy.slice_pitch / copy.row_pitch) * fmt.block_h;
    copy.span = last_slice_bytes + copy.slice_pitch * (copy.slices - 1);
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_b2t(VkCommandBuffer cmd, const p_copy_b2t *cp,
                                         const void *tex_snap, const p_copy_strides *strides) {
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    pc_aot::NvnTexture tex{};
    std::memcpy(&tex, tex_snap, sizeof tex);
    auto *ct = get_or_create_texture(tex, false, cmd);
    if (!ct) return nullptr;
    pc_nvn_buffer src{};
    resolve_guest_buffer(cp->src, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src);
    if (!src.buffer) return nullptr;
    BufferImageCopy copy{};
    if (const auto *error = describe_buffer_image_copy(*ct, tex.state.description.target, *cp, strides, src, copy))
        return error;
    watch_tex("b2t", ct->guest_address, ct->width, ct->height,
              copy.region.imageExtent.width, copy.region.imageExtent.height);
    // Prior GPU writes to either copy resource can be in this same transfer layout.
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &before, 0, nullptr, 0, nullptr);
    transition_image(cmd, *ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const auto &region = copy.region;
    const auto layers = region.imageSubresource.layerCount;
    const bool bc = ct->vk_format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && ct->vk_format <= VK_FORMAT_BC7_SRGB_BLOCK;
    if (amd_split_bc_uploads_ && bc && layers > 1 && ((region.imageExtent.width | region.imageExtent.height) & 3u)) {
        // Longshot #2228: AMD's multi-layer path drops the partial BC blocks at mip edges.
        std::array<VkBufferImageCopy, 8> batch;
        for (uint32_t first = 0; first < layers;) {
            const auto count = std::min(static_cast<uint32_t>(batch.size()), layers - first);
            for (uint32_t i = 0; i < count; ++i) {
                const auto layer = first + i;
                auto &single = batch[i];
                single = region;
                single.bufferOffset += copy.slice_pitch * layer;
                single.bufferImageHeight = 0;
                single.imageSubresource.baseArrayLayer += layer;
                single.imageSubresource.layerCount = 1;
            }
            gpu_marker(cmd, "b2t");
    vkCmdCopyBufferToImage(cmd, src.buffer, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, batch.data());
            first += count;
        }
    } else {
        gpu_marker(cmd, "b2t");
    vkCmdCopyBufferToImage(cmd, src.buffer, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    ct->uploaded = true;
    ct->guest_sourced = false;
    ++ct->write_epoch;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_t2b(VkCommandBuffer cmd, const p_copy_b2t *cp,
                                         const void *tex_snap, const p_copy_strides *strides) {
    end_render_pass(cmd);
    pc_aot::NvnTexture tex{};
    std::memcpy(&tex, tex_snap, sizeof tex);
    auto *ct = get_or_create_texture(tex, true, cmd);
    if (!ct) return nullptr;
    pc_nvn_buffer dst{};
    resolve_guest_buffer(cp->src, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!dst.buffer) return nullptr;
    BufferImageCopy copy{};
    if (const auto *error = describe_buffer_image_copy(*ct, tex.state.description.target, *cp, strides, dst, copy))
        return error;
    auto &region = copy.region;
    transition_image(cmd, *ct, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferMemoryBarrier before{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    before.buffer = dst.buffer;
    before.offset = dst.offset;
    before.size = copy.span;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &before, 0, nullptr);
    gpu_marker(cmd, "t2b");
    vkCmdCopyImageToBuffer(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.buffer, 1, &region);

    if (const auto backing = cpu_readback_address(cp->src, copy.span, "texture copy")) {
        // Snapshot the GPU result for host reads at fence completion. Reusing
        // pool.gpu.mapped here would let a later submission overwrite the result.
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize staging_offset = 0;
        uint8_t *pixels = nullptr;
        const VkDeviceSize tight_slice = copy.row_bytes * copy.rows;
        const VkDeviceSize alignment = region.imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT ? copy.texel_bytes : 4u;
        if (!allocate_staging(*active_slot_, tight_slice * copy.slices + alignment - 1, 16,
                              buffer, staging_offset, pixels))
            return "Could not allocate NVN texture readback staging";
        const VkDeviceSize pad = (alignment - staging_offset % alignment) % alignment;
        region.bufferOffset = staging_offset + pad;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        vkCmdCopyImageToBuffer(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
        for (uint32_t i = 0; i < copy.slices; ++i) {
            active_slot_->linear_readbacks.push_back({pixels + pad + tight_slice * i,
                backing + copy.slice_pitch * i, copy.row_pitch, copy.row_bytes, copy.rows});
        }
    }
    if (passdump_active_)
        std::cerr << "[PD] COPY_T2B src=0x" << std::hex << ct->guest_address << " dst=0x" << cp->src
                  << std::dec << " row=" << copy.row_pitch << " slice=" << copy.slice_pitch
                  << " bytes=" << copy.span << '\n';
    // DM_PC_TRACE_T2B=1 names every texture-to-buffer readback. The ink-state query the CPU makes
    // travels this way, so a wrong or unanswered one shows here with the surface it came from.
    static const bool t2b_trace = std::getenv("DM_PC_TRACE_T2B") != nullptr;
    if (t2b_trace && copy.span < 8192 && t2b_trace_count_++ < 4000) {
        std::cerr << "[T2B] tex=0x" << std::hex << ct->guest_address << std::dec
                  << " " << ct->width << 'x' << ct->height << " fmt=" << int(ct->vk_format)
                  << " region=(" << cp->r.xoffset << ',' << cp->r.yoffset << ' ' << cp->r.width << 'x'
                  << cp->r.height << ") dst=0x" << std::hex << cp->src << std::dec
                  << " span=" << copy.span << " row=" << copy.row_pitch << " mip="
                  << (int)region.imageSubresource.mipLevel << '\n';
    }
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                       VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                       VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_t2t(VkCommandBuffer cmd, const p_copy_t2t *cp,
                                         const void *src_snap, const void *dst_snap) {
    end_render_pass(cmd);
    pc_aot::NvnTexture st{}, dt{};
    std::memcpy(&st, src_snap, sizeof st);
    std::memcpy(&dt, dst_snap, sizeof dt);
    auto *src = get_or_create_texture(st, true, cmd);
    auto *dst = get_or_create_texture(dt, false, cmd);
    if (!src || !dst) return nullptr;
    transition_image(cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition_image(cmd, *dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const uint32_t smip = (cp->has_sv && cp->sv.set_levels) ? std::min<uint32_t>(cp->sv.base_level, src->levels - 1) : 0u;
    const uint32_t dmip = (cp->has_dv && cp->dv.set_levels) ? std::min<uint32_t>(cp->dv.base_level, dst->levels - 1) : 0u;
    const bool s3d = st.state.description.target == NVN_TEXTURE_TARGET_3D;
    const bool d3d = dt.state.description.target == NVN_TEXTURE_TARGET_3D;
    const uint32_t sv_min = (cp->has_sv && cp->sv.set_layers) ? cp->sv.min_layer : 0u;
    const uint32_t dv_min = (cp->has_dv && cp->dv.set_layers) ? cp->dv.min_layer : 0u;
    const uint32_t smip_depth = s3d ? std::max(1u, src->depth >> smip) : 1u;
    const uint32_t dmip_depth = d3d ? std::max(1u, dst->depth >> dmip) : 1u;
    // The guest's rectangle can reach past the mip level, and a copy region outside an image is an
    // out-of-bounds GPU write: NVIDIA's hardware clamps it, AMD's driver writes where it is told,
    // and a fault address just past an image allocation is exactly what that produces. Clamp both
    // sides to their mip level before anything is recorded.
    const int32_t smip_w = static_cast<int32_t>(std::max(1u, src->width >> smip));
    const int32_t smip_h = static_cast<int32_t>(std::max(1u, src->height >> smip));
    const int32_t dmip_w = static_cast<int32_t>(std::max(1u, dst->width >> dmip));
    const int32_t dmip_h = static_cast<int32_t>(std::max(1u, dst->height >> dmip));
    auto clamp_rect = [](int32_t x, int32_t y, int32_t w, int32_t h, int32_t mw, int32_t mh,
                         int32_t &ox, int32_t &oy, int32_t &ow, int32_t &oh) {
        ox = std::clamp<int32_t>(x, 0, mw);
        oy = std::clamp<int32_t>(y, 0, mh);
        const int32_t x1 = std::clamp<int32_t>(x + std::max<int32_t>(0, w), ox, mw);
        const int32_t y1 = std::clamp<int32_t>(y + std::max<int32_t>(0, h), oy, mh);
        ow = x1 - ox;
        oh = y1 - oy;
    };
    int32_t sx = 0, sy = 0, sw = 0, sh = 0, dx = 0, dy = 0, dw = 0, dh = 0;
    clamp_rect(cp->sr.xoffset, cp->sr.yoffset, cp->sr.width, cp->sr.height, smip_w, smip_h, sx, sy, sw, sh);
    clamp_rect(cp->dr.xoffset, cp->dr.yoffset, cp->dr.width, cp->dr.height, dmip_w, dmip_h, dx, dy, dw, dh);
    if (!sw || !sh || !dw || !dh) return nullptr;
    watch_tex("t2t dst", dst->guest_address, dst->width, dst->height, dw, dh);
    const int32_t sz_off = s3d ? static_cast<int32_t>(std::min<uint32_t>(sv_min + static_cast<uint32_t>(std::max(0, cp->sr.zoffset)), smip_depth - 1)) : 0;
    const int32_t dz_off = d3d ? static_cast<int32_t>(std::min<uint32_t>(dv_min + static_cast<uint32_t>(std::max(0, cp->dr.zoffset)), dmip_depth - 1)) : 0;
    const uint32_t sl_base = s3d ? 0u : std::min<uint32_t>(sv_min + static_cast<uint32_t>(std::max(0, cp->sr.zoffset)), src->layers - 1);
    const uint32_t dl_base = d3d ? 0u : std::min<uint32_t>(dv_min + static_cast<uint32_t>(std::max(0, cp->dr.zoffset)), dst->layers - 1);
    const uint32_t layer_cnt = (s3d || d3d) ? 1u : std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->sr.depth)),
                                                                       std::min(src->layers - sl_base, dst->layers - dl_base));
    const bool mirror_y = (cp->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) != 0;
    if (passdump_active_) {
        std::cerr << "[PD] COPY_T2T src=0x" << std::hex << src->guest_address << "(f" << std::dec << int(src->vk_format)
                  << ") dst=0x" << std::hex << dst->guest_address << "(f" << std::dec << int(dst->vk_format)
                  << ") sr=(" << cp->sr.xoffset << "," << cp->sr.yoffset << "," << cp->sr.width << "x" << cp->sr.height
                  << ") dr=(" << cp->dr.xoffset << "," << cp->dr.yoffset << "," << cp->dr.width << "x" << cp->dr.height
                  << ") fl=0x" << std::hex << cp->flags << std::dec << "\n";
    }
    // A resolve is only legal from a multisampled source into a single-sample destination of the
    // same format and extent. The game's downsample command asks for a resolve whatever the
    // samples are, and a resolve of a single-sample image is invalid usage that AMD's driver
    // answers with a write wherever it lands (a GPU fault past the destination). Anything else
    // becomes a copy or a scaled blit, which is what a downsample of a plain image means.
    const bool resolve_legal = (cp->flags & DM_COPY_RESOLVE) && src->samples > 1 && dst->samples == 1 &&
                               src->vk_format == dst->vk_format && sw == dw && sh == dh;
    if ((cp->flags & DM_COPY_RESOLVE) && !resolve_legal) {
        static std::atomic<uint32_t> resolve_warns{0};
        if (resolve_warns.fetch_add(1, std::memory_order_relaxed) < 4)
            std::cerr << "[PC Vulkan] downsample of " << src->width << 'x' << src->height << " samples="
                      << src->samples << " into " << dst->width << 'x' << dst->height << " samples="
                      << dst->samples << " is not a resolve; copied instead\n";
    }
    if (resolve_legal) {
        VkImageResolve r{};
        r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, smip, sl_base, layer_cnt};
        r.srcOffset = {sx, sy, 0};
        r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dmip, dl_base, layer_cnt};
        r.dstOffset = {dx, dy, 0};
        r.extent = {static_cast<uint32_t>(std::max(1, std::min(sw, dw))),
                    static_cast<uint32_t>(std::max(1, std::min(sh, dh))), 1};
        gpu_marker(cmd, "resolve");
    vkCmdResolveImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    } else if (!mirror_y && sw == dw && sh == dh &&
               src->vk_format == dst->vk_format && src->aspect == dst->aspect) {
        VkImageCopy c{};
        c.srcSubresource = {src->aspect, smip, sl_base, layer_cnt};
        c.srcOffset = {sx, sy, sz_off};
        c.dstSubresource = {dst->aspect, dmip, dl_base, layer_cnt};
        c.dstOffset = {dx, dy, dz_off};
        c.extent = {static_cast<uint32_t>(std::max(1, sw)),
                    static_cast<uint32_t>(std::max(1, sh)),
                    (s3d && d3d) ? std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->sr.depth)),
                                                      std::min(smip_depth - static_cast<uint32_t>(sz_off),
                                                               dmip_depth - static_cast<uint32_t>(dz_off))) : 1u};
        gpu_marker(cmd, "copy_image");
    vkCmdCopyImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    } else {
        const VkImageAspectFlags blit_aspect = (src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        // Vulkan advertises blitting per format. A depth or stencil aspect a driver does not blit
        // (RADV blits no D32_SFLOAT_S8_UINT) would leave the destination's bytes undefined, so the
        // copy is refused and named instead.
        if (blit_aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) {
            const VkFormatProperties sp = cached_format_props(src->vk_format);
            const VkFormatProperties dp = cached_format_props(dst->vk_format);
            if (!(sp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
                !(dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
                static std::atomic<uint32_t> blit_warns{0};
                if (blit_warns.fetch_add(1, std::memory_order_relaxed) < 4)
                    std::cerr << "[RED] PC Vulkan blit of depth/stencil format " << src->vk_format
                              << " into " << dst->vk_format << " is unsupported on this device; the copy is left out\n";
                return nullptr;
            }
        }
        VkImageBlit b{};
        b.srcSubresource = {blit_aspect, smip, sl_base, layer_cnt};
        b.srcOffsets[0] = {sx, sy, sz_off};
        b.srcOffsets[1] = {sx + sw, sy + sh,
                           s3d ? sz_off + static_cast<int32_t>(std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->sr.depth)), smip_depth - static_cast<uint32_t>(sz_off))) : 1};
        b.dstSubresource = {blit_aspect, dmip, dl_base, layer_cnt};
        const int32_t dy0 = mirror_y ? (dy + dh) : dy;
        const int32_t dy1 = mirror_y ? dy : (dy + dh);
        b.dstOffsets[0] = {dx, dy0, dz_off};
        b.dstOffsets[1] = {dx + dw, dy1,
                           d3d ? dz_off + static_cast<int32_t>(std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->dr.depth)), dmip_depth - static_cast<uint32_t>(dz_off))) : 1};
        const VkFilter flt = (blit_aspect == VK_IMAGE_ASPECT_COLOR_BIT && (cp->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT))
            ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        gpu_marker(cmd, "blit t2t");
        vkCmdBlitImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, flt);
    }
    dst->uploaded = true;
    dst->guest_sourced = false;
    ++dst->write_epoch;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_buf(VkCommandBuffer cmd, const p_clear_buf *cb) {
    const uint64_t fill_sz = cb->size & ~uint64_t(3);
    if (!fill_sz) return nullptr;
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    invalidate_known_counters(cb->addr, cb->size);
    if (fill_sz >= 8 && fill_sz <= 64 && (cb->addr % 8 == 0)) {
        const uint64_t fill64 = (uint64_t(cb->value) << 32) | uint64_t(cb->value);
        for (uint64_t off = 0; off + 8 <= fill_sz; off += 8)
            same_submit_counters_[cb->addr + off] = fill64;
    }
    pc_nvn_buffer dst{};
    resolve_guest_buffer(cb->addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!dst.buffer || cb->size > dst.available) return nullptr;
    vkCmdFillBuffer(cmd, dst.buffer, dst.offset, fill_sz, cb->value);
    if (const auto backing = cpu_readback_address(cb->addr, fill_sz, "buffer clear"))
        active_slot_->linear_readbacks.push_back({nullptr, backing, fill_sz, fill_sz, 1, cb->value});
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                       VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                       VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    ++ub_shadow_gen_;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::clear_compressed_texture(VkCommandBuffer cmd, CachedTexture &texture,
                                                     const p_clear_tex &clear) {
    const auto &block = nvk::format(texture.nvn_format);
    const auto view_format = nvk::format(clear.view.format).vk;
    bool srgb = false;
    if (block.kind == FmtKind::Astc &&
        texture.vk_format != astc_native_vk_format(texture.nvn_format, srgb))
        return "NVN compressed clear requires the original ASTC storage format";

    // NVN can clear encoded blocks through a same-size integer texel view.
    // Vulkan forbids vkCmdClearColorImage on compressed images, even for such views.
    const bool uint16_view = view_format == VK_FORMAT_R16G16B16A16_UINT && block.bytes == 8;
    const bool uint32_view = (view_format == VK_FORMAT_R32G32_UINT && block.bytes == 8) ||
                             (view_format == VK_FORMAT_R32G32B32A32_UINT && block.bytes == 16);
    const uint32_t channels = view_format == VK_FORMAT_R32G32_UINT ? 0x3u : 0xfu;
    const uint32_t mask = static_cast<uint32_t>(clear.mask) & channels;
    if (!mask) return nullptr;
    if (!active_slot_ || texture.samples != 1 || !clear.is_uint || !clear.has_view ||
        !clear.view.set_format || (!uint16_view && !uint32_view) || mask != channels)
        return "Unsupported NVN compressed texture clear (requires a full unsigned integer block)";

    const uint32_t level = clear.view.set_levels ? clear.view.base_level : 0u;
    if (level >= texture.levels || clear.r.xoffset < 0 || clear.r.yoffset < 0 || clear.r.zoffset < 0 ||
        clear.r.width <= 0 || clear.r.height <= 0)
        return "Invalid NVN compressed texture clear region";
    const auto x = static_cast<uint32_t>(clear.r.xoffset);
    const auto y = static_cast<uint32_t>(clear.r.yoffset);
    const auto width = static_cast<uint32_t>(clear.r.width);
    const auto height = static_cast<uint32_t>(clear.r.height);
    const uint32_t mip_width = std::max(1u, texture.width >> level);
    const uint32_t mip_height = std::max(1u, texture.height >> level);
    const uint32_t blocks_x = (mip_width + block.block_w - 1) / block.block_w;
    const uint32_t blocks_y = (mip_height + block.block_h - 1) / block.block_h;
    const bool volume = texture.view_type == VK_IMAGE_VIEW_TYPE_3D;
    const uint32_t slices = volume ? std::max(1u, texture.depth >> level) : texture.layers;
    const uint32_t first_slice = (clear.view.set_layers ? clear.view.min_layer : 0u) +
                                 static_cast<uint32_t>(clear.r.zoffset);
    const auto count = static_cast<uint32_t>(std::max(1, clear.r.depth));
    if (x >= blocks_x || width > blocks_x - x || y >= blocks_y || height > blocks_y - y ||
        first_slice >= slices || count > slices - first_slice)
        return "NVN compressed texture clear exceeds the image subresource";

    std::array<uint8_t, 16> pattern{};
    if (uint16_view) {
        std::array<uint16_t, 4> packed{};
        for (size_t i = 0; i < packed.size(); ++i)
            packed[i] = static_cast<uint16_t>(std::min(clear.c.u[i], uint32_t(UINT16_MAX)));
        std::memcpy(pattern.data(), packed.data(), block.bytes);
    } else {
        std::memcpy(pattern.data(), clear.c.u, block.bytes);
    }
    const VkDeviceSize bytes = VkDeviceSize(width) * height * block.bytes;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint8_t *data = nullptr;
    if (!allocate_staging(*active_slot_, bytes, block.bytes, staging, offset, data))
        return "Could not allocate NVN compressed texture clear staging";
    for (VkDeviceSize i = 0; i < bytes; i += block.bytes)
        std::memcpy(data + i, pattern.data(), block.bytes);

    if (texture.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        VkMemoryBarrier order_writes{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        order_writes.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        order_writes.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &order_writes, 0, nullptr, 0, nullptr);
    }
    transition_image(cmd, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
    region.imageOffset = {static_cast<int32_t>(x * block.block_w), static_cast<int32_t>(y * block.block_h), 0};
    region.imageExtent = {std::min(width * block.block_w, mip_width - x * block.block_w),
                          std::min(height * block.block_h, mip_height - y * block.block_h), 1};
    for (uint32_t i = 0; i < count; ++i) {
        if (volume) region.imageOffset.z = static_cast<int32_t>(first_slice + i);
        else region.imageSubresource.baseArrayLayer = first_slice + i;
        vkCmdCopyBufferToImage(cmd, staging, texture.image, texture.layout, 1, &region);
    }
    if (passdump_active_)
        std::cerr << "[PD] CLEAR_COMPRESSED dst=0x" << std::hex << texture.guest_address << std::dec
                  << " format=" << texture.vk_format << " mip=" << level
                  << " blocks=" << x << ',' << y << '+' << width << 'x' << height
                  << " slices=" << first_slice << '+' << count << '\n';
    texture.uploaded = true;
    ++texture.write_epoch;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_tex(VkCommandBuffer cmd, const p_clear_tex *ct_rec, const void *tex_snap) {
    end_render_pass(cmd);
    pc_aot::NvnTexture tex{};
    std::memcpy(&tex, tex_snap, sizeof tex);
    auto *ct = get_or_create_texture(tex, false, cmd);
    if (!ct || ct->aspect != VK_IMAGE_ASPECT_COLOR_BIT) return nullptr;
    const auto &fmt = nvk::format(ct->nvn_format);
    if (fmt.block_w > 1 || fmt.block_h > 1)
        return clear_compressed_texture(cmd, *ct, *ct_rec);
    transition_image(cmd, *ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue val{};
    std::memcpy(val.uint32, ct_rec->c.u, sizeof val.uint32);
    const uint32_t base_lvl = (ct_rec->has_view && ct_rec->view.set_levels) ? std::min<uint32_t>(ct_rec->view.base_level, ct->levels - 1) : 0u;
    const uint32_t lvl_cnt = (ct_rec->has_view && ct_rec->view.set_levels && ct_rec->view.nlevels)
        ? std::min<uint32_t>(ct_rec->view.nlevels, ct->levels - base_lvl) : (ct->levels - base_lvl);
    const uint32_t base_lay = (ct_rec->has_view && ct_rec->view.set_layers) ? std::min<uint32_t>(ct_rec->view.min_layer, ct->layers - 1) : 0u;
    const uint32_t lay_cnt = (ct_rec->has_view && ct_rec->view.set_layers && ct_rec->view.nlayers)
        ? std::min<uint32_t>(ct_rec->view.nlayers, ct->layers - base_lay) : (ct->layers - base_lay);
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, base_lvl, lvl_cnt, base_lay, lay_cnt};
    watch_tex("clear_tex", ct->guest_address, ct->width, ct->height, lvl_cnt, lay_cnt);
    if (passdump_active_) {
        std::cerr << "[PD] CLEAR_TEX dst=0x" << std::hex << ct->guest_address << "(f" << std::dec << int(ct->vk_format)
                  << ") lvl=" << base_lvl << "+" << lvl_cnt << " lay=" << base_lay << "+" << lay_cnt << "\n";
    }
    gpu_marker(cmd, "clear_tex");
    vkCmdClearColorImage(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &val, 1, &range);
    ct->uploaded = true;
    ct->guest_sourced = false;
    ++ct->write_epoch;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_dispatch(VkCommandBuffer cmd, const p_dispatch *dp) {
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    const auto it = programs_.find(bound_cs_program_);
    if (it == programs_.end() || !it->second.cs || !it->second.cs_layout) return nullptr;
    auto &cs_prog = it->second;
    if (!cs_prog.compute_pipeline) {
        const VkShaderModule cs_mod = cs_prog.cs->module;
        if (const auto cit = compute_pipelines_.find(cs_mod); cit != compute_pipelines_.end()) {
            cs_prog.compute_pipeline = cit->second;
        } else if (const auto pit = pending_compute_pipelines_.find(cs_mod); pit != pending_compute_pipelines_.end()) {
            // Same bound as a draw's pipeline: a slow compile skips the dispatch instead of
            // freezing the frame for as long as the driver needs.
            const bool known_slow = slow_pipelines_cs_.contains(cs_mod);
            if (pit->second.wait_for(std::chrono::milliseconds(known_slow ? 0 : async_pipeline_wait_ms_)) !=
                std::future_status::ready) {
                if (slow_pipelines_cs_.insert(cs_mod).second)
                    std::cerr << "[PC Vulkan] dispatch skipped: compute pipeline still compiling after "
                              << async_pipeline_wait_ms_ << " ms (" << cs_prog.cs->key << ")\n";
                ++stats_.async_pipeline_skips;
                return nullptr;
            }
            const auto start = std::chrono::steady_clock::now();
            const auto res = pit->second.get();
            stats_.async_pipeline_wait_ms += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            pending_compute_pipelines_.erase(pit);
            if (known_slow) slow_pipelines_cs_.erase(cs_mod);
            if (res.pipeline) {
                compute_pipelines_.emplace(cs_mod, res.pipeline);
                cs_prog.compute_pipeline = res.pipeline;
                record_pipeline_creation(res.elapsed, res.feedback);
            }
        }
    }
    if (!cs_prog.compute_pipeline) return nullptr;
    pc_nvn_buffer ind_args{};
    dispatch_ind_buf_ = VK_NULL_HANDLE;
    dispatch_ind_off_ = 0;
    if (dp->ind) {
        resolve_guest_buffer(dp->ind, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &ind_args);
        dispatch_dim_ = {cb_read_u32(dp->ind + 0), cb_read_u32(dp->ind + 4), cb_read_u32(dp->ind + 8)};
        if (ind_args.buffer && ind_args.available >= 12) {
            dispatch_ind_buf_ = ind_args.buffer;
            dispatch_ind_off_ = ind_args.offset;
        }
    } else {
        dispatch_dim_ = {
            dp->x > 0 ? static_cast<uint32_t>(dp->x) : 0u,
            dp->y > 0 ? static_cast<uint32_t>(dp->y) : 0u,
            dp->z > 0 ? static_cast<uint32_t>(dp->z) : 0u,
        };
    }
    prepare_textures_for_layout(cmd, *it->second.cs_layout, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, it->second.compute_pipeline);
    const char *berr = bind_descriptors_for_layout(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, *it->second.cs_layout, it->second);
    dispatch_ind_buf_ = VK_NULL_HANDLE;
    dispatch_ind_off_ = 0;
    if (berr) return berr;
    if (passdump_active_) {
        std::cerr << "[PD] DISPATCH cs=" << (it->second.cs ? it->second.cs->key : "-")
                  << " dim=(" << dispatch_dim_[0] << "," << dispatch_dim_[1] << "," << dispatch_dim_[2] << ")"
                  << " ind=" << (dp->ind ? 1 : 0) << "\n";
    }
    gpu_marker(cmd, "dispatch");
    if (dp->ind) {
        if (ind_args.buffer && ind_args.available >= 12) vkCmdDispatchIndirect(cmd, ind_args.buffer, ind_args.offset);
    } else if (dp->x > 0 && dp->y > 0 && dp->z > 0) {
        vkCmdDispatch(cmd, static_cast<uint32_t>(dp->x), static_cast<uint32_t>(dp->y), static_cast<uint32_t>(dp->z));
    }
    VkMemoryBarrier csmb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    csmb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    csmb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                         VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                         VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                         0, 1, &csmb, 0, nullptr, 0, nullptr);
    last_dispatch_cs_ = it->second.cs;
    ++stats_.dispatches;
    ++feedback_epoch_;
    ++ub_shadow_gen_;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_barrier(VkCommandBuffer cmd, int32_t bits) {
    if (passdump_active_)
        std::cerr << "[PD] BARRIER bits=0x" << std::hex << bits << std::dec << "\n";
    const uint32_t ubits = static_cast<uint32_t>(bits);
    // Pure primitive ordering / texture-descriptor / ZCull invalidation flags are
    // implicitly satisfied by Vulkan's submission ordering and CPU descriptor resolution.
    constexpr uint32_t kNoOpMask =
        NVN_BARRIER_ORDER_PRIMITIVES_BIT |
        NVN_BARRIER_INVALIDATE_TEXTURE_DESCRIPTOR_BIT |
        NVN_BARRIER_INVALIDATE_ZCULL_BIT;
    if (ubits != 0 && (ubits & ~kNoOpMask) == 0)
        return nullptr;

    // Longshot RX_VK_BARRIER_DEDUPE: skip back-to-back redundant barriers on the same
    // command buffer when no GPU work (draw/dispatch/copy/clear) ran since a barrier that
    // already covered every requested NVN barrier flag.
    const uint32_t eff_bits = (ubits == 0 || (ubits & ~0xffu) != 0) ? UINT32_MAX : (ubits & ~kNoOpMask);
    if (cmd == last_barrier_cmd_ && gpu_work_epoch_ == last_barrier_epoch_ &&
        (last_barrier_bits_ & eff_bits) == eff_bits) {
        ++acc_barriers_skipped_;
        return nullptr;
    }

    end_render_pass(cmd);
    ++feedback_epoch_;

    VkPipelineStageFlags src_stage = 0, dst_stage = 0;
    VkAccessFlags src_access = 0, dst_access = 0;
    if (ubits == 0 || (ubits & ~0xffu) != 0) {
        src_stage = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                    VK_PIPELINE_STAGE_TRANSFER_BIT;
        dst_stage = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                    VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
        src_access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                     VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        dst_access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                     VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                     VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                     VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    } else {
        if (ubits & (NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_ORDER_FRAGMENTS_TILED_BIT)) {
            src_stage |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            src_access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_SHADER_WRITE_BIT;
            dst_stage |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            dst_access |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        }
        if (ubits & NVN_BARRIER_ORDER_INDIRECT_DATA_BIT) {
            src_stage |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT;
            src_access |= VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            dst_stage |= VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
            dst_access |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                          VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        }
        if (ubits & NVN_BARRIER_INVALIDATE_TEXTURE_BIT) {
            src_stage |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT;
            src_access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            dst_stage |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT;
            dst_access |= VK_ACCESS_SHADER_READ_BIT;
        }
        if (ubits & NVN_BARRIER_INVALIDATE_SHADER_BIT) {
            src_stage |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
            src_access |= VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            dst_stage |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
            dst_access |= VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                          VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                          VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        }
    }
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = src_access;
    mb.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 1, &mb, 0, nullptr, 0, nullptr);
    if (cmd == last_barrier_cmd_ && gpu_work_epoch_ == last_barrier_epoch_) {
        last_barrier_bits_ |= eff_bits;
    } else {
        last_barrier_cmd_ = cmd;
        last_barrier_epoch_ = gpu_work_epoch_;
        last_barrier_bits_ = eff_bits;
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_signal_event(VkCommandBuffer cmd, uint64_t addr, uint32_t mode, uint32_t val) {
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, sizeof(uint32_t));
    VkDeviceSize offset = 0, available = 0;
    const auto *pool = find_buffer_pool(addr, offset, available);
    const bool host_visible = backing && (!pool || !(pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS));
    if (host_visible && active_slot_) {
        // Publish the event after the fence and after staged texels have reached
        // guest RAM. A GPU store to a host pointer alone does not publish those bytes.
        active_slot_->host_events.push_back({backing, mode, val});
        pending_host_events_.fetch_add(1, std::memory_order_release);
        return nullptr;
    }
    if (mode != NVN_EVENT_SIGNAL_MODE_ADD && cmd) {
        pc_nvn_buffer ev{};
        resolve_guest_buffer(addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &ev);
        if (ev.buffer && ev.available >= 4 && (ev.offset % 4 == 0)) {
            end_render_pass(cmd);
            VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            pre.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            pre.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &pre, 0, nullptr, 0, nullptr);
            vkCmdUpdateBuffer(cmd, ev.buffer, ev.offset, 4, &val);
            VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            post.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &post, 0, nullptr, 0, nullptr);
            ++gpu_work_epoch_;
            return nullptr;
        }
    }
    if (!backing) return nullptr;
    auto bytes = horizon_.arena.writable(backing, 4);
    if (bytes.size() != 4) return nullptr;
    uint32_t cur = 0;
    std::memcpy(&cur, bytes.data(), 4);
    const uint32_t next = (mode == NVN_EVENT_SIGNAL_MODE_ADD) ? (cur + val) : val;
    std::memcpy(bytes.data(), &next, 4);
    return nullptr;
}

bool VulkanNvnEngine::is_device_local_addr(uint64_t addr) const {
    if (!addr) return false;
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, 1);
    const uint64_t phys = backing ? backing : addr;
    const auto next = pools_by_storage_.upper_bound(phys);
    if (next == pools_by_storage_.begin()) return false;
    const auto &pool = std::prev(next)->second;
    return phys >= pool.storage_addr && phys < pool.storage_addr + pool.size && pool.device_local;
}

void VulkanNvnEngine::write_counter_host(uint64_t addr, uint64_t counter, uint64_t timestamp) {
    if (!addr) return;
    const NVNcounterData cd{counter, timestamp};
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, sizeof cd);
    const uint64_t phys = backing ? backing : addr;
    if (auto bytes = horizon_.arena.writable(phys, sizeof cd); bytes.size() == sizeof cd)
        std::memcpy(bytes.data(), &cd, sizeof cd);
    if (non_imported_cpu_pools_.load(std::memory_order_acquire) == 0) return;
    const auto next = pools_by_storage_.upper_bound(phys);
    if (next != pools_by_storage_.begin()) {
        const auto &pool = std::prev(next)->second;
        if (!pool.host_imported && !pool.device_local && pool.gpu.mapped &&
            phys >= pool.storage_addr && phys - pool.storage_addr + sizeof cd <= pool.size) {
            std::memcpy(static_cast<uint8_t *>(pool.gpu.mapped) + (phys - pool.storage_addr), &cd, sizeof cd);
        }
    }
}

void VulkanNvnEngine::poll_completed_fences() {
    std::lock_guard flock(fence_mutex_);
    std::array<FrameSlot *, FramesInFlight> pending{};
    size_t n = 0;
    for (auto &s : frames_) {
        if (s.fence_ticket > completed_ticket_ && s.fence) pending[n++] = &s;
    }
    if (!n) return;
    std::sort(pending.begin(), pending.begin() + n,
              [](const FrameSlot *a, const FrameSlot *b) { return a->fence_ticket < b->fence_ticket; });
    uint64_t highest = completed_ticket_;
    for (size_t i = 0; i < n; ++i) {
        if (vkGetFenceStatus(device_, pending[i]->fence) == VK_SUCCESS)
            highest = pending[i]->fence_ticket;
        else
            break;
    }
    if (highest > completed_ticket_) complete_through_fence_locked(highest, true);
}

const char *VulkanNvnEngine::cb_reset_counter(VkCommandBuffer cmd, uint64_t type) {
    if (type == NVN_COUNTER_TYPE_SAMPLES_PASSED) {
        occ_enabled_ = true;
        if (occ_active_ && active_slot_ && active_slot_->occ_pool) {
            vkCmdEndQuery(cmd, active_slot_->occ_pool, occ_cur_query_);
            occ_active_ = false;
        }
        occ_pending_queries_.clear();
        if (active_slot_) {
            std::lock_guard flock(fence_mutex_);
            active_slot_->occ_reports.push_back({FrameSlot::PendingOccReport::Kind::Zero, 0, 0, {}});
        }
        ++occ_span_cursor_;
        occ_needed_ = (occ_span_cursor_ < occ_span_needed_.size()) ? occ_span_needed_[occ_span_cursor_] : occ_enabled_;
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_report_counter(VkCommandBuffer cmd, uint64_t type, uint64_t addr) {
    const uint64_t ts = host_cntvct();
    if (type == NVN_COUNTER_TYPE_SAMPLES_PASSED && cmd && active_slot_ && active_slot_->occ_pool) {
        occ_enabled_ = true;
        ++acc_occ_reports_;
        if (occ_active_) {
            vkCmdEndQuery(cmd, active_slot_->occ_pool, occ_cur_query_);
            occ_active_ = false;
            occ_pending_queries_.push_back(occ_cur_query_);
        }
        ++occ_span_cursor_;
        occ_needed_ = (occ_span_cursor_ < occ_span_needed_.size()) ? occ_span_needed_[occ_span_cursor_] : occ_enabled_;
        demote_mirror_for_addr(addr);
        same_submit_counters_.erase(addr);
        {
            std::lock_guard flock(fence_mutex_);
            active_slot_->occ_reports.push_back({
                FrameSlot::PendingOccReport::Kind::Report, addr, ts, std::move(occ_pending_queries_)
            });
            occ_pending_queries_.clear();
            ++inflight_counters_[addr];
            inflight_counter_count_.fetch_add(1, std::memory_order_release);
        }
        return nullptr;
    }
    // Timestamp reports (0 and 0x10) write counter=0; other counters write 1.
    const uint64_t counter = (type == 0 || type == 0x10) ? 0ull : 1ull;
    const NVNcounterData cd{counter, ts};
    same_submit_counters_[addr] = counter;
    {
        std::lock_guard flock(fence_mutex_);
        if (!inflight_counters_.contains(addr)) known_counters_[addr] = counter;
    }
    if (cmd) {
        pc_nvn_buffer dst{};
        resolve_guest_buffer(addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
        if (dst.buffer && dst.available >= sizeof(cd) && (dst.offset % 4 == 0)) {
            end_render_pass(cmd);
            VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            pre.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            pre.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 1, &pre, 0, nullptr, 0, nullptr);
            vkCmdUpdateBuffer(cmd, dst.buffer, dst.offset, sizeof(cd), &cd);
            VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            post.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                                 0, 1, &post, 0, nullptr, 0, nullptr);
            ++gpu_work_epoch_;
            if (!is_device_local_addr(addr) && non_imported_cpu_pools_.load(std::memory_order_acquire) != 0)
                write_counter_host(addr, counter, ts);
            return nullptr;
        }
    }
    write_counter_host(addr, counter, ts);
    return nullptr;
}

const char *VulkanNvnEngine::cb_draw_tex(VkCommandBuffer cmd, const p_draw_tex *dt) {
    if (!active_color_count_ || !active_color_[0] || !bound_tex_pool_) return nullptr;
    const uint32_t tex_id = static_cast<uint32_t>(dt->h & 0xfffffu);
    const auto pit = horizon_.texture_descriptors.find(bound_tex_pool_);
    if (pit == horizon_.texture_descriptors.end()) return nullptr;
    const auto tit = pit->second.find(tex_id);
    if (tit == pit->second.end()) return nullptr;
    auto *src = get_or_create_texture(tit->second.texture, true, cmd);
    auto *dst = active_color_[0];
    if (!src || !dst) return nullptr;
    end_render_pass(cmd);
    transition_image(cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition_image(cmd, *dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b{};
    // A blit region outside either image is an out-of-bounds GPU write: NVIDIA's hardware clamps
    // it, AMD's driver writes where it is told and faults the GPU just past an image allocation.
    const int32_t sw = static_cast<int32_t>(src->width), sh = static_cast<int32_t>(src->height);
    const int32_t dw = static_cast<int32_t>(dst->width), dh = static_cast<int32_t>(dst->height);
    const int32_t sx0 = std::clamp<int32_t>(static_cast<int32_t>(dt->s.x0), 0, sw);
    const int32_t sy0 = std::clamp<int32_t>(static_cast<int32_t>(dt->s.y0), 0, sh);
    const int32_t sx1 = std::clamp<int32_t>(static_cast<int32_t>(dt->s.x1), sx0, sw);
    const int32_t sy1 = std::clamp<int32_t>(static_cast<int32_t>(dt->s.y1), sy0, sh);
    const int32_t dx0 = std::clamp<int32_t>(static_cast<int32_t>(dt->d.x0), 0, dw);
    const int32_t dy0 = std::clamp<int32_t>(static_cast<int32_t>(dt->d.y0), 0, dh);
    const int32_t dx1 = std::clamp<int32_t>(static_cast<int32_t>(dt->d.x1), dx0, dw);
    const int32_t dy1 = std::clamp<int32_t>(static_cast<int32_t>(dt->d.y1), dy0, dh);
    if (sx1 <= sx0 || sy1 <= sy0 || dx1 <= dx0 || dy1 <= dy0) return nullptr;
    watch_tex("draw_tex dst", dst->guest_address, dst->width, dst->height, dx1 - dx0, dy1 - dy0);
    if ((sx1 - sx0 != int32_t(dt->s.x1 - dt->s.x0) || sy1 - sy0 != int32_t(dt->s.y1 - dt->s.y0) ||
         dx1 - dx0 != int32_t(dt->d.x1 - dt->d.x0) || dy1 - dy0 != int32_t(dt->d.y1 - dt->d.y0))) {
        static std::atomic<uint32_t> clamp_warns{0};
        if (clamp_warns.fetch_add(1, std::memory_order_relaxed) < 8)
            std::cerr << "[PC Vulkan] draw texture rect clamped: src " << src->width << 'x' << src->height
                      << " (" << dt->s.x0 << ',' << dt->s.y0 << ")-(" << dt->s.x1 << ',' << dt->s.y1
                      << ") dst " << dst->width << 'x' << dst->height
                      << " (" << dt->d.x0 << ',' << dt->d.y0 << ")-(" << dt->d.x1 << ',' << dt->d.y1 << ")\n";
    }
    b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[0] = {sx0, sy0, 0};
    b.srcOffsets[1] = {sx1, sy1, 1};
    b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.dstOffsets[0] = {dx0, dy0, 0};
    b.dstOffsets[1] = {dx1, dy1, 1};
    gpu_marker(cmd, "draw_tex");
    vkCmdBlitImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    dst->uploaded = true;
    dst->guest_sourced = false;
    ++dst->write_epoch;
    ++stats_.draws;
    ++part_draws_;
    ++gpu_work_epoch_;
    return nullptr;
}

uint32_t VulkanNvnEngine::cb_read_u32(uint64_t addr) {
    if (!addr) return 0;
    std::array<uint8_t, 4> bytes{};
    if (!horizon_.virtual_memory.download(horizon_.arena, addr, bytes)) return 0;
    uint32_t v = 0;
    std::memcpy(&v, bytes.data(), 4);
    return v;
}

void VulkanNvnEngine::invalidate_known_counters(uint64_t addr, uint64_t size) {
    if (!size) return;
    const uint64_t end = addr + size;
    if (!same_submit_counters_.empty()) {
        for (auto it = same_submit_counters_.begin(); it != same_submit_counters_.end();) {
            if (it->first < end && it->first + sizeof(NVNcounterData) > addr)
                it = same_submit_counters_.erase(it);
            else
                ++it;
        }
    }
    std::lock_guard flock(fence_mutex_);
    if (known_counters_.empty()) return;
    for (auto it = known_counters_.begin(); it != known_counters_.end();) {
        if (it->first < end && it->first + sizeof(NVNcounterData) > addr)
            it = known_counters_.erase(it);
        else
            ++it;
    }
}

void VulkanNvnEngine::poll_pending_pipelines() {
    for (auto it = pending_pipelines_.begin(); it != pending_pipelines_.end();) {
        if (it->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const auto res = it->second.get();
            if (res.error) {
                std::cerr << "[RED] Async graphics pipeline creation failed: " << res.error << "\n";
            } else if (res.pipeline) {
                last_graphics_pipeline_ = &*graphics_pipelines_.emplace(it->first, res.pipeline).first;
                record_pipeline_creation(res.elapsed, res.feedback);
            }
            it = pending_pipelines_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = pending_compute_pipelines_.begin(); it != pending_compute_pipelines_.end();) {
        if (it->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const auto res = it->second.get();
            if (res.error) {
                std::cerr << "[RED] Async compute pipeline creation failed: " << res.error << "\n";
            } else if (res.pipeline) {
                compute_pipelines_.emplace(it->first, res.pipeline);
                record_pipeline_creation(res.elapsed, res.feedback);
            }
            it = pending_compute_pipelines_.erase(it);
        } else {
            ++it;
        }
    }
}

int VulkanNvnEngine::cb_eval_render_cond(int32_t mode, uint64_t addr) {
    if (!addr) return 1;
    // If either counter report is still in-flight on the GPU, render conservatively
    // rather than culling geometry on stale or uninitialized memory.
    if (inflight_counter_count_.load(std::memory_order_acquire) != 0) {
        std::lock_guard flock(fence_mutex_);
        if (inflight_counters_.contains(addr) || inflight_counters_.contains(addr + 16))
            return 1;
    }
    auto read_counter = [&](uint64_t caddr, uint64_t &out) -> bool {
        // Check same-submission GPU-ordered writes (ClearBuffer / ReportCounter(TIMESTAMP_TOP))
        // before falling back to host memory so conditional clears see them immediately.
        if (const auto sit = same_submit_counters_.find(caddr); sit != same_submit_counters_.end()) {
            out = sit->second;
            return true;
        }
        // For CPU-visible pools, always read guest memory after completion so CPU/ClearBuffer
        // overwrites remain visible (matches nvn_mtl.m). For CPU_NO_ACCESS device-local pools,
        // read from known_counters_ populated by GPU query completion.
        if (is_device_local_addr(caddr)) {
            std::lock_guard flock(fence_mutex_);
            if (const auto it = known_counters_.find(caddr); it != known_counters_.end()) {
                out = it->second;
                return true;
            }
            return false;
        }
        std::array<uint8_t, 8> bytes{};
        if (!horizon_.virtual_memory.download(horizon_.arena, caddr, bytes)) return false;
        std::memcpy(&out, bytes.data(), 8);
        return true;
    };
    uint64_t x = 0, y = 0;
    if (!read_counter(addr, x) || !read_counter(addr + 16, y)) return 1;
    return (mode == 0) ? (x == y ? 1 : 0) : (x != y ? 1 : 0);
}

const char *VulkanNvnEngine::cb_prepare_indices(int32_t prim, int32_t itype, uint64_t ibuf, int32_t count, int32_t first,
                                                uint32_t prim_restart_en, uint32_t prim_restart_idx,
                                                pc_nvn_buffer *out_buf, VkIndexType *out_type, uint32_t *out_count) {
    *out_buf = {};
    *out_count = 0;
    if (!active_slot_ || count <= 0) return nullptr;

    const bool is_quads = prim == NVN_DRAW_PRIMITIVE_QUADS;
    const bool is_qstrip = prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP;

    if (!ibuf) {
        // Direct non-indexed QUADS / QUAD_STRIP -> expanded u32 triangle-list index buffer.
        const uint32_t qcount = is_quads ? static_cast<uint32_t>(count) / 4u
                              : (is_qstrip && count >= 4 ? static_cast<uint32_t>(count - 2) / 2u : 0u);
        if (!qcount) return nullptr;
        const uint32_t nidx = qcount * 6u;
        VkBuffer sb = VK_NULL_HANDLE;
        VkDeviceSize so = 0;
        uint8_t *ptr = nullptr;
        if (!allocate_staging(*active_slot_, VkDeviceSize(nidx) * 4u, 4, sb, so, ptr))
            return "Staging buffer exhausted for quad index expansion";
        auto *dst = reinterpret_cast<uint32_t *>(ptr);
        const uint32_t base = static_cast<uint32_t>(first);
        if (is_quads) {
            for (uint32_t q = 0; q < qcount; ++q) {
                const uint32_t v = base + q * 4u;
                dst[q * 6 + 0] = v + 0; dst[q * 6 + 1] = v + 1; dst[q * 6 + 2] = v + 2;
                dst[q * 6 + 3] = v + 0; dst[q * 6 + 4] = v + 2; dst[q * 6 + 5] = v + 3;
            }
        } else {
            for (uint32_t q = 0; q < qcount; ++q) {
                const uint32_t v = base + q * 2u;
                dst[q * 6 + 0] = v + 0; dst[q * 6 + 1] = v + 1; dst[q * 6 + 2] = v + 3;
                dst[q * 6 + 3] = v + 0; dst[q * 6 + 4] = v + 3; dst[q * 6 + 5] = v + 2;
            }
        }
        *out_buf = {sb, so, VkDeviceSize(nidx) * 4u};
        *out_type = VK_INDEX_TYPE_UINT32;
        *out_count = nidx;
        return nullptr;
    }

    const uint32_t src_stride = itype == NVN_INDEX_TYPE_UNSIGNED_BYTE ? 1u
                              : itype == NVN_INDEX_TYPE_UNSIGNED_SHORT ? 2u
                              : itype == NVN_INDEX_TYPE_UNSIGNED_INT ? 4u : 0u;
    if (!src_stride) return "Unsupported NVN index type";

    idx_raw_scratch_.resize(static_cast<size_t>(count) * src_stride);
    if (!horizon_.virtual_memory.download(horizon_.arena, ibuf, idx_raw_scratch_))
        return "Unmapped NVN index buffer range";
    const auto &raw = idx_raw_scratch_;

    auto read_src = [&](uint32_t i) -> uint32_t {
        if (src_stride == 1) return raw[i];
        if (src_stride == 2) {
            uint16_t v = 0;
            std::memcpy(&v, raw.data() + size_t(i) * 2, 2);
            return v;
        }
        uint32_t v = 0;
        std::memcpy(&v, raw.data() + size_t(i) * 4, 4);
        return v;
    };

    if (!is_quads && !is_qstrip) {
        // Widen UNSIGNED_BYTE -> UINT16 (portable across all Vulkan 1.1+ devices).
        VkBuffer sb = VK_NULL_HANDLE;
        VkDeviceSize so = 0;
        uint8_t *ptr = nullptr;
        const VkDeviceSize bytes = VkDeviceSize(count) * 2u;
        if (!allocate_staging(*active_slot_, bytes, 4, sb, so, ptr))
            return "Staging buffer exhausted for u8 index widening";
        auto *dst = reinterpret_cast<uint16_t *>(ptr);
        const uint32_t restart_u8 = prim_restart_idx & 0xffu;
        for (int32_t i = 0; i < count; ++i) {
            const uint8_t v = raw[static_cast<size_t>(i)];
            dst[i] = (prim_restart_en && v == restart_u8) ? uint16_t(0xffffu) : uint16_t(v);
        }
        *out_buf = {sb, so, bytes};
        *out_type = VK_INDEX_TYPE_UINT16;
        *out_count = static_cast<uint32_t>(count);
        return nullptr;
    }

    // Indexed QUADS / QUAD_STRIP -> expanded u32 triangle list.
    const uint32_t restart_mask = src_stride == 1 ? 0xffu : (src_stride == 2 ? 0xffffu : 0xffffffffu);
    const uint32_t restart_val = prim_restart_idx & restart_mask;
    idx_exp_scratch_.clear();
    idx_exp_scratch_.reserve(static_cast<size_t>(count) * 2);
    auto &expanded = idx_exp_scratch_;
    if (is_quads) {
        uint32_t quad[4]{};
        uint32_t qn = 0;
        for (uint32_t i = 0; i < static_cast<uint32_t>(count); ++i) {
            const uint32_t idx = read_src(i);
            if (prim_restart_en && idx == restart_val) { qn = 0; continue; }
            quad[qn++] = idx;
            if (qn == 4) {
                expanded.push_back(quad[0]); expanded.push_back(quad[1]); expanded.push_back(quad[2]);
                expanded.push_back(quad[0]); expanded.push_back(quad[2]); expanded.push_back(quad[3]);
                qn = 0;
            }
        }
    } else {
        uint32_t prev[2]{};
        uint32_t run = 0;
        for (uint32_t i = 0; i < static_cast<uint32_t>(count); ++i) {
            const uint32_t idx = read_src(i);
            if (prim_restart_en && idx == restart_val) { run = 0; continue; }
            if (run < 2) {
                prev[run++] = idx;
            } else if ((run & 1u) == 0) {
                prev[0] = prev[0]; // wait for pair
                // Store 3rd vertex temporarily in expanded? Better: collect pairs cleanly.
                expanded.push_back(idx);
                ++run;
            } else {
                const uint32_t v2 = expanded.back();
                expanded.pop_back();
                const uint32_t v3 = idx;
                expanded.push_back(prev[0]); expanded.push_back(prev[1]); expanded.push_back(v3);
                expanded.push_back(prev[0]); expanded.push_back(v3); expanded.push_back(v2);
                prev[0] = v2;
                prev[1] = v3;
                ++run;
            }
        }
        if ((run & 1u) && run > 2 && !expanded.empty()) expanded.pop_back();
    }
    if (expanded.empty()) return nullptr;
    VkBuffer sb = VK_NULL_HANDLE;
    VkDeviceSize so = 0;
    uint8_t *ptr = nullptr;
    const VkDeviceSize bytes = VkDeviceSize(expanded.size()) * 4u;
    if (!allocate_staging(*active_slot_, bytes, 4, sb, so, ptr))
        return "Staging buffer exhausted for indexed quad expansion";
    std::memcpy(ptr, expanded.data(), static_cast<size_t>(bytes));
    *out_buf = {sb, so, bytes};
    *out_type = VK_INDEX_TYPE_UINT32;
    *out_count = static_cast<uint32_t>(expanded.size());
    return nullptr;
}

void VulkanNvnEngine::pump_window_events_if_owner() {
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    if (!glfw_window_ || std::this_thread::get_id() != window_thread_id_) return;
    std::lock_guard ilock(input_cache_mutex_);
    glfwPollEvents();
#endif
}

template <typename Pred>
void VulkanNvnEngine::wait_submit_cv_pumping_events(std::unique_lock<std::mutex> &qlock, Pred pred) {
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    if (glfw_window_ && std::this_thread::get_id() == window_thread_id_) {
        while (!pred()) {
            if (submit_done_cv_.wait_for(qlock, std::chrono::milliseconds(50), pred)) break;
            qlock.unlock();
            pump_window_events_if_owner();
            qlock.lock();
        }
        return;
    }
#endif
    submit_done_cv_.wait(qlock, pred);
}

void VulkanNvnEngine::drain_submit_queue() {
    if (!async_submit_enabled_) return;
    std::exception_ptr err;
    {
        std::unique_lock qlock(submit_q_mutex_);
        const uint64_t target = queued_ticket_;
        wait_submit_cv_pumping_events(qlock, [this, target] {
            return submit_worker_stop_ ||
                   (submit_queue_.empty() && queued_presents_ == 0 &&
                    submitted_ticket_.load(std::memory_order_acquire) >= target);
        });
        err = submit_error_;
    }
    if (err) std::rethrow_exception(err);
}

uint64_t VulkanNvnEngine::submit_commands(uint64_t, uint32_t origin_mode, std::span<const uint8_t> stream) {
    return submit_command_stream(origin_mode, stream, nullptr);
}

uint64_t VulkanNvnEngine::submit_owned_commands(uint64_t, uint32_t origin_mode, std::vector<uint8_t> &stream) {
    return submit_command_stream(origin_mode, stream, &stream);
}

uint64_t VulkanNvnEngine::submit_command_stream(uint32_t origin_mode, std::span<const uint8_t> stream,
                                                std::vector<uint8_t> *owned) {
    if (async_submit_enabled_) {
        std::exception_ptr err;
        uint64_t ticket = 0;
        {
            std::unique_lock qlock(submit_q_mutex_);
            wait_submit_cv_pumping_events(qlock, [this] {
                return submit_worker_stop_ || submit_queue_.size() < FramesInFlight - 1;
            });
            err = submit_error_;
            if (!submit_worker_stop_) {
                std::vector<uint8_t> buf;
                if (!submit_buf_pool_.empty()) {
                    buf = std::move(submit_buf_pool_.back());
                    submit_buf_pool_.pop_back();
                }
                if (owned) buf.swap(*owned);
                else buf.assign(stream.begin(), stream.end());
                ticket = next_ticket_++;
                queued_ticket_ = ticket;
                PendingSubmit job;
                job.is_present = false;
                job.ticket = ticket;
                job.origin_mode = origin_mode;
                job.stream = std::move(buf);
                submit_queue_.push_back(std::move(job));
            }
        }
        if (err) std::rethrow_exception(err);
        submit_q_cv_.notify_one();
        return ticket;
    }
    std::unique_lock lock(mutex_);
    const uint64_t ticket = next_ticket_++;
    return execute_submit_locked(lock, ticket, origin_mode, stream);
}

uint64_t VulkanNvnEngine::execute_submit_locked(std::unique_lock<std::mutex> &lock, uint64_t ticket,
                                                uint32_t origin_mode, std::span<const uint8_t> stream) {
    auto &slot = frames_[current_frame_];
    {
        // The submit worker waits for its slot without the engine lock: only the worker uses the
        // frame slots while it runs, and the game thread's callbacks (shaders, textures, pool
        // invalidation) would otherwise wait on GPU latency. A synchronous submit keeps the lock.
        const bool unlock = std::this_thread::get_id() == submit_worker_.get_id() && lock.owns_lock() &&
                            vkGetFenceStatus(device_, slot.fence) == VK_NOT_READY;
        if (unlock) lock.unlock();
        // A GPU hang shows up here as a fence that never signals. Report what the slot was doing
        // every 2 s so a driver reset that kills the process still leaves a trail in the log.
        VkResult wr = VK_TIMEOUT;
        for (unsigned waited = 0; wr == VK_TIMEOUT; ++waited) {
            wr = vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, 2'000'000'000ull);
            if (wr == VK_TIMEOUT) {
                std::cerr << "[PC Vulkan] GPU busy for " << (waited + 1) * 2 << "s on slot " << current_frame_
                          << " (submit=" << slot.crumb_epoch << ", parts=" << slot.crumb_parts
                          << ", draws=" << slot.crumb_draws << ", dispatches=" << slot.crumb_dispatches
                          << ", last_vs=" << (slot.crumb_vs.empty() ? "-" : slot.crumb_vs)
                          << ", last_fs=" << (slot.crumb_fs.empty() ? "-" : slot.crumb_fs)
                          << ", last_cs=" << (slot.crumb_cs.empty() ? "-" : slot.crumb_cs) << ")\n";
            }
        }
        if (unlock) lock.lock();
        vk_check_dev(wr, "wait frame slot fence");
    }
    {
        std::unique_lock flock(fence_mutex_);
        if (slot.fence_waiters > 0)
            fence_waiter_cv_.wait(flock, [&] { return slot.fence_waiters == 0; });
        complete_through_fence_locked(slot.fence_ticket, true);
        slot.fence_ticket = 0;
    }
    if (slot.ts_parts > 0 && slot.ts_pool && timestamp_period_ns_ > 0.0f) {
        const uint32_t parts = std::min(slot.ts_parts, MaxSubmitParts);
        uint64_t ts[MaxSubmitParts * 2]{};
        if (vkGetQueryPoolResults(device_, slot.ts_pool, 0, parts * 2u, parts * 2u * sizeof(uint64_t),
                                  ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            uint64_t total_ticks = 0;
            for (uint32_t p = 0; p < parts; ++p) {
                const uint64_t t0 = ts[p * 2u];
                const uint64_t t1 = ts[p * 2u + 1u];
                if (t1 >= t0) total_ticks += (t1 - t0);
            }
            const double gms = double(total_ticks) * double(timestamp_period_ns_) * 1e-6;
            acc_gpu_ms_ += gms;
            last_submit_gpu_ms_ = gms;
        }
        slot.ts_parts = 0;
    }
    poll_completed_fences();
    flush_deferred_buffers(completed_ticket_atomic_.load(std::memory_order_acquire));
    // Images are released only here, under mutex_ (texture blocks, cached_image_bytes_).
    flush_deferred_textures(completed_ticket_atomic_.load(std::memory_order_acquire));
    vk_check(vkResetFences(device_, 1, &slot.fence), "reset frame slot fence", &device_lost_);
    vk_check(vkResetCommandPool(device_, slot.cmd_pool, 0), "reset frame command pool", &device_lost_);
    // Persist descriptor sets across frames whenever no referenced image/pool/overflow buffer
    // was destroyed and the pool still has ample headroom. Dynamic UBOs keep staging-ring offsets
    // out of the set contents, so cross-frame hit rates stay near 95-99%.
    if (slot.desc_resource_epoch != desc_resource_epoch_ ||
        slot.used_overflow_staging ||
        slot.desc_cache_count >= 12288 ||
        !slot.overflow_desc_pools.empty()) {
        reset_slot_descriptors(slot);
    }
    slot.support_buf = VK_NULL_HANDLE;
    slot.support_off = 0;
    slot.cached_c0 = {};
    slot.cached_c2 = {};
    slot.cached_cbsize = {};
    slot.cbsize_tables.clear();
    slot.staging_cursor = 0;
    pending_ub_updates_.clear();
    pending_ub_data_.clear();
    dirty_ub_pages_.clear();
    dirty_ub_min_page_ = UINT64_MAX;
    dirty_ub_max_page_ = 0;
    // The page table is a per-submission index, so it is emptied with the buckets it names; a run
    // that grew it keeps the allocation for the next submission.
    if (ub_page_table_count_ != 0) std::fill(ub_page_table_.begin(), ub_page_table_.end(), UbPageEntry{});
    ub_page_table_count_ = 0;
    ub_page_buckets_.clear();
    if (ub_page_buckets_.capacity() > 4096) ub_page_buckets_.shrink_to_fit();
    pending_unflushed_ubs_ = 0;
    for (auto &ob : slot.overflow_staging) destroy_buffer(ob);
    slot.overflow_staging.clear();
    slot.overflow_staging_cursor = 0;
    ++submit_epoch_;
    drain_pending_flushes_locked();

    active_slot_ = &slot;
    draws_at_submit_start_ = stats_.draws;
    dispatches_at_submit_start_ = stats_.dispatches;
    active_cmd_ = slot.part_cmds[0];
    part_idx_ = 0;
    part_draws_ = 0;
    ++acc_parts_;
    last_barrier_cmd_ = VK_NULL_HANDLE;
    last_barrier_epoch_ = 0;
    last_barrier_bits_ = 0;
    active_submit_ticket_ = ticket;
    ++feedback_epoch_;
    current_origin_ = origin_mode;
    in_render_pass_ = false;
    last_bound_pipe_ = VK_NULL_HANDLE;
    last_bound_gfx_dset_ = VK_NULL_HANDLE;
    last_bound_gfx_layout_ = VK_NULL_HANDLE;
    last_bound_dyn_count_ = 0;
    prepared_tex_layout_ = nullptr;
    invalidate_desc_fastpath();
    dyn_valid_ = false;
    dyn_alpha_valid_ = false;
    dyn_depth_valid_ = false;
    dyn_color_valid_ = false;
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    dyn_vin_valid_ = false;
#endif
    dyn_vp_dirty_ = true;

    // Pre-scan stream for SAMPLES_PASSED occlusion spans so vkCmdBeginQuery is only
    // skipped for draws immediately followed by a ResetCounter(SAMPLES_PASSED) in this
    // submission. Once SAMPLES_PASSED has been used, draws after the last op stay counted
    // because the next submission may ReportCounter(SAMPLES_PASSED) (matches nvn_mtl.m).
    same_submit_counters_.clear();
    occ_span_needed_.clear();
    occ_span_cursor_ = 0;
    {
        occ_events_scratch_.clear();
        auto &events = occ_events_scratch_; // 0 = reset, 1 = report
        const uint8_t *p = stream.data();
        size_t rem = stream.size();
        while (rem >= sizeof(op_hdr)) {
            op_hdr h{};
            std::memcpy(&h, p, sizeof h);
            if (h.size < sizeof h || h.size > rem || (h.size & 7u)) break;
            if (h.op == OP_END) break;
            const uint8_t *pay = p + sizeof h;
            const size_t len = h.size - sizeof h;
            if (h.op == OP_RESET_COUNTER && len >= 8) {
                uint64_t type = 0;
                std::memcpy(&type, pay, 8);
                if (type == NVN_COUNTER_TYPE_SAMPLES_PASSED) events.push_back(0);
            } else if (h.op == OP_REPORT_COUNTER && len >= 16) {
                uint64_t type = 0;
                std::memcpy(&type, pay, 8);
                if (type == NVN_COUNTER_TYPE_SAMPLES_PASSED) events.push_back(1);
            }
            p += h.size;
            rem -= h.size;
        }
        if (occ_enabled_ || !events.empty()) {
            occ_span_needed_.assign(events.size() + 1, false);
            bool report_ahead = true;
            occ_span_needed_[events.size()] = report_ahead;
            for (size_t i = events.size(); i-- > 0;) {
                report_ahead = (events[i] == 1);
                occ_span_needed_[i] = report_ahead;
            }
        }
    }
    occ_needed_ = !occ_span_needed_.empty() && occ_span_needed_[0];

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "vkBeginCommandBuffer", &device_lost_);
    slot.occ_next = 0;
    occ_active_ = false;
    occ_pending_queries_.clear();
    if (slot.occ_pool && slot.occ_used > 0) {
        vkCmdResetQueryPool(slot.cmd, slot.occ_pool, 0, slot.occ_used);
        slot.occ_used = 0;
    }
    if (slot.ts_pool) {
        vkCmdResetQueryPool(slot.cmd, slot.ts_pool, 0, MaxSubmitParts * 2u);
        vkCmdWriteTimestamp(slot.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, slot.ts_pool, 0);
    }
    sync_mirrored_pools(slot.cmd);

    pc_nvn_replay_state rs{};
    rs.context = this;
    rs.vertex_bindings = max_vertex_bindings_;
    rs.pipeline = &pipeline_state_;
    rs.resolve = [](void *c, uint64_t a, VkBufferUsageFlags u, pc_nvn_buffer *r) {
        static_cast<VulkanNvnEngine *>(c)->resolve_guest_buffer(a, u, r);
    };
    rs.bind_program = [](void *c, VkCommandBuffer cmd, const void *p, int32_t s) {
        return static_cast<VulkanNvnEngine *>(c)->cb_bind_program(cmd, p, s);
    };
    rs.prepare_draw = [](void *c, VkCommandBuffer cmd, uint32_t pr, const pc_nvn_pipeline_state *ps) {
        return static_cast<VulkanNvnEngine *>(c)->cb_prepare_draw(cmd, pr, ps);
    };
    rs.ensure_draw_pass = [](void *c, VkCommandBuffer cmd) {
        return static_cast<VulkanNvnEngine *>(c)->ensure_render_pass(cmd);
    };
    rs.set_render_targets = [](void *c, VkCommandBuffer cmd, const p_set_rt *rt, const uint8_t *sn, size_t n) {
        return static_cast<VulkanNvnEngine *>(c)->cb_set_rt(cmd, rt, sn, n);
    };
    rs.clear_color = [](void *c, VkCommandBuffer cmd, const p_clear_color *cl) {
        return static_cast<VulkanNvnEngine *>(c)->cb_clear_color(cmd, cl);
    };
    rs.clear_depth_stencil = [](void *c, VkCommandBuffer cmd, const p_clear_ds *cl) {
        return static_cast<VulkanNvnEngine *>(c)->cb_clear_ds(cmd, cl);
    };
    rs.trace_op = [](void *c, uint32_t op, uint32_t size) {
        auto &engine = *static_cast<VulkanNvnEngine *>(c);
        trace_replay_op(op, size);
        if (!engine.rec_prof_sample_) return;
        // The hook fires before each record, so the time since the previous call belongs to the
        // record that just finished. That attributes the replay loop's own cost by operation.
        const auto now = RecPhase::Clock::now();
        if (engine.rec_prof_op_open_ && engine.rec_prof_last_op_ < engine.rec_prof_op_ms_.size()) {
            engine.rec_prof_op_ms_[engine.rec_prof_last_op_] +=
                std::chrono::duration<double, std::milli>(now - engine.rec_prof_op_t_).count();
            ++engine.rec_prof_op_n_[engine.rec_prof_last_op_];
        }
        engine.rec_prof_last_op_ = op < engine.rec_prof_op_ms_.size() ? op : 0;
        engine.rec_prof_op_t_ = now;
        engine.rec_prof_op_open_ = true;
    };
    rs.set_viewports = [](void *c, VkCommandBuffer cmd, const p_viewports *vp) {
        return static_cast<VulkanNvnEngine *>(c)->cb_set_viewports(cmd, vp);
    };
    rs.set_scissor = [](void *c, VkCommandBuffer cmd, const p_scissor *sc) {
        return static_cast<VulkanNvnEngine *>(c)->cb_set_scissor(cmd, sc);
    };
    rs.set_depth_range = [](void *c, VkCommandBuffer cmd, const p_depth_range *dr) {
        return static_cast<VulkanNvnEngine *>(c)->cb_set_depth_range(cmd, dr);
    };
    rs.bind_ubo = [](void *c, VkCommandBuffer, int32_t st, int32_t idx, uint64_t a, uint64_t sz) -> const char * {
        auto &e = *static_cast<VulkanNvnEngine *>(c);
        if (st & 0x10000) {
            const int32_t real_st = st & 0xffff;
            const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(sz, 32ull));
            if (real_st < 0 || real_st >= 6 || !a || !count) return nullptr;
            const size_t bytes = size_t(count) * sizeof(NVNbufferRange);
            const auto src = e.horizon_.arena.readable_prefix(a, bytes);
            if (src.size() != bytes) return nullptr;
            auto rounded_ubo_sz = [](uint64_t addr, uint64_t size) -> uint32_t {
                if (!addr || !size) return 0u;
                return static_cast<uint32_t>(std::min<uint64_t>((size + 255ull) & ~255ull, 65536ull));
            };
            bool changed = false;
            bool size_changed = false;
            for (uint32_t i = 0; i < count; ++i) {
                const int32_t slot_i = idx + static_cast<int32_t>(i);
                if (slot_i < 0 || slot_i >= 16) continue;
                NVNbufferRange range{};
                std::memcpy(&range, src.data() + size_t(i) * sizeof range, sizeof range);
                auto &slot = e.bound_ubos_[real_st][slot_i];
                if (slot.addr != range.address || slot.size != range.size) {
                    if (rounded_ubo_sz(slot.addr, slot.size) != rounded_ubo_sz(range.address, range.size))
                        size_changed = true;
                    slot = {range.address, range.size};
                    changed = true;
                }
            }
            if (changed) ++e.ubo_gen_[real_st];
            if (size_changed) ++e.ubo_size_gen_[real_st];
            return nullptr;
        }
        if (st >= 0 && st < 6 && idx >= 0 && idx < 16) {
            auto &slot = e.bound_ubos_[st][idx];
            if (slot.addr != a || slot.size != sz) {
                const uint32_t old_r = (slot.addr && slot.size)
                    ? static_cast<uint32_t>(std::min<uint64_t>((slot.size + 255ull) & ~255ull, 65536ull)) : 0u;
                const uint32_t new_r = (a && sz)
                    ? static_cast<uint32_t>(std::min<uint64_t>((sz + 255ull) & ~255ull, 65536ull)) : 0u;
                slot = {a, sz};
                ++e.ubo_gen_[st];
                if (old_r != new_r) ++e.ubo_size_gen_[st];
            }
        }
        return nullptr;
    };
    rs.bind_ssbo = [](void *c, VkCommandBuffer, int32_t st, int32_t idx, uint64_t a, uint64_t sz) -> const char * {
        auto &e = *static_cast<VulkanNvnEngine *>(c);
        if (st & 0x10000) {
            const int32_t real_st = st & 0xffff;
            const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(sz, 32ull));
            if (real_st < 0 || real_st >= 6 || !a || !count) return nullptr;
            const size_t bytes = size_t(count) * sizeof(NVNbufferRange);
            const auto src = e.horizon_.arena.readable_prefix(a, bytes);
            if (src.size() != bytes) return nullptr;
            bool changed = false;
            for (uint32_t i = 0; i < count; ++i) {
                const int32_t slot_i = idx + static_cast<int32_t>(i);
                if (slot_i < 0 || slot_i >= 16) continue;
                NVNbufferRange range{};
                std::memcpy(&range, src.data() + size_t(i) * sizeof range, sizeof range);
                auto &slot = e.bound_ssbos_[real_st][slot_i];
                if (slot.addr != range.address || slot.size != range.size) {
                    slot = {range.address, range.size};
                    changed = true;
                }
            }
            if (changed) ++e.ssbo_gen_;
            return nullptr;
        }
        if (st >= 0 && st < 6 && idx >= 0 && idx < 16) {
            auto &slot = e.bound_ssbos_[st][idx];
            if (slot.addr != a || slot.size != sz) {
                slot = {a, sz};
                ++e.ssbo_gen_;
            }
        }
        return nullptr;
    };
    rs.bind_handles = [](void *c, VkCommandBuffer, uint32_t op, const p_bind_handles *h) -> const char * {
        auto &e = *static_cast<VulkanNvnEngine *>(c);
        if (h->stage < 0 || h->stage >= 6 || h->n <= 0) return nullptr;
        std::array<uint64_t, 64> deferred{};
        const uint64_t *vals = h->h;
        int32_t count = h->n;
        if (h->defer) {
            if (count > static_cast<int32_t>(deferred.size())) count = static_cast<int32_t>(deferred.size());
            const size_t bytes = static_cast<size_t>(count) * sizeof(uint64_t);
            const auto src = e.horizon_.arena.readable_prefix(h->src, bytes);
            if (src.size() != bytes) return nullptr;
            std::memcpy(deferred.data(), src.data(), bytes);
            vals = deferred.data();
        }
        bool changed = false;
        for (int32_t i = 0; i < count; ++i) {
            const int32_t slot_i = h->first + i;
            if (op == OP_BIND_TEX && slot_i >= 0 && slot_i < 256) {
                if (e.bound_textures_[h->stage][slot_i] != vals[i]) { e.bound_textures_[h->stage][slot_i] = vals[i]; changed = true; }
            } else if (op == OP_BIND_SAMP && slot_i >= 0 && slot_i < 128) {
                if (e.bound_samplers_[h->stage][slot_i] != vals[i]) { e.bound_samplers_[h->stage][slot_i] = vals[i]; changed = true; }
            } else if (op == OP_BIND_IMG && slot_i >= 0 && slot_i < 16) {
                if (e.bound_images_[h->stage][slot_i] != vals[i]) { e.bound_images_[h->stage][slot_i] = vals[i]; changed = true; }
            }
        }
        if (changed) ++e.handle_gen_[h->stage];
        return nullptr;
    };
    rs.set_pool = [](void *c, uint32_t op, uint64_t addr) -> const char * {
        auto &e = *static_cast<VulkanNvnEngine *>(c);
        if (op == OP_SET_TEX_POOL) e.bound_tex_pool_ = addr;
        else if (op == OP_SET_SAMP_POOL) e.bound_samp_pool_ = addr;
        return nullptr;
    };
    rs.update_ub = [](void *c, VkCommandBuffer cmd, uint64_t d, const void *p, uint64_t n) {
        return static_cast<VulkanNvnEngine *>(c)->cb_update_ub(cmd, d, p, n);
    };
    rs.copy_b2b = [](void *c, VkCommandBuffer cmd, uint64_t s, uint64_t d, uint64_t n) {
        return static_cast<VulkanNvnEngine *>(c)->cb_copy_b2b(cmd, s, d, n);
    };
    rs.copy_b2t = [](void *c, VkCommandBuffer cmd, const p_copy_b2t *cp, const void *ts, const p_copy_strides *cs) {
        return static_cast<VulkanNvnEngine *>(c)->cb_copy_b2t(cmd, cp, ts, cs);
    };
    rs.copy_t2b = [](void *c, VkCommandBuffer cmd, const p_copy_b2t *cp, const void *ts, const p_copy_strides *cs) {
        return static_cast<VulkanNvnEngine *>(c)->cb_copy_t2b(cmd, cp, ts, cs);
    };
    rs.copy_t2t = [](void *c, VkCommandBuffer cmd, const p_copy_t2t *cp, const void *ss, const void *ds) {
        return static_cast<VulkanNvnEngine *>(c)->cb_copy_t2t(cmd, cp, ss, ds);
    };
    rs.clear_buffer = [](void *c, VkCommandBuffer cmd, const p_clear_buf *cb) {
        return static_cast<VulkanNvnEngine *>(c)->cb_clear_buf(cmd, cb);
    };
    rs.clear_texture = [](void *c, VkCommandBuffer cmd, const p_clear_tex *ct, const void *ts) {
        return static_cast<VulkanNvnEngine *>(c)->cb_clear_tex(cmd, ct, ts);
    };
    rs.dispatch_compute = [](void *c, VkCommandBuffer cmd, const p_dispatch *dp) {
        return static_cast<VulkanNvnEngine *>(c)->cb_dispatch(cmd, dp);
    };
    rs.barrier = [](void *c, VkCommandBuffer cmd, int32_t bits) {
        return static_cast<VulkanNvnEngine *>(c)->cb_barrier(cmd, bits);
    };
    rs.signal_event = [](void *c, VkCommandBuffer cmd, uint64_t a, uint32_t m, uint32_t v) {
        return static_cast<VulkanNvnEngine *>(c)->cb_signal_event(cmd, a, m, v);
    };
    rs.reset_counter = [](void *c, VkCommandBuffer cmd, uint64_t t) {
        return static_cast<VulkanNvnEngine *>(c)->cb_reset_counter(cmd, t);
    };
    rs.report_counter = [](void *c, VkCommandBuffer cmd, uint64_t t, uint64_t a) {
        return static_cast<VulkanNvnEngine *>(c)->cb_report_counter(cmd, t, a);
    };
    rs.draw_texture = [](void *c, VkCommandBuffer cmd, const p_draw_tex *dt) {
        return static_cast<VulkanNvnEngine *>(c)->cb_draw_tex(cmd, dt);
    };
    rs.prepare_indices = [](void *c, int32_t pr, int32_t it, uint64_t ib, int32_t cnt, int32_t fst,
                            uint32_t pre, uint32_t pri, pc_nvn_buffer *ob, VkIndexType *ot, uint32_t *oc) {
        return static_cast<VulkanNvnEngine *>(c)->cb_prepare_indices(pr, it, ib, cnt, fst, pre, pri, ob, ot, oc);
    };
    rs.read_u32 = [](void *c, uint64_t a) {
        return static_cast<VulkanNvnEngine *>(c)->cb_read_u32(a);
    };
    rs.eval_render_cond = [](void *c, int32_t m, uint64_t a) {
        return static_cast<VulkanNvnEngine *>(c)->cb_eval_render_cond(m, a);
    };
    rs.maybe_split = [](void *c, VkCommandBuffer cmd, int *rebind) {
        auto &engine = *static_cast<VulkanNvnEngine *>(c);
        RecPhase ph(engine.rec_prof_sample_, &engine.rec_prof_split_ms_);
        return engine.cb_maybe_split(cmd, rebind);
    };
    rs.draw_emit_ns = rec_prof_sample_ ? &rec_prof_draw_emit_ns_ : nullptr;
    rs.draw_emit_count = rec_prof_sample_ ? &rec_prof_draw_emit_n_ : nullptr;

    rec_prof_sample_ = rec_prof_on_ && (rec_prof_submits_++ % rec_prof_stride_) == 0;
    if (rec_prof_sample_) ++rec_prof_sampled_;
    const auto t_rec0 = std::chrono::steady_clock::now();
    const uint64_t passes_before = acc_passes_;
    const uint64_t ubs_before = acc_ub_updates_;
    const bool frame_dump = passdump_active_;
    if (passdump_submit_ && submit_epoch_ == passdump_submit_) {
        passdump_active_ = true;
        std::cerr << "[PD] SUBMIT " << submit_epoch_ << '\n';
    }
    const char *replay_err = pc_nvn_replay(active_cmd_, stream.data(), stream.size(), active_rt_extent_, &rs);
    if (rec_prof_sample_ && rec_prof_op_open_ && rec_prof_last_op_ < rec_prof_op_ms_.size()) {
        rec_prof_op_ms_[rec_prof_last_op_] += std::chrono::duration<double, std::milli>(
            RecPhase::Clock::now() - rec_prof_op_t_).count();
        ++rec_prof_op_n_[rec_prof_last_op_];
        rec_prof_op_open_ = false;
    }
    passdump_active_ = frame_dump;
    VkCommandBuffer final_cmd = active_cmd_;
    flush_pending_ub_updates(final_cmd);
    end_render_pass(final_cmd);
    if (!occ_pending_queries_.empty()) {
        std::lock_guard flock(fence_mutex_);
        slot.occ_reports.push_back({
            FrameSlot::PendingOccReport::Kind::Fold, 0, 0, std::move(occ_pending_queries_)
        });
        occ_pending_queries_.clear();
    }
    slot.occ_used = slot.occ_next;
    const double rec_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rec0).count();
    acc_rec_ms_ += rec_ms;
    last_submit_rec_ms_ = rec_ms;
    last_submit_passes_ = static_cast<uint32_t>(acc_passes_ - passes_before);
    last_submit_ubs_ = static_cast<uint32_t>(acc_ub_updates_ - ubs_before);
    ++acc_submits_;
    if (slot.ts_pool) {
        vkCmdWriteTimestamp(final_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slot.ts_pool, part_idx_ * 2u + 1u);
        slot.ts_parts = part_idx_ + 1u;
    }
    // Ensure all GPU writes (T2B readbacks, compute SSBOs, event/counter updates) are visible to CPU on fence signal.
    {
        VkMemoryBarrier host_vis{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host_vis.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        host_vis.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(final_cmd,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &host_vis, 0, nullptr, 0, nullptr);
    }
    active_slot_ = nullptr;
    active_cmd_ = VK_NULL_HANDLE;
    active_submit_ticket_ = 0;
    if (replay_err) {
        vkEndCommandBuffer(final_cmd);
        throw std::runtime_error(std::string("[RED] Vulkan NVN replay error: ") + replay_err);
    }

    vk_check_dev(vkEndCommandBuffer(final_cmd), "vkEndCommandBuffer");

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &final_cmd;
    slot.crumb_epoch = submit_epoch_;
    slot.crumb_parts = part_idx_ + 1;
    slot.crumb_draws = static_cast<uint32_t>(stats_.draws - draws_at_submit_start_);
    slot.crumb_dispatches = static_cast<uint32_t>(stats_.dispatches - dispatches_at_submit_start_);
    slot.crumb_vs = last_draw_vs_ ? last_draw_vs_->key : std::string();
    slot.crumb_fs = last_draw_fs_ ? last_draw_fs_->key : std::string();
    slot.crumb_cs = last_dispatch_cs_ ? last_dispatch_cs_->key : std::string();
    vk_check_dev(submit_graphics(si, slot.fence), "vkQueueSubmit");

    {
        std::lock_guard flock(fence_mutex_);
        slot.fence_ticket = ticket;
    }
    // Reserved tickets can still be queued on the CPU when a pool is released.
    last_gpu_ticket_ = ticket;
    if (!async_submit_enabled_ && !slot.host_events.empty()) {
        vk_check_dev(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait host event fence");
        complete_through(ticket);
    }
    current_frame_ = (current_frame_ + 1) % FramesInFlight;
    ++stats_.submissions;
    return ticket;
}

void VulkanNvnEngine::flush_queue(uint64_t) {
    // Submissions are already flushed to VkQueue asynchronously on SubmitCommands.
}

void VulkanNvnEngine::complete_through_fence_locked(uint64_t fence_ticket, bool has_engine_mutex) {
    (void)has_engine_mutex;
    if (fence_ticket <= completed_ticket_) return;

    // A fence completes prior submissions on the same queue. Apply any staging
    // copies and occlusion query reports in submission order so repeated writes
    // leave the newest data in RAM and known_counters_.
    std::array<FrameSlot *, FramesInFlight> completed{};
    size_t count = 0;
    for (auto &slot : frames_)
        if (slot.fence_ticket && slot.fence_ticket <= fence_ticket &&
            (!slot.linear_readbacks.empty() || !slot.occ_reports.empty() || !slot.host_events.empty()))
            completed[count++] = &slot;
    std::sort(completed.begin(), completed.begin() + count,
              [](const FrameSlot *a, const FrameSlot *b) { return a->fence_ticket < b->fence_ticket; });
    for (size_t i = 0; i < count; ++i) {
        auto &slot = *completed[i];
        auto &readbacks = slot.linear_readbacks;
        for (const auto &copy : readbacks) {
            const size_t bytes = size_t(copy.pitch) * (copy.rows - 1) + copy.row_bytes;
            auto guest = horizon_.arena.writable(copy.address, bytes);
            if (guest.size() != bytes) continue;
            if (copy.pixels) {
                for (uint32_t y = 0; y < copy.rows; ++y)
                    std::memcpy(guest.data() + size_t(y) * copy.pitch,
                                copy.pixels + size_t(y) * copy.row_bytes, copy.row_bytes);
            } else {
                for (size_t off = 0; off < bytes; off += sizeof(copy.fill_value))
                    std::memcpy(guest.data() + off, &copy.fill_value, sizeof(copy.fill_value));
            }
        }
        readbacks.clear();
        if (!slot.occ_reports.empty()) {
            std::vector<uint64_t> qres;
            if (slot.occ_pool && slot.occ_next > 0) {
                qres.assign(slot.occ_next, 0ull);
                const VkResult result = vkGetQueryPoolResults(
                    device_, slot.occ_pool, 0, slot.occ_next, qres.size() * sizeof(uint64_t),
                    qres.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                if (result != VK_SUCCESS)
                    std::cerr << "[PC Vulkan] occlusion results ticket=" << slot.fence_ticket
                              << " VkResult=" << result << '\n';
            }
            for (const auto &rep : slot.occ_reports) {
                if (rep.kind == FrameSlot::PendingOccReport::Kind::Zero) {
                    occ_running_total_ = 0;
                    continue;
                }
                uint64_t delta = 0;
                for (uint32_t q : rep.queries) {
                    if (q < qres.size()) delta += qres[q];
                }
                occ_running_total_ += delta;
                if (rep.kind == FrameSlot::PendingOccReport::Kind::Report) {
                    known_counters_[rep.addr] = occ_running_total_;
                    if (auto it = inflight_counters_.find(rep.addr); it != inflight_counters_.end()) {
                        if (it->second <= 1) inflight_counters_.erase(it);
                        else --it->second;
                        inflight_counter_count_.fetch_sub(1, std::memory_order_release);
                    }
                    if (occ_trace_start_ && slot.fence_ticket >= occ_trace_start_ && log_occ_count_ < 200) {
                        ++log_occ_count_;
                        std::cerr << "[OCC] #" << log_occ_count_ << " ticket=" << slot.fence_ticket
                                  << " addr=0x" << std::hex << rep.addr << std::dec
                                  << " nq=" << rep.queries.size() << '/' << slot.occ_next << " delta=" << delta
                                  << " total=" << occ_running_total_ << "\n";
                    }
                    write_counter_host(rep.addr, occ_running_total_, rep.timestamp);
                }
            }
            slot.occ_reports.clear();
        }
        for (const auto &signal : slot.host_events) {
            const auto bytes = horizon_.arena.writable(signal.address, sizeof(uint32_t));
            if (bytes.size() != sizeof(uint32_t) || signal.address % alignof(uint32_t)) continue;
            const std::atomic_ref<uint32_t> value(*reinterpret_cast<uint32_t *>(bytes.data()));
            if (signal.mode == NVN_EVENT_SIGNAL_MODE_ADD) value.fetch_add(signal.value, std::memory_order_release);
            else value.store(signal.value, std::memory_order_release);
        }
        if (!slot.host_events.empty()) {
            pending_host_events_.fetch_sub(slot.host_events.size(), std::memory_order_release);
            slot.host_events.clear();
        }
    }
    completed_ticket_ = fence_ticket;
    completed_ticket_atomic_.store(completed_ticket_, std::memory_order_release);
}

void VulkanNvnEngine::complete_through(uint64_t fence_ticket) {
    {
        std::lock_guard flock(fence_mutex_);
        complete_through_fence_locked(fence_ticket, true);
    }
    flush_deferred_buffers(fence_ticket);
}

void VulkanNvnEngine::finish_queue(uint64_t) {
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    if (!device_) return;
    vk_check_dev(wait_graphics_idle(), "vkQueueWaitIdle");
    complete_through(last_gpu_ticket_);
}

void VulkanNvnEngine::poll_host_events() {
    if (!pending_host_events_.load(std::memory_order_acquire)) return;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (lock.owns_lock()) poll_completed_fences();
}

uint32_t VulkanNvnEngine::wait_fence(uint64_t fence_ticket, uint64_t timeout_ns) {
    if (!fence_ticket || fence_ticket <= completed_ticket_atomic_.load(std::memory_order_acquire)) {
        spin_wait_misses_.store(0, std::memory_order_relaxed);
        return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
    }
    if (submit_failed_.load(std::memory_order_acquire)) return NVN_SYNC_WAIT_RESULT_FAILED;
    const auto t_wait0 = (timeout_ns > 0) ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    auto record_wait = [&]() {
        if (timeout_ns > 0) {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t_wait0).count();
            if (us > 0) {
                acc_wait_us_.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
                total_wait_us_.fetch_add(static_cast<uint64_t>(us), std::memory_order_relaxed);
            }
        }
    };
    auto throttle_zero_poll = [&]() {
        const uint32_t misses = spin_wait_misses_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (misses >= 16)
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        else if (misses >= 4)
            std::this_thread::yield();
    };
    if (async_submit_enabled_ && fence_ticket > submitted_ticket_.load(std::memory_order_acquire)) {
        if (timeout_ns == 0) {
            throttle_zero_poll();
            return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
        }
        std::unique_lock qlock(submit_q_mutex_);
        auto ready = [this, fence_ticket] {
            return submit_worker_stop_ || submitted_ticket_.load(std::memory_order_acquire) >= fence_ticket;
        };
        if (timeout_ns >= (UINT64_MAX / 2)) {
            wait_submit_cv_pumping_events(qlock, ready);
        } else {
            if (!submit_done_cv_.wait_for(qlock, std::chrono::nanoseconds(timeout_ns), ready)) {
                record_wait();
                return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
            }
        }
        if (submit_failed_.load(std::memory_order_acquire)) return NVN_SYNC_WAIT_RESULT_FAILED;
    }
    // Never acquire mutex_ here! Use fence_mutex_ (held for ~50 ns) so the game thread
    // never stalls waiting for submit_worker_ to finish recording the next frame.
    FrameSlot *target_slot = nullptr;
    VkFence fence = VK_NULL_HANDLE;
    {
        std::lock_guard flock(fence_mutex_);
        if (fence_ticket <= completed_ticket_) {
            spin_wait_misses_.store(0, std::memory_order_relaxed);
            record_wait();
            return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
        }
        for (auto &slot : frames_) {
            if (slot.fence_ticket == fence_ticket) {
                target_slot = &slot;
                break;
            }
        }
        if (!target_slot || !target_slot->fence) {
            spin_wait_misses_.store(0, std::memory_order_relaxed);
            record_wait();
            return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
        }
        fence = target_slot->fence;
        ++target_slot->fence_waiters;
    }

    VkResult res = vkGetFenceStatus(device_, fence);
    if (res == VK_NOT_READY && timeout_ns > 0) {
        constexpr uint64_t kPumpSliceNs = 50'000'000ull;
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
        if (glfw_window_ && std::this_thread::get_id() == window_thread_id_ && timeout_ns > kPumpSliceNs) {
            const bool infinite = timeout_ns >= (UINT64_MAX / 2);
            uint64_t remaining = timeout_ns;
            for (;;) {
                const uint64_t slice = infinite ? kPumpSliceNs : std::min(remaining, kPumpSliceNs);
                res = vkWaitForFences(device_, 1, &fence, VK_TRUE, slice);
                if (res != VK_TIMEOUT) break;
                pump_window_events_if_owner();
                if (!infinite) {
                    if (remaining <= slice) break;
                    remaining -= slice;
                }
            }
        } else
#endif
        {
            res = vkWaitForFences(device_, 1, &fence, VK_TRUE, timeout_ns);
        }
    } else if (res == VK_NOT_READY) {
        res = VK_TIMEOUT;
    }

    if (res == VK_SUCCESS) {
        spin_wait_misses_.store(0, std::memory_order_relaxed);
        if (non_imported_cpu_pools_.load(std::memory_order_acquire) == 0) {
            std::lock_guard flock(fence_mutex_);
            complete_through_fence_locked(fence_ticket, false);
            if (--target_slot->fence_waiters == 0)
                fence_waiter_cv_.notify_all();
        } else {
            // Rare fallback for GPUs without external_memory_host: release fence_waiters first to
            // preserve lock ordering (mutex_ -> fence_mutex_).
            {
                std::lock_guard flock(fence_mutex_);
                if (--target_slot->fence_waiters == 0)
                    fence_waiter_cv_.notify_all();
            }
            std::lock_guard lock(mutex_);
            complete_through(fence_ticket);
        }
        record_wait();
        return NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED;
    }

    {
        std::lock_guard flock(fence_mutex_);
        if (--target_slot->fence_waiters == 0)
            fence_waiter_cv_.notify_all();
    }
    if (res == VK_TIMEOUT) {
        if (timeout_ns == 0) throttle_zero_poll();
        else record_wait();
        return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    }
    if (res == VK_ERROR_DEVICE_LOST) {
        std::lock_guard lock(mutex_);
        log_device_fault("wait_fence");
    }
    record_wait();
    return NVN_SYNC_WAIT_RESULT_FAILED;
}

void VulkanNvnEngine::wait_window_present() {
#ifdef INKYPAINT_PC_WINDOW
    if (!present_posted_) return;
    std::unique_lock lock(present_mutex_);
    present_cv_.wait(lock, [this] { return !present_pending_; });
    const auto [submitted, presented] = present_result_;
    present_posted_ = false;
    lock.unlock();
    vk_check_dev(submitted, "submit present");
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) {
        present_needs_recreate_ = true;
    } else {
        vk_check_dev(presented, "queue present");
    }
#endif
}

VkResult VulkanNvnEngine::submit_graphics(const VkSubmitInfo &info, VkFence fence) {
    if (present_queue_ == queue_) wait_window_present();
    return vkQueueSubmit(queue_, 1, &info, fence);
}

VkResult VulkanNvnEngine::wait_graphics_idle() {
    if (present_queue_ == queue_) wait_window_present();
    return vkQueueWaitIdle(queue_);
}

VkResult VulkanNvnEngine::wait_device_idle() {
    wait_window_present();
    return vkDeviceWaitIdle(device_);
}

#ifdef INKYPAINT_PC_WINDOW
void VulkanNvnEngine::start_present_worker() {
    present_worker_ = std::thread([this] {
        std::unique_lock lock(present_mutex_);
        for (;;) {
            present_cv_.wait(lock, [this] { return present_pending_ || present_stopping_; });
            if (!present_pending_) return;
            const auto job = present_job_;
            lock.unlock();
            const auto submitted = present_queue_ == queue_ ? submit_window_blit(job) : VK_SUCCESS;
            const auto presented = submitted == VK_SUCCESS ? present_window_image(job) : VK_SUCCESS;
            lock.lock();
            present_result_ = {submitted, presented};
            present_pending_ = false;
            present_cv_.notify_all();
        }
    });
}

void VulkanNvnEngine::stop_present_worker() {
    if (!present_worker_.joinable()) return;
    {
        std::lock_guard lock(present_mutex_);
        present_stopping_ = true;
    }
    present_cv_.notify_all();
    present_worker_.join();
    present_posted_ = false;
}

VkResult VulkanNvnEngine::submit_window_blit(const WindowPresentJob &job) {
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &job.acquire;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &job.cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &job.ready;
    return vkQueueSubmit(queue_, 1, &submit, job.fence);
}

VkResult VulkanNvnEngine::present_window_image(const WindowPresentJob &job) {
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &job.ready;
    present.swapchainCount = 1;
    present.pSwapchains = &job.swapchain;
    present.pImageIndices = &job.image;
    return vkQueuePresentKHR(present_queue_, &present);
}

void VulkanNvnEngine::queue_window_present(VkCommandBuffer cmd, VkFence fence, VkSemaphore acquire, uint32_t image) {
    const WindowPresentJob job{cmd, fence, acquire, present_sems_[image], swapchain_, image};
    if (present_worker_.joinable()) {
        // On separate queues the renderer submits the blit here. The worker only
        // presents, so the graphics queue is available while the compositor waits.
        if (present_queue_ != queue_)
            vk_check_dev(submit_window_blit(job), "submit present blit");
        {
            std::lock_guard lock(present_mutex_);
            present_job_ = job;
            present_pending_ = true;
            present_posted_ = true;
        }
        present_cv_.notify_one();
        return;
    }
    vk_check_dev(submit_window_blit(job), "submit present blit");
    const auto presented = present_window_image(job);
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR)
        recreate_swapchain(swapchain_extent_.width, swapchain_extent_.height);
    else
        vk_check_dev(presented, "queue present");
}
#endif

void VulkanNvnEngine::execute_present_locked(std::unique_lock<std::mutex> &lock,
                                             const pc_aot::NvnTexture &texture,
                                             const NVNrectangle &crop, uint32_t fb_w, uint32_t fb_h,
                                             double paced_frame_ms, double paced_max_ms) {
    (void)lock;
    (void)paced_max_ms;
    const auto t_pres0 = std::chrono::steady_clock::now();
    auto *src = get_or_create_texture(texture, false, nullptr);
    const int32_t src_w = crop.width > 0 ? crop.width : static_cast<int32_t>(texture.state.description.width);
    const int32_t src_h = crop.height > 0 ? crop.height : static_cast<int32_t>(texture.state.description.height);

#ifdef INKYPAINT_PC_WINDOW
    if (swapchain_ && src) {
        wait_window_present();
        if (fb_w > 0 && fb_h > 0 &&
            (present_needs_recreate_ || fb_w != swapchain_extent_.width || fb_h != swapchain_extent_.height)) {
            recreate_swapchain(fb_w, fb_h);
        }
        // Present uses a separate ring so its blit never waits for a render slot on the CPU.
        // The image barrier and queue order still synchronize the blit with the rendering.
        auto &slot = present_slots_[next_present_slot_];
        uint32_t img_idx = 0;
        VkResult acq = VK_NOT_READY;
        if (fb_w && fb_h) {
            vk_check_dev(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait present slot");
            acq = vkAcquireNextImageKHR(device_, swapchain_, 100'000'000, slot.acquire_sem, VK_NULL_HANDLE, &img_idx);
        }
        if (acq == VK_SUCCESS || acq == VK_SUBOPTIMAL_KHR) {
            vk_check(vkResetFences(device_, 1, &slot.fence), "reset present fence");
            vk_check(vkResetCommandBuffer(slot.cmd, 0), "reset present cmd");
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "begin present cmd");
            transition_image(slot.cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

            VkImageMemoryBarrier to_dst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_dst.image = swapchain_images_[img_idx];
            to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_dst);

            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            const int32_t tex_w = static_cast<int32_t>(texture.state.description.width);
            const int32_t tex_h = static_cast<int32_t>(texture.state.description.height);
            const int32_t sx0 = std::clamp(crop.x, 0, std::max(0, tex_w - 1));
            const int32_t sx1 = std::clamp(crop.x + src_w, sx0 + 1, tex_w);
            int32_t sy0 = std::clamp(crop.y, 0, std::max(0, tex_h - 1));
            int32_t sy1 = std::clamp(crop.y + src_h, sy0 + 1, tex_h);
            if (current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT && (sy1 - sy0) < tex_h) {
                const int32_t h = sy1 - sy0;
                sy1 = tex_h - sy0;
                sy0 = std::max(0, sy1 - h);
            }
            blit.srcOffsets[0] = {sx0, sy0, 0};
            blit.srcOffsets[1] = {sx1, sy1, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            set_present_destination(slot.cmd, swapchain_images_[img_idx], blit);
            const VkFilter present_filter = config_.present_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            vkCmdBlitImage(slot.cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           swapchain_images_[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, present_filter);

            if (perf_overlay_enabled_.load(std::memory_order_relaxed)) {
                const uint64_t cur_wait = total_wait_us_.load(std::memory_order_relaxed);
                const uint64_t d_wait = cur_wait >= prev_hud_wait_us_ ? (cur_wait - prev_hud_wait_us_) : 0ull;
                prev_hud_wait_us_ = cur_wait;
                const uint64_t d_draws = stats_.draws >= prev_hud_draws_ ? (stats_.draws - prev_hud_draws_) : 0ull;
                prev_hud_draws_ = stats_.draws;
                PerfSample ps{};
                ps.frame_ms = paced_frame_ms > 0.0 ? paced_frame_ms : stats_.last_frame_ms;
                ps.gpu_ms = last_submit_gpu_ms_;
                ps.rec_ms = last_submit_rec_ms_;
                ps.wait_ms = double(d_wait) * 1e-3;
                ps.draws = static_cast<uint32_t>(d_draws);
                ps.passes = last_submit_passes_;
                ps.ubs = last_submit_ubs_;
                ps.pipelines = stats_.pipelines_compiled;
                ps.src_w = static_cast<uint32_t>(std::max(0, src_w));
                ps.src_h = static_cast<uint32_t>(std::max(0, src_h));
                ps.target_fps = config_.target_fps;
                perf_overlay_.push_sample(ps);
                perf_overlay_.record_blit(gpu_, device_, slot.cmd, swapchain_images_[img_idx],
                                          swapchain_extent_, device_name_);
            }
            // A plugin's notice, below the HUD when that is on.
            if (const auto notice = pc_aot::plugins::notice(); !notice.empty())
                notice_overlay_.record_notice(gpu_, device_, slot.cmd, swapchain_images_[img_idx], swapchain_extent_,
                                              notice, perf_overlay_enabled_.load(std::memory_order_relaxed));
            // The launcher's overlay goes over everything, the perf HUD included.
            game_overlay_.publish_state(swapchain_extent_.width, swapchain_extent_.height,
                                        perf_overlay_enabled_.load(std::memory_order_relaxed));
            {
                // A new overlay size (the window was resized) reallocates its image, which
                // earlier presents may still read; drain them first. Not a per-frame cost.
                const bool may_realloc = game_overlay_.wants_realloc() && wait_device_idle() == VK_SUCCESS;
                game_overlay_.record(gpu_, device_, slot.cmd, static_cast<uint32_t>(next_present_slot_), may_realloc, swapchain_images_[img_idx],
                                     img_idx, static_cast<uint32_t>(swapchain_images_.size()), swapchain_format_,
                                     swapchain_extent_);
            }

            VkImageMemoryBarrier to_pres{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            to_pres.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_pres.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            to_pres.image = swapchain_images_[img_idx];
            to_pres.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            to_pres.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_pres);

            vk_check(vkEndCommandBuffer(slot.cmd), "end present cmd");
            queue_window_present(slot.cmd, slot.fence, slot.acquire_sem, img_idx);

            next_present_slot_ = (next_present_slot_ + 1) % present_slots_.size();
        } else if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain(fb_w, fb_h);
        } else if (acq != VK_TIMEOUT && acq != VK_NOT_READY) {
            vk_check(acq, "acquire swapchain image", &device_lost_);
        }
    }
    poll_completed_fences();
#else
    (void)lock;
    (void)fb_w;
    (void)fb_h;
    (void)src;
#endif

    acc_pres_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_pres0).count();
    if (paced_frame_ms > 0.0) {
        stats_.last_frame_ms = paced_frame_ms;
        max_frame_ms_ = std::max(max_frame_ms_, paced_frame_ms);
        acc_frame_ms_ += paced_frame_ms;
        ++acc_timed_frames_;
    }
    poll_pending_pipelines();
    const auto now = std::chrono::steady_clock::now();
    const uint64_t pipeline_misses = pipeline_cache_changes_;
    if (!config_.pipeline_cache_path.empty() && !device_lost_ && now >= next_cache_save_ &&
        pipeline_misses > saved_pipeline_misses_ && !cache_save_in_flight_.exchange(true)) {
        if (enqueue_pipeline_work(std::packaged_task<void()>([this, pipeline_misses] {
                std::vector<uint8_t> data;
                bool ok = false;
                {
                    std::unique_lock driver_lock(pipeline_driver_mutex_, std::defer_lock);
                    if (amd_serial_pipeline_builds_) driver_lock.lock();
                    ok = shader_lib_.extract_pipeline_cache_data(false, data);
                }
                if (ok && shader_lib_.write_pipeline_cache_data(data)) saved_pipeline_misses_ = pipeline_misses;
                cache_save_in_flight_.store(false);
            }))) {
            next_cache_save_ = now + std::chrono::seconds(15);
        } else {
            cache_save_in_flight_.store(false);
        }
    }
    ++stats_.presents;
    if ((stats_.presents % 120) == 0 && feedback_snapshots_.size() > 16)
        reclaim_completed_snapshots(240);
    passdump_active_ = (passdump_frame_ != 0 && stats_.presents == passdump_frame_);
    if (stats_.presents == 1 || stats_.presents == 10 || (stats_.presents % 120) == 0) {
        const double avg_gpu = acc_submits_ ? (acc_gpu_ms_ / double(acc_submits_)) : 0.0;
        const double avg_rec = acc_submits_ ? (acc_rec_ms_ / double(acc_submits_)) : 0.0;
        const double avg_ub_ms = acc_submits_ ? (acc_ub_ms_ / double(acc_submits_)) : 0.0;
        const double avg_pres = acc_submits_ ? (acc_pres_ms_ / double(acc_submits_)) : 0.0;
        const double avg_wait = acc_submits_ ? (double(acc_wait_us_.exchange(0, std::memory_order_relaxed)) * 1e-3 / double(acc_submits_)) : 0.0;
        const double avg_pass = acc_submits_ ? (double(acc_passes_) / double(acc_submits_)) : 0.0;
        const double avg_parts = acc_submits_ ? (double(acc_parts_) / double(acc_submits_)) : 0.0;
        const double avg_ub = acc_submits_ ? (double(acc_ub_updates_) / double(acc_submits_)) : 0.0;
        const uint64_t d_hits = stats_.descriptor_cache_hits - last_log_desc_hits_;
        const uint64_t d_wr = stats_.descriptor_sets_written - last_log_desc_writes_;
        const uint64_t sk_prog = stats_.skip_program - last_log_skip_program_;
        const uint64_t sk_async = stats_.skip_async - last_log_skip_async_;
        const uint64_t sk_shadow = stats_.skip_shadow - last_log_skip_shadow_;
        const uint64_t sk_env = stats_.skip_env - last_log_skip_env_;
        const uint64_t tx_miss = stats_.tex_misses - last_log_tex_misses_;
        last_log_skip_program_ = stats_.skip_program;
        last_log_skip_async_ = stats_.skip_async;
        last_log_skip_shadow_ = stats_.skip_shadow;
        last_log_skip_env_ = stats_.skip_env;
        last_log_tex_misses_ = stats_.tex_misses;
        last_log_desc_hits_ = stats_.descriptor_cache_hits;
        last_log_desc_writes_ = stats_.descriptor_sets_written;
        last_log_tex_resolves_ = stats_.tex_slow_resolves;
        last_log_samp_resolves_ = stats_.samp_slow_resolves;
        last_log_pool_switches_ = stats_.tex_pool_switches;
        last_log_pool_syncs_ = stats_.tex_pool_syncs;
        last_log_samp_syncs_ = stats_.samp_pool_syncs;
        std::cerr << "[PC Vulkan] present #" << stats_.presents
                  << " (" << src_w << "x" << src_h
                  << ", draws=" << stats_.draws
                  << ", dispatches=" << stats_.dispatches
                  << ", pipelines=" << stats_.pipelines_compiled
                  << ", cache_hits=" << stats_.pipeline_cache_hits << '/' << stats_.pipeline_feedback
                  << ", pipeline_ms=" << stats_.pipeline_create_ms
                  << ", async_cache_ready=" << stats_.async_cache_ready
                  << ", async_jobs=" << stats_.async_pipeline_jobs
                  << ", async_wait_ms=" << stats_.async_pipeline_wait_ms
                  << ", async_skips=" << stats_.async_pipeline_skips
                  << ", skips=" << sk_prog << '/' << sk_async << '/' << sk_shadow << '/' << sk_env
                  << ", texmiss=" << tx_miss
                  << ", frame_ms=" << stats_.last_frame_ms
                  << ", avg_frame_ms=" << (acc_timed_frames_ ? acc_frame_ms_ / acc_timed_frames_ : 0.0)
                  << ", max_frame_ms=" << max_frame_ms_
                  << ", gpu_ms=" << avg_gpu
                  << ", rec_ms=" << avg_rec
                  << ", ub_ms=" << avg_ub_ms
                  << ", pres_ms=" << avg_pres
                  << ", wait_ms=" << avg_wait
                  << ", desc=" << d_hits << '/' << d_wr
                  << ", res=" << (stats_.tex_slow_resolves - last_log_tex_resolves_) << '/'
                  << (stats_.samp_slow_resolves - last_log_samp_resolves_)
                  << ", pools=" << (stats_.tex_pool_switches - last_log_pool_switches_)
                  << ", syncs=" << (stats_.tex_pool_syncs - last_log_pool_syncs_) << '/'
                  << (stats_.samp_pool_syncs - last_log_samp_syncs_)
                  << ", alias=" << diag_tex_alias_hits_
                  << ", parts=" << avg_parts
                  << ", mir=" << (mirror_bytes_used_ >> 20) << "MB(" << mirror_pool_count_ << '/' << mirror_demoted_count_ << ')'
                  << ", bskip=" << acc_barriers_skipped_
                  << ", passes=" << avg_pass
                  << ", depth_feedback=" << diag_depth_ro_hits_
                  << ", color_feedback=" << diag_color_fb_hits_
                  << ", feedback_copies=" << stats_.feedback_copies
                  << ", ubs=" << avg_ub
                  << ", occ=" << acc_occ_reports_;
        if (rec_prof_on_) {
            // Exact per-submission means: each phase is a sum over the sampled submissions, divided
            // by how many were sampled. `rest` is what the replay loop itself took: the records it
            // dispatched and the commands it emitted outside the phases above.
            const double n = rec_prof_sampled_ ? double(rec_prof_sampled_) : 1.0;
            const double f_tex = rec_prof_tex_ms_ / n, f_desc = rec_prof_desc_ms_ / n;
            const double f_pipe = rec_prof_pipe_ms_ / n, f_state = rec_prof_state_ms_ / n;
            const double f_ub = rec_prof_ub_ms_ / n, f_pass = rec_prof_pass_ms_ / n;
            const double f_front = rec_prof_front_ms_ / n, f_tail = rec_prof_tail_ms_ / n;
            const double f_pb = rec_prof_pass_begin_ms_ / n;
            const double f_vin = rec_prof_vin_ms_ / n, f_vp = rec_prof_vp_ms_ / n;
            const double f_rest = avg_rec - (f_tex + f_desc + f_pipe + f_state + f_ub + f_pass +
                                             f_front + f_tail + f_pb + f_vin + f_vp);
            std::array<uint32_t, 8> top{};
            for (uint32_t op = 0; op < rec_prof_op_ms_.size(); ++op) {
                for (uint32_t slot = 0; slot < top.size(); ++slot) {
                    if (top[slot] == 0 || rec_prof_op_ms_[op] > rec_prof_op_ms_[top[slot]]) {
                        for (uint32_t move = static_cast<uint32_t>(top.size()) - 1; move > slot; --move)
                            top[move] = top[move - 1];
                        top[slot] = op;
                        break;
                    }
                }
            }
            std::cerr << ", emit(ms/submit " << rec_prof_draw_emit_n_ / (rec_prof_sampled_ ? rec_prof_sampled_ : 1)
                      << " draws)=" << (double(rec_prof_draw_emit_ns_) * 1e-6 / n)
                      << ", split=" << rec_prof_split_ms_ / n;
            std::cerr << ", ops(ms/submit " << rec_prof_sampled_ << " sampled)=[";
            bool first_op = true;
            for (uint32_t slot = 0; slot < top.size(); ++slot) {
                const uint32_t op = top[slot];
                if (rec_prof_op_ms_[op] <= 0.0) continue;
                if (!first_op) std::cerr << ' ';
                first_op = false;
                std::cerr << rec_op_name(op) << '=' << rec_prof_op_ms_[op] / n
                          << '(' << rec_prof_op_n_[op] / (rec_prof_sampled_ ? rec_prof_sampled_ : 1) << ')';
            }
            std::cerr << ']';
            std::cerr << ", prof(ms/submit, " << rec_prof_sampled_ << " sampled)=[front=" << f_front
                      << " tex=" << f_tex << " pipe=" << f_pipe << " desc=" << f_desc
                      << " state=" << f_state << " tail=" << f_tail << " pass=" << f_pass
                      << " pb=" << f_pb << " vin=" << f_vin << " vp=" << f_vp
                      << " ub=" << f_ub << " rest=" << f_rest << ']';
        }
        std::cerr << ")\n";
        if (draw_summary_) {
            // Name the programs that drew this window and how: a program with depth draws but no
            // colour draws is the signature of a model whose colour pass dropped or drew nothing.
            struct Row { const BoundProgram *p; uint64_t color, depth; };
            std::vector<Row> rows;
            rows.reserve(programs_.size());
            for (const auto &entry : programs_) {
                const auto &bp = entry.second;
                if (bp.draws_color || bp.draws_depth_only)
                    rows.push_back({&bp, bp.draws_color, bp.draws_depth_only});
            }
            std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
                return a.color + a.depth > b.color + b.depth;
            });
            size_t shown = 0;
            for (const auto &r : rows) {
                if (r.color != 0 && shown >= 12) continue;
                if (shown >= 24) break;
                std::cerr << "[PC Vulkan] draws vs=" << (r.p->vs ? r.p->vs->key : "-")
                          << " fs=" << (r.p->fs ? r.p->fs->key : "-")
                          << " color=" << r.color << " depth=" << r.depth
                          << " missing=0x" << std::hex << r.p->missing_stages << std::dec;
                if (r.color == 0) std::cerr << "  <- depth only";
                std::cerr << '\n';
                ++shown;
            }
        }
        log_memory_budget("present");
        shader_pack_tick();
        acc_gpu_ms_ = 0.0;
        max_frame_ms_ = 0.0;
        acc_frame_ms_ = 0.0;
        acc_timed_frames_ = 0;
        acc_rec_ms_ = 0.0;
        acc_ub_ms_ = 0.0;
        acc_pres_ms_ = 0.0;
        acc_submits_ = 0;
        acc_parts_ = 0;
        acc_passes_ = 0;
        acc_barriers_skipped_ = 0;
        acc_ub_updates_ = 0;
        acc_occ_reports_ = 0;
        rec_prof_tex_ms_ = rec_prof_desc_ms_ = rec_prof_pipe_ms_ = 0.0;
        rec_prof_state_ms_ = rec_prof_ub_ms_ = rec_prof_pass_ms_ = 0.0;
        rec_prof_front_ms_ = rec_prof_tail_ms_ = 0.0;
        rec_prof_pass_begin_ms_ = rec_prof_vin_ms_ = rec_prof_vp_ms_ = 0.0;
        rec_prof_op_ms_.fill(0.0);
        rec_prof_op_n_.fill(0);
        rec_prof_split_ms_ = 0.0;
        rec_prof_draw_emit_ns_ = 0;
        rec_prof_draw_emit_n_ = 0;
        rec_prof_op_open_ = false;
        rec_prof_sampled_ = 0;
    }
}

void VulkanNvnEngine::present_texture(uint64_t, uint64_t, const pc_aot::NvnTexture &texture,
                                      int32_t interval, const NVNrectangle &crop) {
#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
    const bool has_win = mac_window_ != nullptr;
#else
    const bool has_win = glfw_window_ != nullptr;
#endif
    // Pipelined async present: never stall the game thread waiting for submit_worker_ to finish
    // recording the current frame's draws before pacing and starting the next frame. Keep at most
    // 2 queued presents in flight so input latency stays tight while CPU game logic & Vulkan
    // command recording fully overlap.
    if (async_submit_enabled_ && has_win && !config_.prewarm_frames &&
        !stop_frame_ && dump_frame_path_.empty()) {
        uint32_t fb_w = 0, fb_h = 0;
        {
            std::lock_guard ilock(input_cache_mutex_);
#ifdef INKYPAINT_PC_MAC_WINDOW
            pc_aot::NpadLiveState dummy_pad{};
            mac_window_->poll_input(dummy_pad);
            if (mac_window_->should_close()) {
                handle_window_close_if_requested();
                return;
            }
            mac_window_->framebuffer_size(fb_w, fb_h);
#else
            if (std::this_thread::get_id() == window_thread_id_) {
                const auto now = std::chrono::steady_clock::now();
                bool close_req = false;
                if (!has_cached_input_ || (now - last_input_poll_) >= std::chrono::milliseconds(16)) {
                    poll_window_input_locked(now, close_req);
                } else {
                    glfwPollEvents();
                }
                const bool f11_down = glfwGetKey(glfw_window_, GLFW_KEY_F11) == GLFW_PRESS;
                const bool alt_down = glfwGetKey(glfw_window_, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                                      glfwGetKey(glfw_window_, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS;
                const bool enter_down = glfwGetKey(glfw_window_, GLFW_KEY_ENTER) == GLFW_PRESS ||
                                        glfwGetKey(glfw_window_, GLFW_KEY_KP_ENTER) == GLFW_PRESS;
                const bool fs_key = f11_down || (alt_down && enter_down);
                if (fs_key && !fullscreen_key_was_down_) toggle_fullscreen();
                fullscreen_key_was_down_ = fs_key;
                const bool f3_down = glfwGetKey(glfw_window_, GLFW_KEY_F3) == GLFW_PRESS;
                if (f3_down && !f3_was_down_ && !game_overlay_.visible())
                    perf_overlay_enabled_.store(!perf_overlay_enabled_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                f3_was_down_ = f3_down;
            }
            if (glfwWindowShouldClose(glfw_window_)) {
                handle_window_close_if_requested();
                return;
            }
            int iw = 0, ih = 0;
            glfwGetFramebufferSize(glfw_window_, &iw, &ih);
            fb_w = static_cast<uint32_t>(std::max(0, iw));
            fb_h = static_cast<uint32_t>(std::max(0, ih));
#endif
        }
        if (fb_w > 0 && fb_h > 0) {
            constexpr float kBase16x9 = 16.0f / 9.0f;
            float aspect = static_cast<float>(fb_w) / static_cast<float>(fb_h);
            aspect = std::clamp(aspect, 0.5f, 4.5f);
            if (std::fabs(aspect - kBase16x9) / kBase16x9 < 0.015f) aspect = kBase16x9;
            horizon_.window_aspect.store(aspect, std::memory_order_relaxed);
        }
        std::exception_ptr err;
        {
            const auto t_pw0 = std::chrono::steady_clock::now();
            std::unique_lock qlock(submit_q_mutex_);
            wait_submit_cv_pumping_events(qlock, [this] {
                return submit_worker_stop_ ||
                       (queued_presents_ < 2 && submit_queue_.size() < FramesInFlight - 1);
            });
            const auto pw_us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t_pw0).count();
            if (pw_us > 50) {
                acc_wait_us_.fetch_add(static_cast<uint64_t>(pw_us), std::memory_order_relaxed);
                total_wait_us_.fetch_add(static_cast<uint64_t>(pw_us), std::memory_order_relaxed);
            }
            if (submit_error_) {
                err = submit_error_;
            } else if (!submit_worker_stop_) {
                PendingSubmit job;
                job.is_present = true;
                job.present_tex = texture;
                job.present_crop = crop;
                job.present_fb_w = fb_w;
                job.present_fb_h = fb_h;
                job.paced_frame_ms = last_paced_frame_ms_;
                submit_queue_.push_back(std::move(job));
                ++queued_presents_;
            }
        }
        if (err) std::rethrow_exception(err);
        submit_q_cv_.notify_one();

        auto now = std::chrono::steady_clock::now();
        if (config_.target_fps > 0 && interval > 0) {
            const auto period = std::chrono::nanoseconds(
                (1'000'000'000LL * static_cast<int64_t>(interval)) / config_.target_fps);
            if (paced_interval_ != interval) {
                paced_interval_ = interval;
                present_deadline_ = last_present_.time_since_epoch().count() ? last_present_ + period : now;
            }
            if (present_deadline_ > now) {
                const auto sleep_target = present_deadline_;
#ifdef _WIN32
                constexpr auto spin_margin = std::chrono::microseconds(1200);
                const auto remaining = sleep_target - now;
                if (remaining > std::chrono::microseconds(1500)) {
                    using TimerTicks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;
                    LARGE_INTEGER due{};
                    due.QuadPart = -std::chrono::floor<TimerTicks>(remaining - spin_margin).count();
                    if (!present_timer_ || !SetWaitableTimer(present_timer_, &due, 0, nullptr, nullptr, FALSE) ||
                        WaitForSingleObject(present_timer_, INFINITE) != WAIT_OBJECT_0) {
                        std::this_thread::sleep_until(sleep_target - spin_margin);
                    }
                }
                while (std::chrono::steady_clock::now() < sleep_target) YieldProcessor();
#else
                constexpr auto spin_margin = std::chrono::microseconds(250);
                if (sleep_target - now > std::chrono::microseconds(350))
                    std::this_thread::sleep_until(sleep_target - spin_margin);
                while (std::chrono::steady_clock::now() < sleep_target) {
#if defined(__x86_64__) || defined(_M_X64)
                    _mm_pause();
#else
                    std::this_thread::yield();
#endif
                }
#endif
                now = std::chrono::steady_clock::now();
            }
            if (now - present_deadline_ >= period) present_deadline_ = now;
            present_deadline_ += period;
        } else {
            paced_interval_ = 0;
        }
        if (last_present_.time_since_epoch().count() != 0)
            last_paced_frame_ms_ = std::chrono::duration<double, std::milli>(now - last_present_).count();
        last_present_ = now;
        return;
    }
#endif

    drain_submit_queue();
    std::unique_lock lock(mutex_);
    if (config_.prewarm_frames) {
        ++stats_.presents;
        if (stats_.presents == config_.prewarm_frames) {
            const bool saved = stats_.pipelines_compiled && wait_graphics_idle() == VK_SUCCESS &&
                               shader_lib_.save_pipeline_cache(device_lost_);
            std::cerr << "[PC Vulkan] pipeline prewarm " << (saved ? "complete" : "failed")
                      << " (frames=" << stats_.presents << ", pipelines=" << stats_.pipelines_compiled
                      << ", cache_hits=" << stats_.pipeline_cache_hits << '/' << stats_.pipeline_feedback
                      << ", pipeline_ms=" << stats_.pipeline_create_ms << ")\n";
            config_.prewarm_complete(saved);
        }
        return;
    }
    auto *src = get_or_create_texture(texture, false, nullptr);
    const int32_t src_w = crop.width > 0 ? crop.width : static_cast<int32_t>(texture.state.description.width);
    const int32_t src_h = crop.height > 0 ? crop.height : static_cast<int32_t>(texture.state.description.height);

#ifdef INKYPAINT_PC_WINDOW
    if (has_win && swapchain_ && src) {
        uint32_t fb_w = 0, fb_h = 0;
#ifdef INKYPAINT_PC_MAC_WINDOW
        pc_aot::NpadLiveState dummy_pad{};
        mac_window_->poll_input(dummy_pad);
        if (mac_window_->should_close()) {
            lock.unlock();
            handle_window_close_if_requested();
            return;
        }
        mac_window_->framebuffer_size(fb_w, fb_h);
#else
        glfwPollEvents();
        if (std::this_thread::get_id() == window_thread_id_) {
            const bool f11_down = glfwGetKey(glfw_window_, GLFW_KEY_F11) == GLFW_PRESS;
            const bool alt_down = glfwGetKey(glfw_window_, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                                  glfwGetKey(glfw_window_, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS;
            const bool enter_down = glfwGetKey(glfw_window_, GLFW_KEY_ENTER) == GLFW_PRESS ||
                                    glfwGetKey(glfw_window_, GLFW_KEY_KP_ENTER) == GLFW_PRESS;
            const bool fs_key = f11_down || (alt_down && enter_down);
            if (fs_key && !fullscreen_key_was_down_) toggle_fullscreen();
            fullscreen_key_was_down_ = fs_key;
        }
        const bool f3_down_sync = glfwGetKey(glfw_window_, GLFW_KEY_F3) == GLFW_PRESS;
        if (f3_down_sync && !f3_was_down_ && !game_overlay_.visible())
            perf_overlay_enabled_.store(!perf_overlay_enabled_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        f3_was_down_ = f3_down_sync;
        if (glfwWindowShouldClose(glfw_window_)) {
            lock.unlock();
            handle_window_close_if_requested();
            return;
        }
        int iw = 0, ih = 0;
        glfwGetFramebufferSize(glfw_window_, &iw, &ih);
        fb_w = static_cast<uint32_t>(std::max(0, iw));
        fb_h = static_cast<uint32_t>(std::max(0, ih));
#endif
        if (fb_w > 0 && fb_h > 0 &&
            (fb_w != swapchain_extent_.width || fb_h != swapchain_extent_.height)) {
            recreate_swapchain(fb_w, fb_h);
        }
        auto &slot = frames_[current_frame_];
        uint32_t img_idx = 0;
        VkResult acq = VK_NOT_READY;
        if (fb_w && fb_h) {
            vk_check_dev(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait present slot");
            {
                std::unique_lock flock(fence_mutex_);
                if (slot.fence_waiters > 0)
                    fence_waiter_cv_.wait(flock, [&] { return slot.fence_waiters == 0; });
                complete_through_fence_locked(slot.fence_ticket, true);
                slot.fence_ticket = 0;
            }
            acq = vkAcquireNextImageKHR(device_, swapchain_, 100'000'000, slot.acquire_sem, VK_NULL_HANDLE, &img_idx);
        }
        if (acq == VK_SUCCESS || acq == VK_SUBOPTIMAL_KHR) {
            vk_check(vkResetFences(device_, 1, &slot.fence), "reset present fence");
            vk_check(vkResetCommandBuffer(slot.cmd, 0), "reset present cmd");
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "begin present cmd");
            transition_image(slot.cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

            VkImageMemoryBarrier to_dst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_dst.image = swapchain_images_[img_idx];
            to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_dst);

            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            const int32_t tex_w = static_cast<int32_t>(texture.state.description.width);
            const int32_t tex_h = static_cast<int32_t>(texture.state.description.height);
            const int32_t sx0 = std::clamp(crop.x, 0, std::max(0, tex_w - 1));
            const int32_t sx1 = std::clamp(crop.x + src_w, sx0 + 1, tex_w);
            int32_t sy0 = std::clamp(crop.y, 0, std::max(0, tex_h - 1));
            int32_t sy1 = std::clamp(crop.y + src_h, sy0 + 1, tex_h);
            if (current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT && (sy1 - sy0) < tex_h) {
                const int32_t h = sy1 - sy0;
                sy1 = tex_h - sy0;
                sy0 = std::max(0, sy1 - h);
            }
            blit.srcOffsets[0] = {sx0, sy0, 0};
            blit.srcOffsets[1] = {sx1, sy1, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            set_present_destination(slot.cmd, swapchain_images_[img_idx], blit);
            const VkFilter present_filter = config_.present_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            vkCmdBlitImage(slot.cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           swapchain_images_[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, present_filter);

            if (perf_overlay_enabled_.load(std::memory_order_relaxed)) {
                const uint64_t cur_wait = total_wait_us_.load(std::memory_order_relaxed);
                const uint64_t d_wait = cur_wait >= prev_hud_wait_us_ ? (cur_wait - prev_hud_wait_us_) : 0ull;
                prev_hud_wait_us_ = cur_wait;
                const uint64_t d_draws = stats_.draws >= prev_hud_draws_ ? (stats_.draws - prev_hud_draws_) : 0ull;
                prev_hud_draws_ = stats_.draws;
                PerfSample ps{};
                ps.frame_ms = stats_.last_frame_ms;
                ps.gpu_ms = last_submit_gpu_ms_;
                ps.rec_ms = last_submit_rec_ms_;
                ps.wait_ms = double(d_wait) * 1e-3;
                ps.draws = static_cast<uint32_t>(d_draws);
                ps.passes = last_submit_passes_;
                ps.ubs = last_submit_ubs_;
                ps.pipelines = stats_.pipelines_compiled;
                ps.src_w = static_cast<uint32_t>(std::max(0, src_w));
                ps.src_h = static_cast<uint32_t>(std::max(0, src_h));
                ps.target_fps = config_.target_fps;
                perf_overlay_.push_sample(ps);
                perf_overlay_.record_blit(gpu_, device_, slot.cmd, swapchain_images_[img_idx],
                                          swapchain_extent_, device_name_);
            }
            // A plugin's notice, below the HUD when that is on.
            if (const auto notice = pc_aot::plugins::notice(); !notice.empty())
                notice_overlay_.record_notice(gpu_, device_, slot.cmd, swapchain_images_[img_idx], swapchain_extent_,
                                              notice, perf_overlay_enabled_.load(std::memory_order_relaxed));
            // The launcher's overlay goes over everything, the perf HUD included.
            game_overlay_.publish_state(swapchain_extent_.width, swapchain_extent_.height,
                                        perf_overlay_enabled_.load(std::memory_order_relaxed));
            {
                // Staging is per slot: this ring's slots follow the async ring's.
                // A new overlay size (the window was resized) reallocates its image, which
                // earlier presents may still read; drain them first. Not a per-frame cost.
                const bool may_realloc = game_overlay_.wants_realloc() && wait_device_idle() == VK_SUCCESS;
                game_overlay_.record(gpu_, device_, slot.cmd, static_cast<uint32_t>(present_slots_.size() + current_frame_), may_realloc, swapchain_images_[img_idx],
                                     img_idx, static_cast<uint32_t>(swapchain_images_.size()), swapchain_format_,
                                     swapchain_extent_);
            }

            VkImageMemoryBarrier to_pres{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            to_pres.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            to_pres.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            to_pres.image = swapchain_images_[img_idx];
            to_pres.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            to_pres.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &to_pres);

            vk_check(vkEndCommandBuffer(slot.cmd), "end present cmd");
            const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &slot.acquire_sem;
            si.pWaitDstStageMask = &wait_stage;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &slot.cmd;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &present_sems_[img_idx];
            vk_check(submit_graphics(si, slot.fence), "submit present");

            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &present_sems_[img_idx];
            pi.swapchainCount = 1;
            pi.pSwapchains = &swapchain_;
            pi.pImageIndices = &img_idx;
            const VkResult pr = vkQueuePresentKHR(present_queue_, &pi);
            if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR)
                recreate_swapchain(swapchain_extent_.width, swapchain_extent_.height);
            current_frame_ = (current_frame_ + 1) % FramesInFlight;
        } else if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain(fb_w, fb_h);
        } else if (acq != VK_TIMEOUT && acq != VK_NOT_READY) {
            vk_check(acq, "acquire swapchain image", &device_lost_);
        }
    } else
#endif
    if (src && src_w > 0 && src_h > 0) {
        // Offscreen/headless present: copy window texture to host-readable RGBA readback buffer.
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(src_w) * static_cast<VkDeviceSize>(src_h) * 4;
        if (readback_.size < bytes) {
            destroy_buffer(readback_);
            readback_ = create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
        }
        auto &slot = frames_[current_frame_];
        vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait readback slot");
        complete_through(slot.fence_ticket);
        vk_check(vkResetFences(device_, 1, &slot.fence), "reset readback fence");
        vk_check(vkResetCommandBuffer(slot.cmd, 0), "reset readback cmd");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "begin readback cmd");
        transition_image(slot.cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageOffset = {crop.x, crop.y, 0};
        copy.imageExtent = {static_cast<uint32_t>(src_w), static_cast<uint32_t>(src_h), 1};
        vkCmdCopyImageToBuffer(slot.cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_.buffer, 1, &copy);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        vk_check(vkEndCommandBuffer(slot.cmd), "end readback cmd");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &slot.cmd;
        vk_check(submit_graphics(si, slot.fence), "submit readback");
        vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait readback");
        last_frame_w_ = static_cast<uint32_t>(src_w);
        last_frame_h_ = static_cast<uint32_t>(src_h);
        last_frame_rgba_.resize(static_cast<size_t>(bytes));
        std::memcpy(last_frame_rgba_.data(), readback_.mapped, static_cast<size_t>(bytes));
    }

    auto now = std::chrono::steady_clock::now();
    if (config_.target_fps > 0 && interval > 0) {
        const auto period = std::chrono::nanoseconds(
            (1'000'000'000LL * static_cast<int64_t>(interval)) / config_.target_fps);
        if (paced_interval_ != interval) {
            paced_interval_ = interval;
            present_deadline_ = last_present_.time_since_epoch().count() ? last_present_ + period : now;
        }
        if (present_deadline_ > now) {
            const auto sleep_target = present_deadline_;
            // Release mutex_ while pacing to the display interval so background asset loader
            // threads can initialize/flush NVN pools, textures, and shaders without stalling
            // for 16-33ms per call on loading screens.
            lock.unlock();
#ifdef _WIN32
            constexpr auto spin_margin = std::chrono::microseconds(1200);
            const auto remaining = sleep_target - now;
            if (remaining > std::chrono::microseconds(1500)) {
                using TimerTicks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;
                LARGE_INTEGER due{};
                due.QuadPart = -std::chrono::floor<TimerTicks>(remaining - spin_margin).count();
                if (!present_timer_ || !SetWaitableTimer(present_timer_, &due, 0, nullptr, nullptr, FALSE) ||
                    WaitForSingleObject(present_timer_, INFINITE) != WAIT_OBJECT_0) {
                    std::this_thread::sleep_until(sleep_target - spin_margin);
                }
            }
            while (std::chrono::steady_clock::now() < sleep_target) YieldProcessor();
#else
            std::this_thread::sleep_until(sleep_target);
#endif
            lock.lock();
            now = std::chrono::steady_clock::now();
        }
        // Keep short wake-up delays from accumulating. Rebase after a missed period.
        if (now - present_deadline_ >= period) present_deadline_ = now;
        present_deadline_ += period;
    } else {
        paced_interval_ = 0;
    }
    if (last_present_.time_since_epoch().count() != 0)
        stats_.last_frame_ms = std::chrono::duration<double, std::milli>(now - last_present_).count();
    max_frame_ms_ = std::max(max_frame_ms_, stats_.last_frame_ms);
    if (stats_.last_frame_ms > 0.0) {
        acc_frame_ms_ += stats_.last_frame_ms;
        ++acc_timed_frames_;
    }
    last_present_ = now;
    poll_pending_pipelines();
    const uint64_t pipeline_misses = pipeline_cache_changes_;
    if (!config_.pipeline_cache_path.empty() && !device_lost_ && now >= next_cache_save_ &&
        pipeline_misses > saved_pipeline_misses_ && !cache_save_in_flight_.exchange(true)) {
        if (enqueue_pipeline_work(std::packaged_task<void()>([this, pipeline_misses] {
                std::vector<uint8_t> data;
                bool ok = false;
                {
                    std::unique_lock driver_lock(pipeline_driver_mutex_, std::defer_lock);
                    if (amd_serial_pipeline_builds_) driver_lock.lock();
                    ok = shader_lib_.extract_pipeline_cache_data(false, data);
                }
                if (ok && shader_lib_.write_pipeline_cache_data(data)) saved_pipeline_misses_ = pipeline_misses;
                cache_save_in_flight_.store(false);
            }))) {
            next_cache_save_ = now + std::chrono::seconds(15);
        } else {
            cache_save_in_flight_.store(false);
        }
    }
    ++stats_.presents;
    if ((stats_.presents % 120) == 0 && feedback_snapshots_.size() > 16)
        reclaim_completed_snapshots(240);
    passdump_active_ = (passdump_frame_ != 0 && stats_.presents == passdump_frame_);
    const bool want_dump = !dump_frame_path_.empty() && src && src_w > 0 && src_h > 0 &&
        std::ranges::find(dump_frames_, stats_.presents) != dump_frames_.end();
    if (want_dump) {
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(src_w) * static_cast<VkDeviceSize>(src_h) * 4;
        if (readback_.size < bytes) {
            destroy_buffer(readback_);
            readback_ = create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
        }
        auto &slot = frames_[current_frame_];
        vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait dump slot");
        complete_through(slot.fence_ticket);
        vk_check(vkResetFences(device_, 1, &slot.fence), "reset dump fence");
        vk_check(vkResetCommandBuffer(slot.cmd, 0), "reset dump cmd");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "begin dump cmd");
        transition_image(slot.cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageOffset = {crop.x, crop.y, 0};
        copy.imageExtent = {static_cast<uint32_t>(src_w), static_cast<uint32_t>(src_h), 1};
        vkCmdCopyImageToBuffer(slot.cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_.buffer, 1, &copy);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        vk_check(vkEndCommandBuffer(slot.cmd), "end dump cmd");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &slot.cmd;
        vk_check(submit_graphics(si, slot.fence), "submit dump");
        vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait dump");
        const auto *px = static_cast<const uint8_t *>(readback_.mapped);
        const bool is_bgra = (src->vk_format == VK_FORMAT_B8G8R8A8_UNORM || src->vk_format == VK_FORMAT_B8G8R8A8_SRGB);
        uint64_t nonblack = 0, lum_sum = 0;
        const size_t npix = size_t(src_w) * size_t(src_h);
        std::vector<uint8_t> rgb(npix * 3);
        for (size_t i = 0; i < npix; ++i) {
            const uint8_t r = is_bgra ? px[i * 4 + 2] : px[i * 4 + 0];
            const uint8_t g = px[i * 4 + 1];
            const uint8_t b = is_bgra ? px[i * 4 + 0] : px[i * 4 + 2];
            rgb[i * 3 + 0] = r; rgb[i * 3 + 1] = g; rgb[i * 3 + 2] = b;
            const uint32_t l = r + g + b;
            if (l > 6) ++nonblack;
            lum_sum += l;
        }
        const std::string out_path = dump_frame_path_ + "." + std::to_string(stats_.presents) + ".ppm";
        std::ofstream pf(out_path, std::ios::binary);
        if (pf) {
            pf << "P6\n" << src_w << ' ' << src_h << "\n255\n";
            pf.write(reinterpret_cast<const char *>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
        }
        std::cerr << "[PC Vulkan] dumped frame #" << stats_.presents << " to " << out_path
                  << " (nonblack=" << nonblack << "/" << npix
                  << ", avg_rgb=" << (npix ? (lum_sum / (3 * npix)) : 0)
                  << ", vk_fmt=" << src->vk_format << ")\n";
    }
    if (stats_.presents == 1 || stats_.presents == 10 || (stats_.presents % 120) == 0) {
        const double avg_gpu = acc_submits_ ? (acc_gpu_ms_ / double(acc_submits_)) : 0.0;
        const double avg_rec = acc_submits_ ? (acc_rec_ms_ / double(acc_submits_)) : 0.0;
        const double avg_pass = acc_submits_ ? (double(acc_passes_) / double(acc_submits_)) : 0.0;
        const double avg_ub = acc_submits_ ? (double(acc_ub_updates_) / double(acc_submits_)) : 0.0;
        std::cerr << "[PC Vulkan] present #" << stats_.presents
                  << " (" << src_w << "x" << src_h
                  << ", draws=" << stats_.draws
                  << ", dispatches=" << stats_.dispatches
                  << ", pipelines=" << stats_.pipelines_compiled
                  << ", cache_hits=" << stats_.pipeline_cache_hits << '/' << stats_.pipeline_feedback
                  << ", pipeline_ms=" << stats_.pipeline_create_ms
                  << ", async_cache_ready=" << stats_.async_cache_ready
                  << ", async_jobs=" << stats_.async_pipeline_jobs
                  << ", async_wait_ms=" << stats_.async_pipeline_wait_ms
                  << ", async_skips=" << stats_.async_pipeline_skips
                  << ", skips=" << stats_.skip_program << '/' << stats_.skip_async << '/'
                  << stats_.skip_shadow << '/' << stats_.skip_env
                  << ", frame_ms=" << stats_.last_frame_ms
                  << ", avg_frame_ms=" << (acc_timed_frames_ ? acc_frame_ms_ / acc_timed_frames_ : 0.0)
                  << ", max_frame_ms=" << max_frame_ms_
                  << ", gpu_ms=" << avg_gpu
                  << ", rec_ms=" << avg_rec
                  << ", passes=" << avg_pass
                  << ", depth_feedback=" << diag_depth_ro_hits_
                  << ", color_feedback=" << diag_color_fb_hits_
                  << ", feedback_copies=" << stats_.feedback_copies
                  << ", ubs=" << avg_ub
                  << ", occ=" << acc_occ_reports_;
        if (rec_prof_on_) {
            // Exact per-submission means: each phase is a sum over the sampled submissions, divided
            // by how many were sampled. `rest` is what the replay loop itself took: the records it
            // dispatched and the commands it emitted outside the phases above.
            const double n = rec_prof_sampled_ ? double(rec_prof_sampled_) : 1.0;
            const double f_tex = rec_prof_tex_ms_ / n, f_desc = rec_prof_desc_ms_ / n;
            const double f_pipe = rec_prof_pipe_ms_ / n, f_state = rec_prof_state_ms_ / n;
            const double f_ub = rec_prof_ub_ms_ / n, f_pass = rec_prof_pass_ms_ / n;
            const double f_front = rec_prof_front_ms_ / n, f_tail = rec_prof_tail_ms_ / n;
            const double f_pb = rec_prof_pass_begin_ms_ / n;
            const double f_vin = rec_prof_vin_ms_ / n, f_vp = rec_prof_vp_ms_ / n;
            const double f_rest = avg_rec - (f_tex + f_desc + f_pipe + f_state + f_ub + f_pass +
                                             f_front + f_tail + f_pb + f_vin + f_vp);
            std::array<uint32_t, 8> top{};
            for (uint32_t op = 0; op < rec_prof_op_ms_.size(); ++op) {
                for (uint32_t slot = 0; slot < top.size(); ++slot) {
                    if (top[slot] == 0 || rec_prof_op_ms_[op] > rec_prof_op_ms_[top[slot]]) {
                        for (uint32_t move = static_cast<uint32_t>(top.size()) - 1; move > slot; --move)
                            top[move] = top[move - 1];
                        top[slot] = op;
                        break;
                    }
                }
            }
            std::cerr << ", emit(ms/submit " << rec_prof_draw_emit_n_ / (rec_prof_sampled_ ? rec_prof_sampled_ : 1)
                      << " draws)=" << (double(rec_prof_draw_emit_ns_) * 1e-6 / n)
                      << ", split=" << rec_prof_split_ms_ / n;
            std::cerr << ", ops(ms/submit " << rec_prof_sampled_ << " sampled)=[";
            bool first_op = true;
            for (uint32_t slot = 0; slot < top.size(); ++slot) {
                const uint32_t op = top[slot];
                if (rec_prof_op_ms_[op] <= 0.0) continue;
                if (!first_op) std::cerr << ' ';
                first_op = false;
                std::cerr << rec_op_name(op) << '=' << rec_prof_op_ms_[op] / n
                          << '(' << rec_prof_op_n_[op] / (rec_prof_sampled_ ? rec_prof_sampled_ : 1) << ')';
            }
            std::cerr << ']';
            std::cerr << ", prof(ms/submit, " << rec_prof_sampled_ << " sampled)=[front=" << f_front
                      << " tex=" << f_tex << " pipe=" << f_pipe << " desc=" << f_desc
                      << " state=" << f_state << " tail=" << f_tail << " pass=" << f_pass
                      << " pb=" << f_pb << " vin=" << f_vin << " vp=" << f_vp
                      << " ub=" << f_ub << " rest=" << f_rest << ']';
        }
        std::cerr << ")\n";
        log_memory_budget("present");
        shader_pack_tick();
        acc_gpu_ms_ = 0.0;
        max_frame_ms_ = 0.0;
        acc_frame_ms_ = 0.0;
        acc_timed_frames_ = 0;
        acc_rec_ms_ = 0.0;
        acc_submits_ = 0;
        acc_passes_ = 0;
        acc_ub_updates_ = 0;
        acc_occ_reports_ = 0;
        rec_prof_tex_ms_ = rec_prof_desc_ms_ = rec_prof_pipe_ms_ = 0.0;
        rec_prof_state_ms_ = rec_prof_ub_ms_ = rec_prof_pass_ms_ = 0.0;
        rec_prof_front_ms_ = rec_prof_tail_ms_ = 0.0;
        rec_prof_pass_begin_ms_ = rec_prof_vin_ms_ = rec_prof_vp_ms_ = 0.0;
        rec_prof_op_ms_.fill(0.0);
        rec_prof_op_n_.fill(0);
        rec_prof_split_ms_ = 0.0;
        rec_prof_draw_emit_ns_ = 0;
        rec_prof_draw_emit_n_ = 0;
        rec_prof_op_open_ = false;
        rec_prof_sampled_ = 0;
    }
    if (stop_frame_ && stats_.presents >= stop_frame_) {
        std::cerr << "[PC Vulkan] stopping at present #" << stats_.presents << "\n";
        pc_aot::plugins::on_exit();
        std::cerr.flush();
        std::_Exit(0);
    }
}

void VulkanNvnEngine::set_mouse_captured(bool capture) {
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    if (!glfw_window_) return;
    if (mouse_captured_ == capture) return;
    mouse_captured_ = capture;
    has_last_cursor_ = false;
    pc_aot::global_kbm_input().release_mouse_buttons();
    if (capture) {
        glfwSetInputMode(glfw_window_, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
        if (glfwRawMouseMotionSupported()) {
            glfwSetInputMode(glfw_window_, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);
        }
        glfwGetCursorPos(glfw_window_, &last_cursor_x_, &last_cursor_y_);
        has_last_cursor_ = true;
    } else {
        if (glfwRawMouseMotionSupported()) {
            glfwSetInputMode(glfw_window_, GLFW_RAW_MOUSE_MOTION, GLFW_FALSE);
        }
        glfwSetInputMode(glfw_window_, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
    }
#else
    (void)capture;
#endif
}

void VulkanNvnEngine::set_game_overlay_open(bool open) {
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    if (!game_overlay_.enabled() || open == game_overlay_.visible()) return;
    auto &kbm = pc_aot::global_kbm_input();
    if (open) {
        // The game must not keep a key or button held from the moment it opened.
        kbm.release_all();
        overlay_restore_capture_ = mouse_captured_ || mouse_was_captured_before_menu_;
        set_mouse_captured(false);
        mouse_was_captured_before_menu_ = false;
        game_overlay_.set_visible(true);
        // Start the launcher's pointer where the cursor is.
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(glfw_window_, &cx, &cy);
        float ox = 0.0f, oy = 0.0f;
        overlay_cursor_px(cx, cy, ox, oy);
        game_overlay_.push_mouse_move(ox, oy);
    } else {
        game_overlay_.set_visible(false);
        kbm.release_all();
        overlay_latched_buttons_ = cached_pad_.buttons;
        overlay_latched_stick_ = true;
        // poll_window_input_locked recaptures once the window is focused and the game takes the mouse.
        mouse_was_captured_before_menu_ = overlay_restore_capture_;
        overlay_restore_capture_ = false;
    }
#else
    (void)open;
#endif
}

void VulkanNvnEngine::overlay_cursor_px(double wx, double wy, float &x, float &y) const {
    x = y = 0.0f;
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    // GLFW reports the cursor in window (screen) coordinates, which differ from
    // framebuffer pixels under content scaling; the overlay frame covers the
    // whole window whatever its own size, so scale by the window size.
    int ww = 0, wh = 0;
    glfwGetWindowSize(glfw_window_, &ww, &wh);
    float fw = 0.0f, fh = 0.0f;
    game_overlay_.frame_size(fw, fh);
    if (ww <= 0 || wh <= 0 || fw <= 0.0f || fh <= 0.0f) return;
    x = static_cast<float>(wx * fw / ww);
    y = static_cast<float>(wy * fh / wh);
#else
    (void)wx;
    (void)wy;
#endif
}

void VulkanNvnEngine::pump_window_events() {
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    if (!glfw_window_ || std::this_thread::get_id() != window_thread_id_) return;
    std::lock_guard ilock(input_cache_mutex_);
    glfwPollEvents();
#endif
}

void VulkanNvnEngine::poll_window_input_locked(std::chrono::steady_clock::time_point now, bool &should_close) {
#if defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW)
    const uint64_t now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
    auto &kbm = pc_aot::global_kbm_input();
    glfwPollEvents();
    should_close = glfwWindowShouldClose(glfw_window_) != 0;

    // Poll gamepad: prefer SDL3 (supports Valve Steam Controller HIDAPI, DualSense, DualShock 4,
    // Switch Pro, Xbox, IMU, and rumble on Linux & Windows), with seamless GLFW fallback.
    uint64_t pad_b = 0;
    int32_t pad_lx = 0, pad_ly = 0, pad_rx = 0, pad_ry = 0;
    int pad_icon_style = -1;
    const float dz = static_cast<float>(kbm.settings().gamepad_deadzone) / 100.0f;
    const bool swap_ab = kbm.settings().gamepad_swap_ab;
    auto &sdl_pad = pc_aot::sdl3_gamepad();
    sdl_pad.ensure_started();
    const bool have_sdl_pad = sdl_pad.poll_pad(dz, swap_ab, pad_b, pad_lx, pad_ly, pad_rx, pad_ry, pad_icon_style);
    bool pad_home = have_sdl_pad && sdl_pad.home_pressed();
    if (!have_sdl_pad) {
        // GLFW joystick/gamepad queries must run on the window owner thread.
        for (int jid = GLFW_JOYSTICK_1; jid <= GLFW_JOYSTICK_LAST; ++jid) {
            if (!glfwJoystickIsGamepad(jid)) continue;
            GLFWgamepadstate pad{};
            if (!glfwGetGamepadState(jid, &pad)) continue;
            pad_icon_style = pc_aot::KbmInput::detect_gamepad_icon_style(
                glfwGetGamepadName(jid), glfwGetJoystickGUID(jid));
            const bool east = pad.buttons[GLFW_GAMEPAD_BUTTON_B] != 0;
            const bool south = pad.buttons[GLFW_GAMEPAD_BUTTON_A] != 0;
            if (swap_ab ? south : east) pad_b |= (1ull << 0);            // A (Switch East)
            if (swap_ab ? east : south) pad_b |= (1ull << 1);            // B (Switch South)
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_Y]) pad_b |= (1ull << 2); // X (Switch North)
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_X]) pad_b |= (1ull << 3); // Y (Switch West)
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_LEFT_THUMB]) pad_b |= (1ull << 4);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_RIGHT_THUMB]) pad_b |= (1ull << 5);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_LEFT_BUMPER]) pad_b |= (1ull << 6);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER]) pad_b |= (1ull << 7);
            if (pad.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] > 0.25f) pad_b |= (1ull << 8);
            if (pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] > 0.25f) pad_b |= (1ull << 9);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_START]) pad_b |= (1ull << 10);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_BACK]) pad_b |= (1ull << 11);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_LEFT]) pad_b |= (1ull << 12);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_UP]) pad_b |= (1ull << 13);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_RIGHT]) pad_b |= (1ull << 14);
            if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_DOWN]) pad_b |= (1ull << 15);
            pad_home = pad.buttons[GLFW_GAMEPAD_BUTTON_GUIDE] != 0;
            // Through the same calibration store as the SDL3 path: GLFW's GUID string
            // keys the lookup, so a saved profile applies only where both report the
            // same identity (SDL3 does the polling whenever it is present, and a GUID
            // mismatch degrades to the plain deadzone, exactly as before calibration
            // existed).
            const std::string cal_id = pc_aot::stickcal::make_controller_id(
                glfwGetJoystickGUID(jid), nullptr, 0, 0, glfwGetGamepadName(jid));
            pc_aot::stickcal::store().process(
                cal_id, true, pad.axes[GLFW_GAMEPAD_AXIS_LEFT_X],
                -pad.axes[GLFW_GAMEPAD_AXIS_LEFT_Y], dz, pad_lx, pad_ly);
            pc_aot::stickcal::store().process(
                cal_id, false, pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_X],
                -pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y], dz, pad_rx, pad_ry);
            break;
        }
    }
    const bool pad_active = (pad_b != 0 || pad_lx != 0 || pad_ly != 0 || pad_rx != 0 || pad_ry != 0);
    kbm.note_controller_activity(pad_active, pad_icon_style, now_ns);
    if (pad_rx != 0 || pad_ry != 0) kbm.note_controller_camera_activity();
    cached_pad_ = {pad_b, pad_lx, pad_ly, pad_rx, pad_ry};

    // The launcher's overlay: Home toggles it, the launcher may close it or flip
    // the perf HUD, and while it is open the controller drives it instead of the game.
    if (game_overlay_.enabled()) {
        if (const uint32_t perf = game_overlay_.take_perf_request())
            perf_overlay_enabled_.store(perf == 2, std::memory_order_relaxed);
        if (game_overlay_.take_close_request() && game_overlay_.visible()) set_game_overlay_open(false);
        if (pad_home && !overlay_home_was_down_) {
            if (game_overlay_.visible())
                set_game_overlay_open(false);
            else if (game_overlay_.launcher_alive())
                set_game_overlay_open(true);
        }
        overlay_home_was_down_ = pad_home;
        if (game_overlay_.visible()) {
            // A launcher that died while the overlay was open cannot close it; give the game back.
            if (!game_overlay_.launcher_alive()) {
                set_game_overlay_open(false);
            } else {
                game_overlay_.update_pad(pad_b, pad_lx, pad_ly, now);
                cached_input_ = {};
                has_cached_input_ = true;
                last_input_poll_ = now;
                return;
            }
        }
    }
    // Buttons and a stick held when the overlay closed (B that closed it, mostly)
    // stay hidden from the game until they are let go, so it sees no stray press.
    overlay_latched_buttons_ &= pad_b;
    pad_b &= ~overlay_latched_buttons_;
    if (overlay_latched_stick_) {
        constexpr int32_t kRest = 0x4000;
        if (std::abs(pad_lx) < kRest && std::abs(pad_ly) < kRest)
            overlay_latched_stick_ = false;
        else
            pad_lx = pad_ly = 0;
    }

    // Sync mouse capture on window thread: release when a menu opens, and restore capture when
    // returning from it if it was captured before. Using the controller keeps the capture: its
    // sticks and buttons play together with the mouse (a Steam Deck's trackpad).
    const bool takeable = kbm.mouse_takeable();
    if (mouse_captured_ && !takeable) {
        set_mouse_captured(false);
    } else if (!mouse_captured_ && mouse_was_captured_before_menu_ && takeable &&
               glfwGetWindowAttrib(glfw_window_, GLFW_FOCUSED)) {
        set_mouse_captured(true);
    }

    uint64_t kb_b = 0;
    int32_t kb_lx = 0, kb_ly = 0, kb_rx = 0, kb_ry = 0;
    kbm.sample_pad(kb_b, kb_lx, kb_ly, kb_rx, kb_ry);

    uint64_t menu_b = 0;
    if (!mouse_captured_ && kbm.kbm_active() && kbm.menu_active()) {
        float pnx = 0.0f, pny = 0.0f;
        bool pclick = false;
        const bool pvalid = kbm.get_pointer_state(pnx, pny, pclick);
        menu_b = pc_aot::ui_menu_pointer_buttons(pnx, pny, pvalid, pclick, now_ns);
    }

    const uint64_t b = pad_b | kb_b | menu_b;
    const int32_t lx = kb_lx ? kb_lx : pad_lx;
    const int32_t ly = kb_ly ? kb_ly : pad_ly;
    const int32_t rx = kb_rx ? kb_rx : pad_rx;
    const int32_t ry = kb_ry ? kb_ry : pad_ry;

    cached_input_ = {b, lx, ly, rx, ry};
    has_cached_input_ = true;
    last_input_poll_ = now;
#else
    (void)now;
    (void)should_close;
#endif
}

bool VulkanNvnEngine::poll_input(pc_aot::NpadLiveState &out) {
    uint64_t sb = 0;
    int32_t slx = 0, sly = 0, srx = 0, sry = 0;
    bool has_script = false;
    if (!input_script_.empty()) {
        const uint64_t f = stats_.presents;
        for (const auto &si : input_script_) {
            if (f >= si.start && f <= si.end) {
                sb |= si.buttons;
                if (si.lx) slx = si.lx;
                if (si.ly) sly = si.ly;
                if (si.rx) srx = si.rx;
                if (si.ry) sry = si.ry;
                has_script = true;
            }
        }
    }
#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
    if (!mac_window_) {
        if (!has_script) return false;
        out = {sb, slx, sly, srx, sry};
        return true;
    }
    mac_window_->poll_input(out);
    handle_window_close_if_requested();
    if (has_script) {
        out.buttons |= sb;
        if (slx) out.lx = slx;
        if (sly) out.ly = sly;
        if (srx) out.rx = srx;
        if (sry) out.ry = sry;
    }
    return true;
#else
    if (!glfw_window_) {
        if (!has_script) return false;
        out = {sb, slx, sly, srx, sry};
        return true;
    }
    bool should_close = false;
    pc_aot::NpadLiveState cur{};
    {
        std::lock_guard ilock(input_cache_mutex_);
        const bool is_owner = (std::this_thread::get_id() == window_thread_id_);
        if (is_owner) {
            const auto now = std::chrono::steady_clock::now();
            if (!has_cached_input_ || (now - last_input_poll_) >= std::chrono::milliseconds(2)) {
                poll_window_input_locked(now, should_close);
            }
            cur = cached_input_;
        } else {
            // Non-window threads (e.g. render-thread mod hooks calling GetNpadState) must never
            // touch GLFW or advance last_input_poll_, which would starve the window thread's
            // glfwPollEvents() and lag mouse camera input. Combine cached gamepad with live KBM.
            uint64_t kb_b = 0;
            int32_t kb_lx = 0, kb_ly = 0, kb_rx = 0, kb_ry = 0;
            pc_aot::global_kbm_input().sample_pad(kb_b, kb_lx, kb_ly, kb_rx, kb_ry);
            cur.buttons = cached_pad_.buttons | kb_b;
            cur.lx = kb_lx ? kb_lx : cached_pad_.lx;
            cur.ly = kb_ly ? kb_ly : cached_pad_.ly;
            cur.rx = kb_rx ? kb_rx : cached_pad_.rx;
            cur.ry = kb_ry ? kb_ry : cached_pad_.ry;
        }
    }
    if (should_close) handle_window_close_if_requested();
    if (has_script) {
        cur.buttons |= sb;
        if (slx) cur.lx = slx;
        if (sly) cur.ly = sly;
        if (srx) cur.rx = srx;
        if (sry) cur.ry = sry;
    }
    out = cur;
    return true;
#endif
#else
    if (has_script) {
        out = {sb, slx, sly, srx, sry};
        return true;
    }
    (void)out;
    return false;
#endif
}

bool VulkanNvnEngine::window_should_close() const {
#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
    return mac_window_ && mac_window_->should_close();
#else
    return glfw_window_ && glfwWindowShouldClose(glfw_window_);
#endif
#else
    return false;
#endif
}

EngineStats VulkanNvnEngine::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

bool VulkanNvnEngine::readback_last_frame(std::vector<uint8_t> &rgba_out, uint32_t &w_out, uint32_t &h_out) const {
    const_cast<VulkanNvnEngine *>(this)->drain_submit_queue();
    std::lock_guard lock(mutex_);
    if (last_frame_rgba_.empty()) return false;
    rgba_out = last_frame_rgba_;
    w_out = last_frame_w_;
    h_out = last_frame_h_;
    return true;
}

#ifdef INKYPAINT_PC_WINDOW
#ifndef INKYPAINT_PC_MAC_WINDOW
void VulkanNvnEngine::toggle_fullscreen() {
    if (!glfw_window_) return;
    if (!is_fullscreen_) {
        glfwGetWindowPos(glfw_window_, &saved_win_x_, &saved_win_y_);
        glfwGetWindowSize(glfw_window_, &saved_win_w_, &saved_win_h_);
        int mon_count = 0;
        GLFWmonitor **mons = glfwGetMonitors(&mon_count);
        GLFWmonitor *best = glfwGetPrimaryMonitor();
        int best_area = -1;
        for (int i = 0; i < mon_count; ++i) {
            int mx = 0, my = 0;
            glfwGetMonitorPos(mons[i], &mx, &my);
            const GLFWvidmode *vm = glfwGetVideoMode(mons[i]);
            if (!vm) continue;
            const int ox = std::max(0, std::min(saved_win_x_ + saved_win_w_, mx + vm->width) - std::max(saved_win_x_, mx));
            const int oy = std::max(0, std::min(saved_win_y_ + saved_win_h_, my + vm->height) - std::max(saved_win_y_, my));
            if (ox * oy > best_area) {
                best_area = ox * oy;
                best = mons[i];
            }
        }
        if (best) {
            if (const GLFWvidmode *vm = glfwGetVideoMode(best)) {
                glfwSetWindowMonitor(glfw_window_, best, 0, 0, vm->width, vm->height, vm->refreshRate);
                is_fullscreen_ = true;
            }
        }
    } else {
        glfwSetWindowMonitor(glfw_window_, nullptr, saved_win_x_, saved_win_y_,
                             std::max(320, saved_win_w_), std::max(240, saved_win_h_), 0);
        is_fullscreen_ = false;
    }
}
#endif

void VulkanNvnEngine::init_window_swapchain() {
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto &slot : frames_)
        vk_check(vkCreateSemaphore(device_, &si, nullptr, &slot.acquire_sem), "create acquire sem");
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cp.queueFamilyIndex = queue_family_;
    cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vk_check(vkCreateCommandPool(device_, &cp, nullptr, &present_cmd_pool_), "create present command pool");
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = present_cmd_pool_;
    ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount = 1;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (auto &slot : present_slots_) {
        vk_check(vkAllocateCommandBuffers(device_, &ca, &slot.cmd), "allocate present command buffer");
        vk_check(vkCreateSemaphore(device_, &si, nullptr, &slot.acquire_sem), "create async acquire sem");
        vk_check(vkCreateFence(device_, &fi, nullptr, &slot.fence), "create present fence");
    }
#ifdef INKYPAINT_PC_MAC_WINDOW
    uint32_t w = 1280, h = 720;
    if (mac_window_) mac_window_->framebuffer_size(w, h);
    recreate_swapchain(std::max(1u, w), std::max(1u, h));
#else
    int w = 0, h = 0;
    glfwGetFramebufferSize(glfw_window_, &w, &h);
    recreate_swapchain(static_cast<uint32_t>(std::max(1, w)), static_cast<uint32_t>(std::max(1, h)));
    // The launcher's overlay needs a GLFW window for its input; the Mac window has none of it yet.
    game_overlay_.init();
#endif
}

void VulkanNvnEngine::recreate_swapchain(uint32_t w, uint32_t h) {
    wait_device_idle();
    VkSurfaceCapabilitiesKHR caps{};
    vk_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surface_, &caps), "surface caps");
    swapchain_extent_ = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : VkExtent2D{
        std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width),
        std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height),
    };
    if (swapchain_extent_.width > 0 && swapchain_extent_.height > 0) {
        constexpr float kBase16x9 = 16.0f / 9.0f;
        float aspect = static_cast<float>(swapchain_extent_.width) / static_cast<float>(swapchain_extent_.height);
        aspect = std::clamp(aspect, 0.5f, 4.5f);
        if (std::fabs(aspect - kBase16x9) / kBase16x9 < 0.015f) aspect = kBase16x9;
        horizon_.window_aspect.store(aspect, std::memory_order_relaxed);
    }
    uint32_t fcount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &fcount, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fcount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &fcount, fmts.data());
    VkSurfaceFormatKHR chosen = fmts.front();
    for (const auto &f : fmts) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    }
    swapchain_format_ = chosen.format;

    uint32_t pm_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &pm_count, nullptr);
    std::vector<VkPresentModeKHR> modes(pm_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &pm_count, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!config_.vsync && std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end())
        mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    else if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end())
        mode = VK_PRESENT_MODE_MAILBOX_KHR;
    else if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_FIFO_RELAXED_KHR) != modes.end())
        mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    static bool logged_pm = false;
    if (!logged_pm) {
        logged_pm = true;
        std::cerr << "[PC Vulkan] swapchain " << swapchain_extent_.width << "x" << swapchain_extent_.height
                  << " presentMode=" << int(mode) << " (0=IMMEDIATE,1=MAILBOX,2=FIFO,3=FIFO_RELAXED)\n";
    }

    uint32_t images = std::max(caps.minImageCount, 3u);
    if (caps.maxImageCount && images > caps.maxImageCount) images = caps.maxImageCount;

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = surface_;
    sci.minImageCount = images;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = swapchain_extent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const std::array sharing_families{queue_family_, present_family_};
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (queue_family_ != present_family_) {
        sci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        sci.queueFamilyIndexCount = static_cast<uint32_t>(sharing_families.size());
        sci.pQueueFamilyIndices = sharing_families.data();
    }
    sci.preTransform = caps.currentTransform;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        for (VkCompositeAlphaFlagBitsKHR cand : {
                 VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                 VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
                 VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
            if (caps.supportedCompositeAlpha & cand) { alpha = cand; break; }
        }
    }
    sci.compositeAlpha = alpha;
    sci.presentMode = mode;
    sci.clipped = VK_TRUE;
    sci.oldSwapchain = swapchain_;
    VkSwapchainKHR replacement = VK_NULL_HANDLE;
    vk_check(vkCreateSwapchainKHR(device_, &sci, nullptr, &replacement), "vkCreateSwapchainKHR");
    destroy_swapchain();
    swapchain_ = replacement;
    present_needs_recreate_ = false;

    uint32_t icount = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &icount, nullptr);
    swapchain_images_.resize(icount);
    vkGetSwapchainImagesKHR(device_, swapchain_, &icount, swapchain_images_.data());
    present_sems_.resize(icount);
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto &handle : present_sems_)
        vk_check(vkCreateSemaphore(device_, &semaphore, nullptr, &handle), "create present sem");
}

void VulkanNvnEngine::destroy_swapchain() {
    // Callers waited for the device to go idle, so the overlay's views on these images are unused.
    game_overlay_.on_swapchain_destroyed(device_);
    for (auto handle : present_sems_)
        if (handle) vkDestroySemaphore(device_, handle, nullptr);
    present_sems_.clear();
    if (swapchain_ && device_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    swapchain_images_.clear();
}
#endif

} // namespace nvk
