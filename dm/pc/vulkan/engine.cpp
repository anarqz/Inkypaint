// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include "astc.h"
#include "dmsh_abi.h"
#include "nvn.h"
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
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef INKYPAINT_PC_WINDOW
#include <objbase.h>
#include <wincodec.h>
#endif
#elif defined(INKYPAINT_PC_WINDOW) && !defined(INKYPAINT_PC_MAC_WINDOW) && defined(INKYPAINT_HAS_LIBJPEG)
#include <cstdio>
#include <jpeglib.h>
#endif

namespace nvk {
namespace {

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
    auto op = [](uint16_t code, uint16_t wc) -> uint32_t {
        return (uint32_t(wc) << 16) | uint32_t(code);
    };
    const uint32_t f1_bits = 0x3f800000u; // 1.0f
    // IDs:
    // 1=void, 2=fn(), 3=f32, 4=vec4, 5=i32, 6=struct{vec4,f32},
    // 7=ptr_pc_struct, 8=ptr_pc_f32, 9=ptr_in_i32, 10=ptr_out_vec4,
    // 11=c_i1, 12=c_i2, 13=c_f1,
    // 14=v_pc, 15=v_vidx, 16=v_pos,
    // 17=main, 18=label, 19..30=temps
    return {
        0x07230203u, 0x00010000u, 0u, 31u, 0u,
        op(17, 2), 1u,                                 // OpCapability Shader
        op(14, 3), 0u, 1u,                             // OpMemoryModel Logical GLSL450
        op(15, 7), 0u, 17u, 0x6e69616du, 0u, 15u, 16u, // OpEntryPoint Vertex %17 "main" %15 %16
        op(71, 3), 6u, 2u,                             // OpDecorate %6 Block
        op(72, 5), 6u, 0u, 35u, 0u,                    // OpMemberDecorate %6 0 Offset 0
        op(72, 5), 6u, 1u, 35u, 16u,                   // OpMemberDecorate %6 1 Offset 16
        op(71, 4), 15u, 11u, 42u,                      // OpDecorate %15 BuiltIn VertexIndex
        op(71, 4), 16u, 11u, 0u,                       // OpDecorate %16 BuiltIn Position
        op(19, 2), 1u,                                 // OpTypeVoid
        op(33, 3), 2u, 1u,                             // OpTypeFunction %1
        op(22, 3), 3u, 32u,                            // OpTypeFloat 32
        op(23, 4), 4u, 3u, 4u,                         // OpTypeVector %3 4
        op(21, 4), 5u, 32u, 1u,                        // OpTypeInt 32 1
        op(30, 4), 6u, 4u, 3u,                         // OpTypeStruct %4 %3
        op(32, 4), 7u, 9u, 6u,                         // OpTypePointer PushConstant %6
        op(32, 4), 8u, 9u, 3u,                         // OpTypePointer PushConstant %3
        op(32, 4), 9u, 1u, 5u,                         // OpTypePointer Input %5
        op(32, 4), 10u, 3u, 4u,                        // OpTypePointer Output %4
        op(43, 4), 5u, 11u, 1u,                        // OpConstant %5 1
        op(43, 4), 5u, 12u, 2u,                        // OpConstant %5 2
        op(43, 4), 3u, 13u, f1_bits,                   // OpConstant %3 1.0f
        op(59, 4), 7u, 14u, 9u,                        // OpVariable %7 PushConstant
        op(59, 4), 9u, 15u, 1u,                        // OpVariable %9 Input
        op(59, 4), 10u, 16u, 3u,                       // OpVariable %10 Output
        op(54, 5), 1u, 17u, 0u, 2u,                    // OpFunction %1 %17 None %2
        op(248, 2), 18u,                               // OpLabel %18
        op(61, 4), 5u, 19u, 15u,                       // %19 = OpLoad %5 %15 (VertexIndex)
        op(199, 5), 5u, 20u, 19u, 11u,                 // %20 = OpBitwiseAnd %5 %19 1
        op(196, 5), 5u, 21u, 20u, 12u,                 // %21 = OpShiftLeftLogical %5 %20 2
        op(111, 4), 3u, 22u, 21u,                      // %22 = OpConvertSToF %3 %21
        op(131, 5), 3u, 23u, 22u, 13u,                 // %23 = OpFSub %3 %22 1.0 (x)
        op(199, 5), 5u, 24u, 19u, 12u,                 // %24 = OpBitwiseAnd %5 %19 2
        op(196, 5), 5u, 25u, 24u, 11u,                 // %25 = OpShiftLeftLogical %5 %24 1
        op(111, 4), 3u, 26u, 25u,                      // %26 = OpConvertSToF %3 %25
        op(131, 5), 3u, 27u, 26u, 13u,                 // %27 = OpFSub %3 %26 1.0 (y)
        op(65, 5), 8u, 28u, 14u, 11u,                  // %28 = OpAccessChain %8 %14 %11 (pc.depth)
        op(61, 4), 3u, 29u, 28u,                       // %29 = OpLoad %3 %28
        op(80, 7), 4u, 30u, 23u, 27u, 29u, 13u,        // %30 = OpCompositeConstruct %4 %23 %27 %29 1.0
        op(62, 3), 16u, 30u,                           // OpStore %16 %30
        op(253, 1),                                    // OpReturn
        op(56, 1),                                     // OpFunctionEnd
    };
}

std::vector<uint32_t> build_clear_fs_spirv(uint32_t location) {
    auto op = [](uint16_t code, uint16_t wc) -> uint32_t {
        return (uint32_t(wc) << 16) | uint32_t(code);
    };
    // IDs:
    // 1=void, 2=fn(), 3=f32, 4=vec4, 5=i32, 6=struct{vec4,f32},
    // 7=ptr_pc_struct, 8=ptr_pc_vec4, 9=ptr_out_vec4, 10=c_i0,
    // 11=v_pc, 12=v_out, 13=main, 14=label, 15=ptr_c, 16=c
    return {
        0x07230203u, 0x00010000u, 0u, 17u, 0u,
        op(17, 2), 1u,                                 // OpCapability Shader
        op(14, 3), 0u, 1u,                             // OpMemoryModel Logical GLSL450
        op(15, 6), 4u, 13u, 0x6e69616du, 0u, 12u,      // OpEntryPoint Fragment %13 "main" %12
        op(16, 3), 13u, 7u,                            // OpExecutionMode %13 OriginUpperLeft
        op(71, 3), 6u, 2u,                             // OpDecorate %6 Block
        op(72, 5), 6u, 0u, 35u, 0u,                    // OpMemberDecorate %6 0 Offset 0
        op(72, 5), 6u, 1u, 35u, 16u,                   // OpMemberDecorate %6 1 Offset 16
        op(71, 4), 12u, 30u, location,                 // OpDecorate %12 Location <location>
        op(19, 2), 1u,                                 // OpTypeVoid
        op(33, 3), 2u, 1u,                             // OpTypeFunction %1
        op(22, 3), 3u, 32u,                            // OpTypeFloat 32
        op(23, 4), 4u, 3u, 4u,                         // OpTypeVector %3 4
        op(21, 4), 5u, 32u, 1u,                        // OpTypeInt 32 1
        op(30, 4), 6u, 4u, 3u,                         // OpTypeStruct %4 %3
        op(32, 4), 7u, 9u, 6u,                         // OpTypePointer PushConstant %6
        op(32, 4), 8u, 9u, 4u,                         // OpTypePointer PushConstant %4
        op(32, 4), 9u, 3u, 4u,                         // OpTypePointer Output %4
        op(43, 4), 5u, 10u, 0u,                        // OpConstant %5 0
        op(59, 4), 7u, 11u, 9u,                        // OpVariable %7 PushConstant
        op(59, 4), 9u, 12u, 3u,                        // OpVariable %9 Output
        op(54, 5), 1u, 13u, 0u, 2u,                    // OpFunction %1 %13 None %2
        op(248, 2), 14u,                               // OpLabel %14
        op(65, 5), 8u, 15u, 11u, 10u,                  // %15 = OpAccessChain %8 %11 %10 (pc.color)
        op(61, 4), 4u, 16u, 15u,                       // %16 = OpLoad %4 %15
        op(62, 3), 12u, 16u,                           // OpStore %12 %16
        op(253, 1),                                    // OpReturn
        op(56, 1),                                     // OpFunctionEnd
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
    const uint16_t swz = (packed_swz & 0xfffu) ? (packed_swz & 0xfffu) : kIdentitySwizzle;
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

VulkanNvnEngine::VulkanNvnEngine(pc_aot::HorizonBoot &horizon, EngineConfig config)
    : horizon_(horizon), config_(std::move(config)) {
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
            if (std::sscanf(std::string(item).c_str(), "%llu-%llu:%llx:%d:%d:%d:%d",
                            &si.start, &si.end, &si.buttons, &si.lx, &si.ly, &si.rx, &si.ry) >= 3) {
                input_script_.push_back(si);
            }
        }
    }
    if (const char *as = std::getenv("DM_PC_ASYNC_SKIP"); as && *as)
        async_skip_draws_ = std::strcmp(as, "0") != 0;
    if (const char *ns = std::getenv("DM_PC_NO_SPLIT_SUBMIT"); ns && *ns && std::strcmp(ns, "0") != 0)
        split_submit_enabled_ = false;
    perf_overlay_enabled_.store(config_.perf_overlay, std::memory_order_relaxed);
    horizon_.aspect_mode.store(config_.aspect_mode, std::memory_order_relaxed);
    window_thread_id_ = std::this_thread::get_id();
    init_vulkan();
#ifdef _WIN32
    if (config_.target_fps)
        present_timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                TIMER_MODIFY_STATE | SYNCHRONIZE);
#endif
    if (!config_.prewarm_frames && !std::getenv("DM_PC_NO_ASYNC_SUBMIT")) {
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
                    for (auto &worker : pipeline_workers_) worker.request_stop();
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
        const uint32_t worker_count = config_.async_pipelines
            ? std::clamp(hw > 2 ? hw - 2 : 2u, 2u, 12u)
            : 1u;
        pipeline_workers_.reserve(worker_count);
        for (uint32_t wi = 0; wi < worker_count; ++wi) {
            pipeline_workers_.emplace_back([this](std::stop_token stop) {
                for (;;) {
                    std::packaged_task<void()> work;
                    {
                        std::unique_lock lock(pipeline_work_mutex_);
                        pipeline_work_ready_.wait(lock, stop, [this] { return !pipeline_work_.empty(); });
                        if (stop.stop_requested()) return;
                        work = std::move(pipeline_work_.front());
                        pipeline_work_.pop_front();
                    }
                    work();
                }
            });
        }
    }
}

VulkanNvnEngine::~VulkanNvnEngine() {
    destroy_vulkan();
#ifdef _WIN32
    if (present_timer_) CloseHandle(present_timer_);
#endif
}

bool VulkanNvnEngine::enqueue_pipeline_work(std::packaged_task<void()> work) {
    std::lock_guard lock(pipeline_work_mutex_);
    if (pipeline_work_.size() >= 4096) return false;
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
    if ((feedback_valid && !app_cache_hit) || (!cache_only && !app_cache_hit))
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
        glfw_window_ = glfwCreateWindow(static_cast<int>(config_.window_width),
                                        static_cast<int>(config_.window_height),
                                        config_.window_title.c_str(), nullptr, nullptr);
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
        apply_window_icon();
        saved_win_w_ = static_cast<int>(config_.window_width);
        saved_win_h_ = static_cast<int>(config_.window_height);
        glfwGetWindowPos(glfw_window_, &saved_win_x_, &saved_win_y_);
        if (config_.fullscreen) toggle_fullscreen();
        uint32_t count = 0;
        const char **exts = glfwGetRequiredInstanceExtensions(&count);
        if (exts && count) inst_exts.assign(exts, exts + count);
#endif
    }
#endif

    // Longshot Intel ANV fix: keep Mesa's register-spilling heuristic bounded when compiling large shaders.
#ifndef _WIN32
    setenv("shader_spilling_rate", "2", 0);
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
            max_anisotropy_ = props.limits.maxSamplerAnisotropy;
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
            supports_memory_budget_ = false;
#ifdef VK_EXT_MEMORY_BUDGET_EXTENSION_NAME
            supports_memory_budget_ = has_ext(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            if (supports_memory_budget_) enabled_dev_exts.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
#endif
            supports_robustness2_ = false;
#ifdef VK_EXT_ROBUSTNESS_2_EXTENSION_NAME
            if (!std::getenv("DM_PC_NO_ROBUST") && has_ext(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME)) {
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
            // corrupt shader interfaces/outputs across multiple drivers (observed on Intel
            // Arc Windows, AMD RADV Linux producing purple ink/rock corruption, and AMD
            // Windows RX 5700 XT crashing during cold prewarm). Monolithic pipelines with
            // EDS1/2/3 + DYN_VIN + VkPipelineCache + async workers stay fast and render
            // cleanly on all vendors. Keep GPL opt-in via DM_PC_FORCE_PIPELINE_LIBRARIES=1.
            const char *force_gpl = std::getenv("DM_PC_FORCE_PIPELINE_LIBRARIES");
            const bool want_gpl = force_gpl && *force_gpl && std::strcmp(force_gpl, "0") != 0;
            supports_graphics_libraries_ = want_gpl && !std::getenv("DM_PC_NO_PIPELINE_LIBRARIES") &&
                has_ext(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && has_ext(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
            if (supports_graphics_libraries_) {
                VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT library_props{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
                VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &library_props};
                vkGetPhysicalDeviceProperties2(candidate, &properties);
                supports_graphics_libraries_ = library_props.graphicsPipelineLibraryFastLinking == VK_TRUE;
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
                if (!std::getenv("DM_PC_NO_DYN_VERTEX") &&
                    has_ext(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME)) {
                    enabled_dev_exts.push_back(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
                    dyn_caps_.vertex_input_dynamic = true;
                }
#endif
            }
#ifdef VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME
            supports_external_memory_host_ = false;
            if (has_ext(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) &&
                !std::getenv("DM_PC_NO_HOST_MEM")) {
                enabled_dev_exts.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
                supports_external_memory_host_ = true;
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
            address_binding_events_.resize(16384);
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

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queue_family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(enabled_dev_exts.size());
    dci.ppEnabledExtensionNames = enabled_dev_exts.data();
    dci.pEnabledFeatures = &req_feats;
    dci.pNext = available.pNext;
    vk_check(vkCreateDevice(gpu_, &dci, nullptr, &device_), "vkCreateDevice");
    vkGetPhysicalDeviceMemoryProperties(gpu_, &memory_properties_);
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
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
    if (is_discrete_gpu_ && supports_external_memory_host_ && !std::getenv("DM_PC_NO_VRAM_MIRROR")) {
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
                     supports_push_descriptor_, max_push_descriptors_, max_dynamic_ubos_);
    sampler_cache_.init(device_, max_anisotropy_, supports_anisotropy_);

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
        tsp.queryCount = 2;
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
        transition_image(slot.cmd, dummy_texture_, VK_IMAGE_LAYOUT_GENERAL);
        for (auto &fs : frames_) {
            if (fs.occ_pool) vkCmdResetQueryPool(slot.cmd, fs.occ_pool, 0, OccQueriesPerSlot);
            fs.occ_used = 0;
        }
        vk_check(vkEndCommandBuffer(slot.cmd), "end dummy init");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &slot.cmd;
        vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "submit dummy init");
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
                          << " extent=" << tex.width << 'x' << tex.height;
            }
        }
        std::cerr << std::dec << '\n';
    };
    const AddressBindingEvent *below = nullptr;
    const AddressBindingEvent *above = nullptr;
    uint64_t below_gap = UINT64_MAX, above_gap = UINT64_MAX;
    size_t matches = 0;
    const size_t count = std::min(address_binding_count_, address_binding_events_.size());
    for (size_t i = 0; i < count; ++i) {
        const auto &event = address_binding_events_[(address_binding_count_ - 1 - i) % address_binding_events_.size()];
        if (!event.size) continue;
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
    }
}
#endif

void VulkanNvnEngine::log_device_fault(const char *what) {
    device_lost_ = true;
    if (fault_logged_.exchange(true)) return;
    std::cerr << "[PC Vulkan] DEVICE LOST at '" << (what ? what : "?")
              << "' (submit=" << submit_epoch_
              << ", draws=" << stats_.draws
              << ", dispatches=" << stats_.dispatches
              << ", pipelines=" << stats_.pipelines_compiled
              << ", mir=" << (mirror_bytes_used_ >> 20) << "MB(" << mirror_pool_count_ << '/' << mirror_demoted_count_ << ')'
              << ", last_vs=" << (last_draw_vs_ ? last_draw_vs_->key : "-")
              << ", last_fs=" << (last_draw_fs_ ? last_draw_fs_->key : "-")
              << ", last_cs=" << (last_dispatch_cs_ ? last_dispatch_cs_->key : "-")
              << ")\n";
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
    if (device_) {
        for (auto &w : pipeline_workers_) w.request_stop();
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
        vkDeviceWaitIdle(device_);
        perf_overlay_.destroy(device_);
#ifdef INKYPAINT_PC_WINDOW
        destroy_swapchain();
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
        tex_pool_flat_.clear();
        samp_pool_flat_.clear();
        for (auto &[k, tex] : textures_) destroy_texture(tex);
        for (auto &[source, snapshot] : feedback_snapshots_) destroy_texture(snapshot.texture);
        invalidate_pool_mru(nullptr);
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
        destroy_buffer(sblen_ubo_);
        destroy_buffer(support_ubo_);
        destroy_buffer(dummy_ubo_);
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

void VulkanNvnEngine::log_memory_budget(const char *where) const {
    const auto heaps = query_memory_budget();
    std::cerr << "[PC Vulkan] memory (" << where << "): cached images=" << (cached_image_bytes_ >> 20)
              << " MiB (" << textures_.size() << " textures, " << feedback_snapshots_.size() << " snapshots)"
              << ", mirrors=" << (mirror_bytes_used_ >> 20) << " MiB";
    for (uint32_t i = 0; i < memory_properties_.memoryHeapCount; ++i) {
        if ((memory_properties_.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && heaps.budget[i])
            std::cerr << ", device heap " << i << '=' << (heaps.usage[i] >> 20)
                      << '/' << (heaps.budget[i] >> 20) << " MiB";
    }
    std::cerr << '\n';
}

void VulkanNvnEngine::destroy_texture(CachedTexture &tex) {
    for (const auto &[key, view] : tex.sub_views) vkDestroyImageView(device_, view, nullptr);
    if (tex.view) vkDestroyImageView(device_, tex.view, nullptr);
    if (tex.image) vkDestroyImage(device_, tex.image, nullptr);
    if (tex.memory) vkFreeMemory(device_, tex.memory, nullptr);
    cached_image_bytes_ -= tex.allocation_bytes;
    tex = {};
}

bool VulkanNvnEngine::reclaim_completed_snapshots() {
    const uint64_t completed = completed_ticket_atomic_.load(std::memory_order_acquire);
    bool reclaimed = false;
    for (auto it = feedback_snapshots_.begin(); it != feedback_snapshots_.end();) {
        if (it->second.last_use_ticket <= completed && it->second.texture.image) {
            destroy_texture(it->second.texture);
            it = feedback_snapshots_.erase(it);
            reclaimed = true;
        } else {
            ++it;
        }
    }
    return reclaimed;
}

void VulkanNvnEngine::create_image_memory(CachedTexture &tex, const VkImageCreateInfo &info) {
    VkImage image = VK_NULL_HANDLE;
    vk_check_dev(vkCreateImage(device_, &info, nullptr, &image), "vkCreateImage");
    tex.image = image;
    try {
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device_, tex.image, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (req.size >= (64ull << 20)) {
            std::cerr << "[PC Vulkan] allocating " << (req.size >> 20) << " MiB for image "
                      << info.extent.width << 'x' << info.extent.height
                      << " format=" << info.format << '\n';
        }
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkResult result = vkAllocateMemory(device_, &ai, nullptr, &memory);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && reclaim_completed_snapshots())
            result = vkAllocateMemory(device_, &ai, nullptr, &memory);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) {
            std::cerr << "[RED] PC Vulkan image allocation of " << req.size << " bytes failed for "
                      << info.extent.width << 'x' << info.extent.height << " format=" << info.format << '\n';
            log_memory_budget("image allocation");
        }
        vk_check_dev(result, "vkAllocateMemory image");
        tex.memory = memory;
        tex.allocation_bytes = req.size;
        cached_image_bytes_ += req.size;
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
    const uint64_t retire_ticket = active_submit_ticket_ ? active_submit_ticket_ : last_gpu_ticket_;
    if (retire_ticket <= completed_ticket_atomic_.load(std::memory_order_acquire)) {
        destroy_buffer(buf);
        return;
    }
    deferred_buffers_.push_back({retire_ticket, buf});
    buf = {};
}

bool VulkanNvnEngine::can_mirror_pool(const PoolEntry &pool) const {
    if (!mirror_enabled_ || !pool.host_imported || pool.device_local || pool.mirror_ineligible ||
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
        if (pool.mirror_ineligible || !pool.host_imported || !pool.gpu.buffer) continue;
        // Lazily allocate a new DEVICE_LOCAL mirror outside any render pass on the submit after first bind.
        if (!pool.mirror.buffer && pool.mirror_wanted) {
            pool.mirror_wanted = false;
            if (!can_mirror_pool(pool) || mirror_bytes_used_ + pool.size > mirror_budget_bytes_) continue;
            pool.mirror = create_buffer(pool.size, kMirrorUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, true);
            if (!pool.mirror.buffer) continue;
            mirror_bytes_used_ += pool.mirror.size;
            ++mirror_pool_count_;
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
        }
    }
    destroy_buffer(pool.gpu);
}

void VulkanNvnEngine::flush_deferred_buffers(uint64_t fence_ticket) {
    while (!deferred_buffers_.empty() && deferred_buffers_.front().ticket <= fence_ticket) {
        destroy_buffer(deferred_buffers_.front().buf);
        deferred_buffers_.pop_front();
    }
}

void VulkanNvnEngine::on_memory_pool_init(uint64_t pool_guest_addr, uint64_t storage_addr,
                                          uint64_t size, uint32_t flags) {
    if (!storage_addr || !size || (flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) return;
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

    const VkBufferUsageFlags usage =
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    PoolEntry entry{};
    entry.storage_addr = storage_addr;
    entry.size = size;
    entry.flags = flags;

    // Longshot discrete-GPU VRAM optimization: CPU_NO_ACCESS pools (pure GPU vertex/index/SSBO/RT pools,
    // ~82% of Splatoon 3's pool memory) are lazily allocated in DEVICE_LOCAL GDDR6 VRAM on first buffer bind
    // instead of streaming over PCIe from system RAM. Texture/RT-only pools never allocate a VkBuffer at all.
    if ((flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) && !std::getenv("DM_PC_NO_VRAM_POOLS")) {
        entry.device_local = true;
        pools_by_storage_.emplace(storage_addr, entry);
        pool_guest_to_storage_.emplace(pool_guest_addr, storage_addr);
        return;
    }

#ifdef VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME
    if (supports_external_memory_host_ && pfn_get_host_ptr_props_ &&
        (size % host_mem_align_ == 0)) {
        const auto arena_bytes = horizon_.arena.bytes();
        if (storage_addr < arena_bytes.size() && size <= arena_bytes.size() - storage_addr) {
            void *host_ptr = arena_bytes.data() + storage_addr;
            if (reinterpret_cast<uintptr_t>(host_ptr) % host_mem_align_ == 0) {
                VkExternalMemoryBufferCreateInfo emb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
                emb.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
                VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                bi.pNext = &emb;
                bi.size = size;
                bi.usage = usage;
                bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                VkBuffer buf = VK_NULL_HANDLE;
                if (vkCreateBuffer(device_, &bi, nullptr, &buf) == VK_SUCCESS) {
                    VkMemoryRequirements req{};
                    vkGetBufferMemoryRequirements(device_, buf, &req);
                    VkMemoryHostPointerPropertiesEXT hpp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
                    if (req.size <= size &&
                        pfn_get_host_ptr_props_(device_, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                host_ptr, &hpp) == VK_SUCCESS) {
                        const uint32_t valid_bits = req.memoryTypeBits & hpp.memoryTypeBits;
                        VkPhysicalDeviceMemoryProperties mprops{};
                        vkGetPhysicalDeviceMemoryProperties(gpu_, &mprops);
                        uint32_t mem_idx = UINT32_MAX;
                        const VkMemoryPropertyFlags pref = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
                        for (uint32_t i = 0; i < mprops.memoryTypeCount; ++i) {
                            if ((valid_bits & (1u << i)) && (mprops.memoryTypes[i].propertyFlags & pref) == pref) {
                                mem_idx = i;
                                break;
                            }
                        }
                        // The zero-copy path accesses the guest pointer directly and
                        // cannot flush or invalidate a non-coherent Vulkan mapping.
                        if (mem_idx != UINT32_MAX) {
                            VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
                            imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
                            imp.pHostPointer = host_ptr;
                            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                            ai.pNext = &imp;
                            ai.allocationSize = size;
                            ai.memoryTypeIndex = mem_idx;
                            VkDeviceMemory mem = VK_NULL_HANDLE;
                            if (vkAllocateMemory(device_, &ai, nullptr, &mem) == VK_SUCCESS) {
                                if (vkBindBufferMemory(device_, buf, mem, 0) == VK_SUCCESS) {
                                    entry.host_imported = true;
                                    entry.gpu = {buf, mem, host_ptr, size, true};
                                } else {
                                    vkFreeMemory(device_, mem, nullptr);
                                }
                            }
                        }
                    }
                    if (!entry.host_imported) vkDestroyBuffer(device_, buf, nullptr);
                }
            }
        }
    }
#endif

    if (!entry.host_imported) {
        entry.gpu = create_buffer(size, usage,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
        const auto src = horizon_.arena.readable_prefix(storage_addr, size);
        if (src.size() == size) std::memcpy(entry.gpu.mapped, src.data(), size);
        if (!entry.device_local && !(flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS))
            non_imported_cpu_pools_.fetch_add(1, std::memory_order_release);
    }

    pools_by_storage_.emplace(storage_addr, entry);
    pool_guest_to_storage_.emplace(pool_guest_addr, storage_addr);
    {
        static uint64_t pool_cnt = 0, bytes_noacc = 0, bytes_unc = 0, bytes_cac = 0;
        ++pool_cnt;
        if (flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) bytes_noacc += size;
        else if (flags & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED) bytes_unc += size;
        else bytes_cac += size;
        if (pool_cnt <= 5 || (pool_cnt % 10 == 0))
            std::cerr << "[POOL] n=" << pool_cnt << " noacc=" << (bytes_noacc >> 20)
                      << "MB unc=" << (bytes_unc >> 20) << "MB cac=" << (bytes_cac >> 20)
                      << "MB last=(" << (size >> 20) << "MB flags=0x" << std::hex << flags << std::dec
                      << " imp=" << entry.host_imported << ")\n";
    }
}

void VulkanNvnEngine::on_memory_pool_finalize(uint64_t pool_guest_addr) {
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    const auto map_it = pool_guest_to_storage_.find(pool_guest_addr);
    if (map_it == pool_guest_to_storage_.end()) return;
    if (const auto it = pools_by_storage_.find(map_it->second); it != pools_by_storage_.end()) {
        if (it->second.owner_count > 1) {
            --it->second.owner_count;
            pool_guest_to_storage_.erase(map_it);
            return;
        }
        if (!it->second.host_imported && !it->second.device_local &&
            !(it->second.flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) {
            non_imported_cpu_pools_.fetch_sub(1, std::memory_order_release);
        }
        retire_pool_buffer(it->second);
        invalidate_pool_mru(&it->second);
        pools_by_storage_.erase(it);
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
    for (size_t i = 0; i < n; ++i) {
        const auto [sa, sz] = flush_drain_scratch_[i];
        const uint64_t backing = horizon_.virtual_memory.contiguous_backing(sa, sz);
        const uint64_t addr = backing ? backing : sa;
        ranges[i] = {sa, sa + sz, addr, addr + sz};
        if (mirror_enabled_ && !horizon_.arena.has_write_watch()) {
            const auto next = pools_by_storage_.upper_bound(addr);
            if (next != pools_by_storage_.begin()) {
                auto &pool = std::prev(next)->second;
                if (pool.mirror.buffer && addr >= pool.storage_addr && addr < pool.storage_addr + pool.size) {
                    const uint64_t off = addr - pool.storage_addr;
                    const uint64_t end = std::min<uint64_t>(off + sz, pool.size);
                    if (end > off) pool.mirror_dirty_ranges.emplace_back(off, end);
                }
            }
        }
    }
    for (auto &[k, ct] : textures_) {
        if (!ct.uploaded) continue;
        const uint64_t tlen = ct.layout_size ? ct.layout_size : 1ull;
        const uint64_t tb0 = ct.backing_address ? ct.backing_address : ct.guest_address;
        const uint64_t tb1 = tb0 + tlen;
        const uint64_t tg0 = ct.guest_address;
        const uint64_t tg1 = tg0 + tlen;
        for (size_t i = 0; i < n; ++i) {
            const auto &r = ranges[i];
            if ((tb0 < r.b1 && tb1 > r.b0) || (tg0 < r.g1 && tg1 > r.g0)) {
                ct.uploaded = false;
                break;
            }
        }
    }
}

void VulkanNvnEngine::on_memory_pool_flush(uint64_t storage_addr, uint64_t size) {
    if (!size) return;
    linear_pool_flush_gen_.fetch_add(1, std::memory_order_relaxed);
    // Fast path: when all CPU-visible pools are host-imported (zero-copy) and async submit is active,
    // defer texture invalidation to the start of the next submission so the game thread never stalls
    // on submit_worker_'s mutex_ during mid-frame UBO/VB flushes.
    if (async_submit_enabled_ && non_imported_cpu_pools_.load(std::memory_order_acquire) == 0) {
        std::lock_guard flock(flush_mutex_);
        pending_pool_flushes_.emplace_back(storage_addr, size);
        return;
    }
    std::lock_guard lock(mutex_);
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(storage_addr, size);
    const uint64_t addr = backing ? backing : storage_addr;
    // Invalidate any cached device-local VkImage whose storage overlaps the CPU-flushed range
    // (e.g. nn::font::TextureCache glyph atlases written directly into a mapped memory pool).
    const uint64_t flush_end = addr + size;
    for (auto &[k, ct] : textures_) {
        if (!ct.uploaded) continue;
        const uint64_t tlen = ct.layout_size ? ct.layout_size : 1ull;
        const uint64_t tb0 = ct.backing_address ? ct.backing_address : ct.guest_address;
        const uint64_t tb1 = tb0 + tlen;
        if ((tb0 < flush_end && tb1 > addr) ||
            (ct.guest_address < storage_addr + size && ct.guest_address + tlen > storage_addr)) {
            ct.uploaded = false;
        }
    }
    const auto next = pools_by_storage_.upper_bound(addr);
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

void VulkanNvnEngine::on_texture_write_texels(uint64_t texture_address) {
    if (!texture_address) return;
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    for (auto &[k, ct] : textures_) {
        if (k.address == texture_address) ct.uploaded = false;
    }
}

void VulkanNvnEngine::on_texture_read_texels(const pc_aot::NvnTexture &texture) {
    if (!texture.address) return;
    drain_submit_queue();
    std::lock_guard lock(mutex_);
    const auto &d = texture.state.description;
    const TextureKey key{texture.address, d.width, d.height, std::max(d.depth, 1u),
                         std::max(d.levels, 1u), static_cast<uint32_t>(d.format),
                         static_cast<uint32_t>(d.target), static_cast<uint32_t>(d.samples)};
    const auto it = textures_.find(key);
    if (it == textures_.end() || !it->second.uploaded) return;
    auto &ct = it->second;
    const auto &fmt = nvk::format(d.format);
    if (!fmt.bytes || fmt.kind != FmtKind::Exact || fmt.depth || fmt.stencil) return;
    // Wait for GPU work and copy mip 0 back to guest memory so CPU ReadTexels sees GPU-rendered data.
    vk_check(vkQueueWaitIdle(queue_), "read_texels wait idle", &device_lost_);
    const size_t row_bytes = size_t((ct.width + fmt.block_w - 1) / fmt.block_w) * fmt.bytes;
    const size_t rows = (ct.height + fmt.block_h - 1) / fmt.block_h;
    const size_t raw_bytes = row_bytes * rows;
    if (!raw_bytes) return;
    BufferAlloc readback = create_buffer(raw_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    auto &slot = frames_[current_frame_];
    vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "read_texels wait fence", &device_lost_);
    vk_check(vkResetFences(device_, 1, &slot.fence), "read_texels reset fence", &device_lost_);
    vk_check(vkResetCommandBuffer(slot.cmd, 0), "read_texels reset cmd", &device_lost_);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "read_texels begin", &device_lost_);
    const VkImageLayout prev_layout = ct.layout;
    transition_image(slot.cmd, ct, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {ct.width, ct.height, 1};
    vkCmdCopyImageToBuffer(slot.cmd, ct.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    if (prev_layout != VK_IMAGE_LAYOUT_UNDEFINED && prev_layout != VK_IMAGE_LAYOUT_PREINITIALIZED)
        transition_image(slot.cmd, ct, prev_layout);
    vk_check(vkEndCommandBuffer(slot.cmd), "read_texels end", &device_lost_);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &slot.cmd;
    vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "read_texels submit", &device_lost_);
    vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "read_texels finish", &device_lost_);
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(texture.address, texture.layout.size);
    if (backing) {
        if (auto dst = horizon_.arena.writable(backing, texture.layout.size); dst.size() == texture.layout.size) {
            const bool linear = (d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
            if (linear) {
                const size_t pitch = texture.layout.layer_size / std::max(ct.height, 1u);
                if (pitch >= row_bytes && pitch * rows <= dst.size()) {
                    for (size_t y = 0; y < rows; ++y)
                        std::memcpy(dst.data() + y * pitch, static_cast<const uint8_t *>(readback.mapped) + y * row_bytes, row_bytes);
                }
            } else {
                (void)nvn_swizzle(&d, 0, 0, readback.mapped, row_bytes, dst.data());
            }
        }
    }
    destroy_buffer(readback);
}

void VulkanNvnEngine::on_program_set_shaders(const pc_aot::NvnProgramInfo &program) {
    std::lock_guard lock(mutex_);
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
            if (missing_shader_keys_.insert(key).second)
                std::cerr << "[RED] Missing PC SPIR-V shader " << key << " (stage " << st.stage << ")\n";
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
    if (!gfx_stages.empty()) bp.gfx_layout = &shader_lib_.layout_for(gfx_stages);
    if (bp.cs) {
        const CompiledShader *cs_arr[1] = {bp.cs};
        bp.cs_layout = &shader_lib_.layout_for(cs_arr);
        if (const auto it = compute_pipelines_.find(bp.cs->module); it != compute_pipelines_.end()) {
            bp.compute_pipeline = it->second;
        } else if (!pending_compute_pipelines_.contains(bp.cs->module)) {
            const VkShaderModule cs_mod = bp.cs->module;
            const VkPipelineLayout cs_lay = bp.cs_layout->pipeline_layout;
            auto build_cs = [this, cs_mod, cs_lay](VkPipelineCreateFlags flags) {
                PipelineResult res{};
                VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                cpi.flags = flags;
                cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                cpi.stage.module = cs_mod;
                cpi.stage.pName = "main";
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

void VulkanNvnEngine::materialize_device_local_pool(PoolEntry &pool) {
    if (pool.gpu.buffer || !pool.size) return;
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
        vk_check(vkQueueSubmit(queue_, 1, &si, upload_fence_), "submit vram upload", &device_lost_);
        vk_check(vkWaitForFences(device_, 1, &upload_fence_, VK_TRUE, UINT64_MAX), "wait vram upload", &device_lost_);
    }
    destroy_buffer(stg);
}

bool VulkanNvnEngine::read_guest_ubo_bytes(uint64_t addr, void *dst, size_t len) const {
    if (!addr || !len) return false;
    if (!dirty_ub_pages_.empty()) {
        const uint64_t pg0 = addr >> 12;
        if (const auto it = ub_updates_by_page_.find(pg0);
            it != ub_updates_by_page_.end() && it->second.epoch == submit_epoch_) {
            const auto &idxs = it->second.idxs;
            for (size_t k = idxs.size(); k-- > 0;) {
                const auto &u = pending_ub_updates_[idxs[k]];
                if (addr >= u.addr && addr + len <= u.addr + u.size) {
                    std::memcpy(dst, pending_ub_data_.data() + u.data_off + (addr - u.addr), len);
                    return true;
                }
            }
        }
    }
    return horizon_.virtual_memory.download(horizon_.arena, addr,
                                            std::span<uint8_t>(static_cast<uint8_t *>(dst), len));
}

uint64_t VulkanNvnEngine::pending_ub_range_gen(uint64_t addr, uint64_t size) const {
    if (dirty_ub_pages_.empty() || !addr || !size) return 0;
    const uint64_t p0 = addr >> 12;
    const uint64_t p1 = (addr + size - 1) >> 12;
    uint64_t combined = 0;
    bool overlaps = false;
    for (uint64_t p = p0; p <= p1; ++p) {
        const auto it = ub_updates_by_page_.find(p);
        if (it == ub_updates_by_page_.end() || it->second.epoch != submit_epoch_) continue;
        const auto &b = it->second;
        if (!overlaps) {
            for (size_t idx : b.idxs) {
                const auto &u = pending_ub_updates_[idx];
                if (u.addr < addr + size && u.addr + u.size > addr) {
                    overlaps = true;
                    break;
                }
            }
        }
        combined = mix64(combined, b.gen);
    }
    return overlaps ? (combined ? combined : 1ull) : 0ull;
}

void VulkanNvnEngine::flush_pending_ub_updates(VkCommandBuffer cmd) {
    if (!pending_unflushed_ubs_ || !cmd) return;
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

VulkanNvnEngine::PoolEntry *VulkanNvnEngine::find_buffer_pool(uint64_t addr, VkDeviceSize &offset,
                                                             VkDeviceSize &available) {
    if (!addr) return nullptr;
    // Use cached physical pools and sparse runs while the virtual mappings are unchanged.
    const uint64_t vm_gen = horizon_.virtual_memory.generation();
    for (const auto &m : pool_mru_) {
        if (m.pool && addr >= m.start && addr < m.end && (m.vmem_gen == 0 || m.vmem_gen == vm_gen)) {
            offset = m.base_off + (addr - m.start);
            available = m.end - addr;
            return m.pool;
        }
    }

    uint64_t vs = 0, ve = 0, pb = 0;
    if (!horizon_.virtual_memory.lookup_contiguous_run(addr, 1, vs, ve, pb)) return nullptr;
    const uint64_t phys = pb + (addr - vs);
    const auto next = pools_by_storage_.upper_bound(phys);
    if (next == pools_by_storage_.begin()) return nullptr;
    auto &pool = std::prev(next)->second;
    if (phys - pool.storage_addr >= pool.size) return nullptr;
    if (pool.device_local && !pool.gpu.buffer) materialize_device_local_pool(pool);

    offset = phys - pool.storage_addr;
    available = pool.size - offset;
    if (pb != vs) {
        // A sparse run can start before the backing buffer. Treat only its intersection
        // with the buffer as cached so a later lookup cannot underflow the Vulkan offset.
        const uint64_t prefix = std::min(addr - vs, offset);
        available = std::min(available, ve - addr);
        if ((pool.host_imported || pool.device_local) && pool.gpu.buffer)
            pool_mru_[pool_mru_next_++ & 15u] = {addr - prefix, addr + available, offset - prefix, vm_gen, &pool};
    } else if ((pool.host_imported || pool.device_local) && pool.gpu.buffer) {
        pool_mru_[pool_mru_next_++ & 15u] = {pool.storage_addr, pool.storage_addr + pool.size, 0, 0, &pool};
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

VulkanNvnEngine::CachedTexture *VulkanNvnEngine::get_or_create_texture(const pc_aot::NvnTexture &tex,
                                                                       bool upload_from_guest,
                                                                       VkCommandBuffer cmd) {
    CachedTexture *ct_ptr = nullptr;
    if (tex.serial) {
        if (const auto sit = tex_by_serial_.find(tex.serial); sit != tex_by_serial_.end()) {
            ct_ptr = sit->second;
            if (!upload_from_guest ||
                (ct_ptr->uploaded && (!ct_ptr->is_linear || ct_ptr->linear_sync_epoch == submit_epoch_))) {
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
    VkFormat target_vk_fmt = fmt.vk;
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
    const TextureKey key{tex.address, d.width, d.height, std::max(d.depth, 1u),
                         std::max(d.levels, 1u), static_cast<uint32_t>(d.format),
                         static_cast<uint32_t>(d.target), static_cast<uint32_t>(d.samples)};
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

        VkFormatProperties fprops{};
        vkGetPhysicalDeviceFormatProperties(gpu_, ct.vk_format, &fprops);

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
        if (!is_astc && fmt.block_w > 1 && ii.imageType == VK_IMAGE_TYPE_2D && ct.samples == 1) {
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
        create_image_memory(ct, ii);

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
        if (tex.address && ++addr_tex_count_[tex.address] > 1)
            ++diag_tex_alias_hits_;
        // Zero-initialize newly created uncompressed GPU targets/storage images (matches Metal/nvn_mtl.m
        // and prevents uninitialized VRAM NaNs in R11G11B10F/RGBA16F/R32F targets from poisoning lighting).
        if (!upload_from_guest && cmd && !is_astc && fmt.block_w == 1 && fmt.block_h == 1) {
            auto &created = it->second;
            end_render_pass(cmd);
            transition_image(cmd, created, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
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
    // Hash 256-row bands and copy ONLY changed bands from the host-imported VkBuffer.
    // For multi-MB font atlases, throttle periodic rescans to every 4 submits (~30-45 Hz) so we
    // don't thrash L3 cache hashing 20 MB on every single battle frame.
    const uint64_t lin_interval = (tex.layout.layer_size >= (1u << 20)) ? 4ull : 1ull;
    if (upload_from_guest && ct.is_linear && ct.uploaded &&
        (ct.linear_sync_epoch == 0 || (submit_epoch_ - ct.linear_sync_epoch) >= lin_interval) &&
        tex.address && active_slot_ && cmd && fmt.kind == FmtKind::Exact && !fmt.depth && !fmt.stencil) {
        pc_nvn_buffer src{};
        resolve_guest_buffer(tex.address, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src);
        const size_t pitch = tex.layout.layer_size / std::max(ct.height, 1u);
        const uint64_t backing = horizon_.virtual_memory.contiguous_backing(tex.address, tex.layout.layer_size);
        const auto raw = backing ? horizon_.arena.readable_prefix(backing, tex.layout.layer_size)
                                 : std::span<const uint8_t>{};
        if (src.buffer && fmt.bytes && pitch >= size_t(ct.width) * fmt.bytes &&
            (pitch % fmt.bytes == 0) && src.available >= tex.layout.layer_size &&
            raw.size() == tex.layout.layer_size) {
            constexpr uint32_t kBandRows = 256;
            const uint32_t nbands = (ct.height + kBandRows - 1) / kBandRows;
            if (ct.linear_band_hashes.size() != nbands) ct.linear_band_hashes.assign(nbands, 0);
            std::vector<VkBufferImageCopy> dirty;
            uint64_t total_nz = 0;
            for (uint32_t b = 0; b < nbands; ++b) {
                const uint32_t y0 = b * kBandRows;
                const uint32_t bh = std::min(kBandRows, ct.height - y0);
                const uint8_t *bp = raw.data() + size_t(y0) * pitch;
                const size_t blen = size_t(bh) * pitch;
                // Fast sampled 64-bit word hash (every 32 bytes hits every glyph tile at 4x speed) + non-zero check
                uint64_t h = 14695981039346656037ull;
                const auto *qw = reinterpret_cast<const uint64_t *>(bp);
                const size_t nq = blen / 8;
                uint64_t b_or = 0;
                for (size_t q = 0; q < nq; q += 4) {
                    const uint64_t v = qw[q];
                    b_or |= v;
                    h ^= v;
                    h *= 1099511628211ull;
                }
                if (b_or) ++total_nz;
                if (h != ct.linear_band_hashes[b]) {
                    ct.linear_band_hashes[b] = h;
                    VkBufferImageCopy region{};
                    region.bufferOffset = src.offset + size_t(y0) * pitch;
                    region.bufferRowLength = static_cast<uint32_t>(pitch / fmt.bytes);
                    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    region.imageOffset = {0, static_cast<int32_t>(y0), 0};
                    region.imageExtent = {ct.width, bh, 1};
                    dirty.push_back(region);
                }
            }
            static int lin_log = 0;
            if (!dirty.empty() && lin_log < 10) {
                ++lin_log;
                std::cerr << "[LIN-SYNC] #" << lin_log << " addr=0x" << std::hex << tex.address << std::dec
                          << " " << ct.width << "x" << ct.height << " dirty_bands=" << dirty.size()
                          << "/" << nbands << " nz_bands=" << total_nz << " pitch=" << pitch << " nz_list=";
                int first_nz_band = -1;
                for (uint32_t b = 0; b < nbands; ++b) {
                    const uint32_t y0 = b * kBandRows;
                    const uint32_t bh = std::min(kBandRows, ct.height - y0);
                    const auto *qw = reinterpret_cast<const uint64_t *>(raw.data() + size_t(y0) * pitch);
                    const size_t nq = (size_t(bh) * pitch) / 8;
                    uint64_t bor = 0;
                    for (size_t q = 0; q < nq; q += 4) bor |= qw[q];
                    if (bor) {
                        std::cerr << b << ",";
                        if (first_nz_band < 0) first_nz_band = static_cast<int>(b);
                    }
                }
                std::cerr << "\n";
                if (lin_log == 1 && first_nz_band >= 0 && ct.width <= 4096) {
                    const uint32_t y0 = static_cast<uint32_t>(first_nz_band) * kBandRows;
                    const uint32_t dump_h = std::min<uint32_t>(ct.height - y0, 768);
                    std::ofstream pgm("/tmp/font_atlas_nz.pgm", std::ios::binary);
                    if (pgm) {
                        pgm << "P5\n" << ct.width << " " << dump_h << "\n255\n";
                        for (uint32_t y = 0; y < dump_h; ++y)
                            pgm.write(reinterpret_cast<const char *>(raw.data() + size_t(y0 + y) * pitch), ct.width);
                    }
                }
            }
            if (!dirty.empty()) {
                end_render_pass(cmd);
                transition_image(cmd, ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                vkCmdCopyBufferToImage(cmd, src.buffer, ct.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       static_cast<uint32_t>(dirty.size()), dirty.data());
                transition_image(cmd, ct, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            ct.linear_sync_epoch = submit_epoch_;
        } else {
            ct.uploaded = false;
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
        if (tex.layout.size && horizon_.virtual_memory.download(horizon_.arena, tex.address, tex_upload_scratch_)) {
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
                    vkCmdCopyBufferToImage(cmd, cur_buf, ct.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                           static_cast<uint32_t>(batch.size()), batch.data());
                }
                transition_image(cmd, ct, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                ct.uploaded = true;
                ct.linear_sync_epoch = submit_epoch_;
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
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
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
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                             0, 1, &feedback, 0, nullptr, 0, nullptr);
    }
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = fb_key.pass;
    bi.framebuffer = fb;
    bi.renderArea.extent = active_rt_extent_;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    ++acc_passes_;
    in_render_pass_ = true;
    last_bound_pipe_ = VK_NULL_HANDLE;
    dyn_valid_ = false;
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
    vkCmdEndRenderPass(cmd);
    in_render_pass_ = false;
    for (uint32_t i = 0; i < active_color_count_; ++i)
        if (written_linear_colors_ & (1u << i)) publish_linear_color(cmd, *active_color_[i]);
    written_linear_colors_ = 0;
    last_bound_pipe_ = VK_NULL_HANDLE;
    last_bound_gfx_dset_ = VK_NULL_HANDLE;
    last_bound_gfx_layout_ = VK_NULL_HANDLE;
    last_bound_dyn_count_ = 0;
    invalidate_desc_fastpath();
    dyn_valid_ = false;
    dyn_depth_valid_ = false;
    dyn_color_valid_ = false;
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    dyn_vin_valid_ = false;
#endif
    dyn_vp_dirty_ = true;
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

void VulkanNvnEngine::apply_viewport_and_scissor(VkCommandBuffer cmd) {
    const float w = vp_custom_ ? vp_w_ : static_cast<float>(active_rt_extent_.width);
    const float h = vp_custom_ ? vp_h_ : static_cast<float>(active_rt_extent_.height);
    const float x = vp_custom_ ? vp_x_ : 0.0f;
    const float y = vp_custom_ ? vp_y_ : 0.0f;
    VkViewport vp{};
    if (current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        // Negative Vulkan viewport height maps NVN clip +Y up to the top of the viewport.
        vp = {x, static_cast<float>(active_rt_extent_.height) - y, w, -h, depth_near_, depth_far_};
    } else {
        // NVN UPPER_LEFT puts window y=0 at the top while clip +Y is still up (matching Metal
        // positive viewport height), so Vulkan uses y + h with negative height -h.
        vp = {x, y + h, w, -h, depth_near_, depth_far_};
    }
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D sc = scissor_custom_ ? scissor_ : VkRect2D{{0, 0}, active_rt_extent_};
    if (scissor_custom_ && current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        const int32_t flipped_y = static_cast<int32_t>(active_rt_extent_.height) - sc.offset.y - static_cast<int32_t>(sc.extent.height);
        sc.offset.y = std::max(0, flipped_y);
    }
    vkCmdSetScissor(cmd, 0, 1, &sc);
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

    if (!created) {
        bool all_fresh = true;
        for (uint32_t lvl = clamped_base; lvl < level_end; ++lvl) {
            const uint64_t lvl_ep = (lvl < entry.level_epochs.size()) ? entry.level_epochs[lvl] : entry.epoch;
            if (lvl_ep != feedback_epoch_) { all_fresh = false; break; }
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
    transition_image(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition_image(cmd, snapshot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (uint32_t level = clamped_base; level < level_end; ++level) {
        if (!created && level < entry.level_epochs.size() && entry.level_epochs[level] == feedback_epoch_)
            continue;
        for (const auto aspect : {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
            if (!(source.aspect & aspect)) continue;
            VkImageCopy region{};
            region.srcSubresource = region.dstSubresource = {aspect, level, 0, source.layers};
            region.extent = {std::max(1u, source.width >> level), std::max(1u, source.height >> level), 1};
            vkCmdCopyImage(cmd, source.image, source.layout, snapshot.image, snapshot.layout, 1, &region);
        }
        if (level < entry.level_epochs.size()) entry.level_epochs[level] = feedback_epoch_;
    }
    transition_image(cmd, snapshot, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (clamped_base == 0 && clamped_count >= source.levels) entry.epoch = feedback_epoch_;
    ++stats_.feedback_copies;
    if (passdump_active_)
        std::cerr << "[PD] SNAPSHOT src=0x" << std::hex << source.guest_address
                  << " " << std::dec << source.width << "x" << source.height
                  << " mips=" << clamped_base << "+" << clamped_count
                  << " fmt=" << int(source.vk_format) << " epoch=" << feedback_epoch_ << "\n";
}

void VulkanNvnEngine::invalidate_pool_mru(const PoolEntry *target) {
    for (auto &m : pool_mru_) {
        if (!target || m.pool == target) m = {};
    }
}

void VulkanNvnEngine::invalidate_desc_fastpath() {
    last_desc_layout_ = nullptr;
    last_prep_has_rt_alias_ = true;
}

VkDescriptorSet VulkanNvnEngine::desc_cache_find(const FrameSlot &slot, uint64_t sig) {
    const size_t n = slot.desc_cache.size();
    if (!n) return VK_NULL_HANDLE;
    const size_t mask = n - 1;
    size_t i = static_cast<size_t>(sig ^ (sig >> 29)) & mask;
    const uint32_t gen = slot.desc_cache_gen;
    for (;;) {
        const auto &e = slot.desc_cache[i];
        if (e.gen != gen) return VK_NULL_HANDLE;
        if (e.key == sig) return e.set;
        i = (i + 1) & mask;
    }
}

void VulkanNvnEngine::desc_cache_insert(FrameSlot &slot, uint64_t sig, VkDescriptorSet set) {
    if (slot.desc_cache.empty()) {
        slot.desc_cache.resize(4096);
    } else if (slot.desc_cache_count * 3 >= slot.desc_cache.size() * 2) {
        std::vector<FrameSlot::DescCacheEntry> next(slot.desc_cache.size() * 2);
        const size_t nmask = next.size() - 1;
        const uint32_t gen = slot.desc_cache_gen;
        for (const auto &old : slot.desc_cache) {
            if (old.gen != gen) continue;
            size_t j = static_cast<size_t>(old.key ^ (old.key >> 29)) & nmask;
            while (next[j].gen == gen) j = (j + 1) & nmask;
            next[j] = old;
        }
        slot.desc_cache = std::move(next);
    }
    const size_t mask = slot.desc_cache.size() - 1;
    size_t i = static_cast<size_t>(sig ^ (sig >> 29)) & mask;
    const uint32_t gen = slot.desc_cache_gen;
    while (slot.desc_cache[i].gen == gen) {
        if (slot.desc_cache[i].key == sig) {
            slot.desc_cache[i].set = set;
            return;
        }
        i = (i + 1) & mask;
    }
    slot.desc_cache[i] = {sig, set, gen};
    ++slot.desc_cache_count;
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

uint64_t VulkanNvnEngine::layout_ub_range_gen(const ProgramLayout &layout) const {
    if (dirty_ub_pages_.empty()) return 0;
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
    return combined;
}

const VulkanNvnEngine::CachedSampPoolEntry *VulkanNvnEngine::resolve_samp_pool_entry(uint32_t samp_id) {
    if (!bound_samp_pool_ || samp_id >= 8192) return nullptr;
    const uint64_t gen = horizon_.sampler_pool_gen.load(std::memory_order_acquire);
    if (gen != cached_samp_pool_gen_ || bound_samp_pool_ != cached_samp_pool_addr_) {
        cached_samp_pool_gen_ = gen;
        cached_samp_pool_addr_ = bound_samp_pool_;
        if (++samp_cache_epoch_ == 0) {
            for (auto &e : samp_pool_flat_) e.gen = 0;
            samp_cache_epoch_ = 1;
        }
    }
    if (samp_id < samp_pool_flat_.size() && samp_pool_flat_[samp_id].gen == samp_cache_epoch_)
        return &samp_pool_flat_[samp_id];
    if (samp_id >= samp_pool_flat_.size())
        samp_pool_flat_.resize((size_t(samp_id) + 256) & ~size_t(255));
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
    auto &e = samp_pool_flat_[samp_id];
    e.gen = samp_cache_epoch_;
    e.has_desc = found;
    if (found) {
        e.sampler = sampler_cache_.get(sstate);
        e.min_lod = sstate.min_lod;
        e.max_lod = sstate.max_lod;
    } else {
        e.sampler = sampler_cache_.default_sampler();
        e.min_lod = 0.0f;
        e.max_lod = 1000.0f;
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
    const uint64_t gen = horizon_.texture_pool_gen.load(std::memory_order_acquire);
    if (gen != cached_tex_pool_gen_ || bound_tex_pool_ != cached_tex_pool_addr_) {
        cached_tex_pool_gen_ = gen;
        cached_tex_pool_addr_ = bound_tex_pool_;
        if (++tex_cache_epoch_ == 0) {
            for (auto &e : tex_pool_flat_) e.gen = 0;
            tex_cache_epoch_ = 1;
        }
    }
    if (tex_id < tex_pool_flat_.size() && tex_pool_flat_[tex_id].gen == tex_cache_epoch_) {
        auto &e = tex_pool_flat_[tex_id];
        if (!e.valid || !e.ct) return &e;
        if (!upload_from_guest ||
            (e.ct->uploaded && (!e.ct->is_linear || e.ct->linear_sync_epoch == submit_epoch_))) {
            return &e;
        }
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
    if (tex_id >= tex_pool_flat_.size())
        tex_pool_flat_.resize((size_t(tex_id) + 256) & ~size_t(255));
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
    auto &e = tex_pool_flat_[tex_id];
    e = {};
    e.gen = tex_cache_epoch_;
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
                svk.format = vf.vk;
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

    auto read_guest_ubo_u32 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint32_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        const auto &ub = bound_ubos_[stage][ubo_slot];
        if (!ub.addr || byte_off + 4 > ub.size) return 0;
        uint32_t val = 0;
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
    for (size_t bi = 0; bi < layout.bindings.size(); ++bi) {
        const auto &b = layout.bindings[bi];
        if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
            b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            b.type == VK_DESCRIPTOR_TYPE_SAMPLER)
            continue;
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
            if (can_snapshot) {
                uint32_t sb = 0, sc = ct->levels;
                compute_snap_mips(sb, sc);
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
                // NVN texture fetches see the contents before the overlapping writes.
                // Retain that version until the next game barrier or submission.
                uint32_t sb = 0, sc = ct->levels;
                compute_snap_mips(sb, sc);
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
        if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) ct->uploaded = true;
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
                                                         const ProgramLayout &layout, const BoundProgram &prog) {
    if (layout.bindings.empty() || !active_slot_) return nullptr;

    // Hash the exact set of bound Vulkan resources so identical draws skip vkUpdateDescriptorSets.
    uint64_t sig = mix64(14695981039346656037ull, reinterpret_cast<uintptr_t>(layout.set_layout));
    auto mix_buf = [&](const VkDescriptorBufferInfo &bi) {
        sig = mix64(mix64(mix64(sig, reinterpret_cast<uintptr_t>(bi.buffer)), bi.offset), bi.range);
    };
    auto mix_img = [&](const VkDescriptorImageInfo &ii) {
        sig = mix64(mix64(mix64(sig, reinterpret_cast<uintptr_t>(ii.sampler)),
                          reinterpret_cast<uintptr_t>(ii.imageView)),
                    static_cast<uint64_t>(ii.imageLayout));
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

    auto read_guest_ubo_u32 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint32_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        const auto &ub = bound_ubos_[stage][ubo_slot];
        if (!ub.addr || byte_off + 4 > ub.size) return 0;
        uint32_t val = 0;
        read_guest_ubo_bytes(ub.addr + byte_off, &val, 4);
        return val;
    };

    auto read_guest_ubo_u64 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint64_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        const auto &ub = bound_ubos_[stage][ubo_slot];
        if (!ub.addr || byte_off + 8 > ub.size) return 0;
        uint64_t val = 0;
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
                    if (!layout.uses_push_descriptor) mix_buf(rw.buf);
                } else {
                    VkBuffer sb = VK_NULL_HANDLE;
                    VkDeviceSize so = 0;
                    uint8_t *ptr = nullptr;
                    if (allocate_staging(*active_slot_, DMSH_DRV_SIZE, 256, sb, so, ptr)) {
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
                        if (!layout.uses_push_descriptor) mix_buf(rw.buf);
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
                if (!layout.uses_push_descriptor) mix_buf(rw.buf);
            } else if (b.kind == BindingKind::CbufDriver2) {
                // Build NVN driver c[2] handle tables (cached per-stage while handles are unchanged).
                auto &c2 = active_slot_->cached_c2[stage];
                if (c2.buf && c2.gen == handle_gen_[stage]) {
                    rw.buf = {c2.buf, c2.off, DMSH_DRV_SIZE};
                    if (!layout.uses_push_descriptor) mix_buf(rw.buf);
                } else {
                    VkBuffer sb = VK_NULL_HANDLE;
                    VkDeviceSize so = 0;
                    uint8_t *ptr = nullptr;
                    if (allocate_staging(*active_slot_, DMSH_DRV_SIZE, 256, sb, so, ptr)) {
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
                        if (!layout.uses_push_descriptor) mix_buf(rw.buf);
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
                    if (allocate_staging(*active_slot_, SupportBytes, 256, sb, so, ptr)) {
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
                if (!layout.uses_push_descriptor) mix_buf(rw.buf);
            } else if (b.kind == BindingKind::CbufSizes) {
                // DMSH_CBSIZE_BANK (slot 25): 14 u32 bound UBO sizes rounded up to 256 bytes (cached per-stage).
                constexpr VkDeviceSize SizeBytes = 16 * ((DMSH_CBSIZE_SLOTS + 3) / 4);
                auto &csz = active_slot_->cached_cbsize[stage];
                if (csz.buf && csz.gen == ubo_gen_[stage]) {
                    rw.buf = {csz.buf, csz.off, SizeBytes};
                    if (!layout.uses_push_descriptor) mix_buf(rw.buf);
                } else {
                    uint32_t sizes[16]{};
                    for (uint32_t r = 0; r < DMSH_CBSIZE_SLOTS; ++r) {
                        const auto &u = bound_ubos_[stage][r];
                        if (u.addr && u.size) {
                            const uint64_t rounded = (u.size + 255ull) & ~255ull;
                            sizes[r] = static_cast<uint32_t>(std::min<uint64_t>(rounded, 65536ull));
                        }
                    }
                    VkBuffer sb = VK_NULL_HANDLE;
                    VkDeviceSize so = 0;
                    uint8_t *ptr = nullptr;
                    if (allocate_staging(*active_slot_, SizeBytes, 256, sb, so, ptr)) {
                        std::memcpy(ptr, sizes, SizeBytes);
                        csz = {sb, so, ubo_gen_[stage]};
                        rw.buf = {sb, so, SizeBytes};
                        if (!layout.uses_push_descriptor) mix_buf(rw.buf);
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, SizeBytes};
                    }
                }
            } else if (b.kind == BindingKind::CbufSblen) {
                // DMSH_SBLEN_BANK (slot 27): static UBO allocated once at init.
                constexpr VkDeviceSize LenBytes = DMSH_SBLEN_SLOTS * 8u;
                rw.buf = {sblen_ubo_.buffer, 0, LenBytes};
                if (!layout.uses_push_descriptor) sig = mix64(sig, static_cast<uint64_t>(b.kind));
            } else if (b.kind == BindingKind::CbufTbias) {
                rw.buf = {dummy_ubo_.buffer, 0, DMSH_TBIAS_SLOTS * 4u};
                mix_buf(rw.buf);
            } else if (b.kind == BindingKind::SbufBindlessUbo) {
                const uint64_t addr = read_guest_ubo_u64(stage, b.slot, b.byte_offset);
                pc_nvn_buffer resolved{};
                if (addr) resolve_guest_buffer(addr, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &resolved);
                const VkDeviceSize range = resolved.buffer
                    ? std::min<VkDeviceSize>(resolved.available, max_ssbo_range_) : 0u;
                if (resolved.buffer && range > 0) rw.buf = {resolved.buffer, resolved.offset, range};
                else rw.buf = {dummy_ubo_.buffer, 0, 65536};
                mix_buf(rw.buf);
            } else {
                const bool use_ubo_table = is_ubo || b.kind == BindingKind::SbufCsUbo;
                const auto &table = use_ubo_table ? bound_ubos_[stage] : bound_ssbos_[stage];
                const int32_t idx = (b.kind == BindingKind::CbufGame || b.kind == BindingKind::SbufSlot ||
                                     b.kind == BindingKind::SbufCsUbo)
                    ? b.slot : static_cast<int32_t>(b.binding);
                const auto slot_binding = (idx >= 0 && idx < static_cast<int32_t>(table.size()))
                    ? table[idx] : BufferBinding{};
                const VkDeviceSize max_range = is_ubo ? max_ubo_range_ : max_ssbo_range_;
                const uint64_t range_gen = (is_ubo && slot_binding.addr && slot_binding.size && slot_binding.size <= max_ubo_range_)
                    ? pending_ub_range_gen(slot_binding.addr, slot_binding.size) : 0ull;
                if (range_gen != 0) {
                    // Longshot RX_VK_UB_SNAPSHOT: serve inline-updated UBOs directly from staging ring
                    // using per-page generation keys so updating one small UBO never invalidates other
                    // cached 64 KB UBO snapshots.
                    const uint64_t snap_key = (slot_binding.addr << 16) ^ slot_binding.size;
                    auto &se = ub_snap_cache_[snap_key];
                    if (se.buf && se.epoch == submit_epoch_ && se.gen == range_gen) {
                        rw.buf = {se.buf, se.off, slot_binding.size};
                    } else {
                        VkBuffer sb = VK_NULL_HANDLE;
                        VkDeviceSize so = 0;
                        uint8_t *ptr = nullptr;
                        if (allocate_staging(*active_slot_, slot_binding.size, std::max<VkDeviceSize>(min_ubo_align_, 256u), sb, so, ptr)) {
                            if (!horizon_.virtual_memory.download(
                                    horizon_.arena, slot_binding.addr,
                                    std::span<uint8_t>(ptr, static_cast<size_t>(slot_binding.size)))) {
                                std::memset(ptr, 0, static_cast<size_t>(slot_binding.size));
                            }
                            // Overlay all pending updates touching this UBO range in chronological order.
                            const uint64_t u0 = slot_binding.addr;
                            const uint64_t u1 = u0 + slot_binding.size;
                            const uint64_t p0 = u0 >> 12;
                            const uint64_t p1 = (u1 - 1) >> 12;
                            if (p0 == p1) {
                                if (const auto pit = ub_updates_by_page_.find(p0);
                                    pit != ub_updates_by_page_.end() && pit->second.epoch == submit_epoch_) {
                                    for (size_t uidx : pit->second.idxs) {
                                        const auto &u = pending_ub_updates_[uidx];
                                        const uint64_t lo = std::max(u0, u.addr);
                                        const uint64_t hi = std::min(u1, u.addr + u.size);
                                        if (lo < hi)
                                            std::memcpy(ptr + (lo - u0),
                                                        pending_ub_data_.data() + u.data_off + (lo - u.addr),
                                                        static_cast<size_t>(hi - lo));
                                    }
                                }
                            } else {
                                ub_merge_scratch_.clear();
                                for (uint64_t p = p0; p <= p1; ++p) {
                                    if (const auto pit = ub_updates_by_page_.find(p);
                                        pit != ub_updates_by_page_.end() && pit->second.epoch == submit_epoch_)
                                        ub_merge_scratch_.insert(ub_merge_scratch_.end(),
                                                                 pit->second.idxs.begin(), pit->second.idxs.end());
                                }
                                std::sort(ub_merge_scratch_.begin(), ub_merge_scratch_.end());
                                ub_merge_scratch_.erase(std::unique(ub_merge_scratch_.begin(), ub_merge_scratch_.end()),
                                                        ub_merge_scratch_.end());
                                for (size_t uidx : ub_merge_scratch_) {
                                    const auto &u = pending_ub_updates_[uidx];
                                    const uint64_t lo = std::max(u0, u.addr);
                                    const uint64_t hi = std::min(u1, u.addr + u.size);
                                    if (lo < hi)
                                        std::memcpy(ptr + (lo - u0),
                                                    pending_ub_data_.data() + u.data_off + (lo - u.addr),
                                                    static_cast<size_t>(hi - lo));
                                }
                            }
                            se = {sb, so, range_gen, submit_epoch_};
                            rw.buf = {sb, so, slot_binding.size};
                        } else {
                            rw.buf = {dummy_ubo_.buffer, 0, std::min<VkDeviceSize>(65536u, max_ubo_range_)};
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
                    pc_nvn_buffer resolved{};
                    if (slot_binding.addr && slot_binding.size)
                        resolve_guest_buffer(slot_binding.addr,
                                             (is_ubo || b.kind == BindingKind::SbufCsUbo)
                                                 ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                                                 : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                             &resolved);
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
                    if (is_dyn_ubo) {
                        if (rw.buf.offset <= UINT32_MAX && (rw.buf.offset % min_ubo_align_) == 0) {
                            dyn_offsets[dyn_count++] = static_cast<uint32_t>(rw.buf.offset);
                            rw.buf.offset = 0;
                        } else {
                            dyn_offsets[dyn_count++] = 0;
                        }
                    }
                    if (!layout.uses_push_descriptor) mix_buf(rw.buf);
                }
            }
        } else {
            VkImageView view = dummy_texture_.view;
            VkImageLayout img_layout = VK_IMAGE_LAYOUT_GENERAL;
            VkSampler samp = sampler_cache_.default_sampler();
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
                            svk.format = vf.vk;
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
                samp = get_sampler_by_id(samp_id);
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
        pfn_cmd_push_descriptor_set_(cmd, bind_point, layout.pipeline_layout, 0,
                                     static_cast<uint32_t>(write_count), vk_ptr);
        ++stats_.descriptor_sets_written;
        return nullptr;
    }

    VkDescriptorSet dset = desc_cache_find(*active_slot_, sig);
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
        desc_cache_insert(*active_slot_, sig, dset);
        ++stats_.descriptor_sets_written;
    }
    const uint32_t *dyn_ptr = dyn_count ? dyn_offsets.data() : nullptr;
    if (bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        const bool same_dyn = (dyn_count == last_bound_dyn_count_) &&
            (!dyn_count || std::memcmp(dyn_ptr, last_bound_dyn_offsets_.data(), dyn_count * sizeof(uint32_t)) == 0);
        if (dset != last_bound_gfx_dset_ || layout.pipeline_layout != last_bound_gfx_layout_ || !same_dyn) {
            vkCmdBindDescriptorSets(cmd, bind_point, layout.pipeline_layout, 0, 1, &dset, dyn_count, dyn_ptr);
            last_bound_gfx_dset_ = dset;
            last_bound_gfx_layout_ = layout.pipeline_layout;
            last_bound_dyn_count_ = dyn_count;
            if (dyn_count)
                std::memcpy(last_bound_dyn_offsets_.data(), dyn_ptr, dyn_count * sizeof(uint32_t));
        }
    } else {
        vkCmdBindDescriptorSets(cmd, bind_point, layout.pipeline_layout, 0, 1, &dset, dyn_count, dyn_ptr);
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
    if (!bound_gfx_prog_ && bound_gfx_program_) {
        const auto it = programs_.find(bound_gfx_program_);
        if (it != programs_.end()) bound_gfx_prog_ = &it->second;
    }
    if (!bound_gfx_prog_ || !bound_gfx_prog_->vs || !bound_gfx_prog_->gfx_layout) {
        if (skip_missing_shaders_) {
            if (missing_programs_.insert(bound_gfx_program_).second)
                std::cerr << "[RED] Skipping draws for NVN program " << bound_gfx_program_
                          << " without translated SPIR-V\n";
            return PC_NVN_SKIP_DRAW;
        }
        return "Unregistered or missing SPIR-V graphics program";
    }
    const auto &prog = *bound_gfx_prog_;
    if (!active_color_count_ && !active_depth_) return "No active NVN render target";

    const float cur_vp_w = vp_custom_ && vp_w_ > 0.0f ? vp_w_ : static_cast<float>(std::max(1u, active_rt_extent_.width));
    const float cur_vp_h = vp_custom_ && vp_h_ > 0.0f ? vp_h_ : static_cast<float>(std::max(1u, active_rt_extent_.height));
    const float cur_pt_raw = ps->point_size;
    const float cur_pt = std::isfinite(cur_pt_raw) && cur_pt_raw > 0.0f
        ? std::clamp(cur_pt_raw, point_size_range_[0], point_size_range_[1]) : 1.0f;
    const std::array<float, 4> cur_vp{cur_vp_w, cur_vp_h, cur_pt, 0.0f};
    const uint64_t live_tex_gen = horizon_.texture_pool_gen.load(std::memory_order_acquire);
    const uint64_t live_samp_gen = horizon_.sampler_pool_gen.load(std::memory_order_acquire);
    const bool base_desc_match =
        in_render_pass_ && !last_prep_has_rt_alias_ && !has_draw_feedback_ &&
        last_desc_layout_ == prog.gfx_layout &&
        last_desc_vs_ == prog.vs && last_desc_fs_ == prog.fs &&
        !prog.gs && !prog.tcs && !prog.tes &&
        last_bound_gfx_layout_ == prog.gfx_layout->pipeline_layout &&
        last_bound_gfx_dset_ != VK_NULL_HANDLE &&
        last_desc_ubo_gen_ == ubo_gen_ &&
        last_desc_ssbo_gen_ == ssbo_gen_ &&
        last_desc_handle_gen_ == handle_gen_ &&
        last_desc_tex_pool_ == bound_tex_pool_ &&
        last_desc_samp_pool_ == bound_samp_pool_ &&
        live_tex_gen == cached_tex_pool_gen_ &&
        live_samp_gen == cached_samp_pool_gen_ &&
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
         !active_depth_read_only_ && !prog.gfx_layout->has_bindless_ubo_refs &&
         prepared_tex_layout_ == prog.gfx_layout &&
         last_desc_layout_ == prog.gfx_layout &&
         last_desc_handle_gen_ == handle_gen_ &&
         last_desc_tex_pool_ == bound_tex_pool_ &&
         last_desc_samp_pool_ == bound_samp_pool_ &&
         live_tex_gen == cached_tex_pool_gen_ &&
         live_samp_gen == cached_samp_pool_gen_ &&
         last_desc_tex_epoch_ == tex_cache_epoch_ &&
         last_desc_samp_epoch_ == samp_cache_epoch_ &&
         last_desc_rt_gen_ == active_rt_gen_);
    if (!skip_tex_prep) {
        prepare_textures_for_layout(cmd, *prog.gfx_layout, ps, prog.fs ? prog.fs->frag_out_map : 0u);
    }

    PipelineKey &key = pipe_key_scratch_;
    std::memset(&key, 0, dyn_caps_.vertex_input_dynamic ? offsetof(PipelineKey, vertex) : sizeof key);
    uint32_t live_integer_targets = 0;
    for (uint32_t i = 0; i < active_color_count_; ++i)
        live_integer_targets |= integer_color_output(active_color_formats_[i]) << (i * 2);
    key.integer_targets = live_integer_targets;
    key.shader_modules = {prog.vs->module, prog.tcs ? prog.tcs->module : VK_NULL_HANDLE,
                          prog.tes ? prog.tes->module : VK_NULL_HANDLE, prog.gs ? prog.gs->module : VK_NULL_HANDLE,
                          prog.fs ? shader_lib_.fragment_module(*prog.fs, live_integer_targets) : VK_NULL_HANDLE};
    key.layout = prog.gfx_layout->pipeline_layout;
    key.render_pass_hash = active_pipeline_pass_hash_;
    if (active_color_feedback_mask_) key.feedback_flags |= VK_PIPELINE_CREATE_COLOR_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
    if (active_depth_feedback_) key.feedback_flags |= VK_PIPELINE_CREATE_DEPTH_STENCIL_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
    const auto live_topo_info = nvk::topology(primitive);
    const VkPrimitiveTopology live_vk_topo = live_topo_info.supported ? live_topo_info.topo : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (dyn_caps_.eds1) {
        if (primitive == NVN_DRAW_PRIMITIVE_PATCHES) {
            key.primitive = NVN_DRAW_PRIMITIVE_PATCHES;
        } else if (dyn_caps_.eds1_topo_unrestricted) {
            key.primitive = NVN_DRAW_PRIMITIVE_TRIANGLES;
        } else {
            switch (live_vk_topo) {
            case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: key.primitive = NVN_DRAW_PRIMITIVE_POINTS; break;
            case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
            case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
            case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
            case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: key.primitive = NVN_DRAW_PRIMITIVE_LINES; break;
            default: key.primitive = NVN_DRAW_PRIMITIVE_TRIANGLES; break;
            }
        }
    } else {
        key.primitive = primitive;
    }
    key.color_attachments = active_color_count_;
    key.has_depth = active_depth_ ? 1u : 0u;
    key.rp_samples = active_rt_samples_ ? active_rt_samples_ : 1u;
    key.y_flip = dyn_caps_.eds1 ? 0u : (current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT ? 1u : 0u);
    const uint32_t live_depth_minus_one =
        (horizon_.nvn_depth_mode.load(std::memory_order_relaxed) == NVN_DEPTH_MODE_NEAR_IS_MINUS_W) ? 1u : 0u;
    key.depth_minus_one = dyn_caps_.eds3_depth_clip_neg_one ? 0u : live_depth_minus_one;
    key.prim_restart = dyn_caps_.eds2 ? 0u : ps->prim_restart_enable;
    key.depth_clamp = dyn_caps_.eds3_depth_clamp ? 0u : ps->depth_clamp_enable;
    key.rasterizer_discard = dyn_caps_.eds2 ? 0u : ps->rasterizer_discard;
    key.patch_size = primitive == NVN_DRAW_PRIMITIVE_PATCHES ? static_cast<uint32_t>(ps->patch_size) : 0u;
    const uint32_t live_frag_out_map = prog.fs ? prog.fs->frag_out_map : 0u;
    key.frag_out_map = dyn_caps_.eds3_color_write_mask ? 0u : live_frag_out_map;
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
    uint32_t live_channels_mask = 0;
    for (uint32_t i = 0; i < active_color_count_; ++i) {
        const uint32_t channels = 0xfu << (4 * i);
        live_channels_mask |= ps->channels.mask & channels;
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

    // Per-frame scene draws (widescreen 2D color RT or widescreen single-layer depth prepass >= 640x360,
    // non-linear, single-layer, after initial boot frames) compile non-blockingly on background threads so
    // first-time shader misses never freeze gameplay. Small, square (e.g. 512x512/1024x1024 env/sky/shadow/LUT),
    // layered/cubemap, linear, and boot one-shot bakes still wait synchronously so cold-cache runs never
    // permanently lose lighting or shadow bakes.
    const bool single_layer_widescreen = active_rt_layers_ == 1 && (
        (active_color_count_ > 0 && active_color_[0] && active_color_[0]->layers == 1 && active_color_[0]->depth == 1) ||
        (active_color_count_ == 0 && active_depth_ && active_depth_->layers == 1 && active_depth_->depth == 1));
    const bool can_skip_async = config_.async_pipelines && !config_.prewarm_frames && async_skip_draws_ &&
        linear_color_mask_ == 0 && stats_.presents >= 2 &&
        single_layer_widescreen &&
        active_rt_extent_.width > active_rt_extent_.height &&
        active_rt_extent_.width >= 640 && active_rt_extent_.height >= 360;

    VkPipeline pipe = VK_NULL_HANDLE;
    PipelineResult result;
    bool cache_ready = false;
    if (last_graphics_pipeline_ && last_graphics_pipeline_->first == key) {
        pipe = last_graphics_pipeline_->second;
    } else {
        const size_t kh = PipelineKeyHash{}(key);
        auto &hc = pipe_hot_cache_[kh & 63u];
        if (hc.entry && hc.hash == kh && hc.entry->first == key) {
            pipe = hc.entry->second;
            last_graphics_pipeline_ = hc.entry;
        } else if (const auto pit = graphics_pipelines_.find(key); pit != graphics_pipelines_.end()) {
            pipe = pit->second;
            last_graphics_pipeline_ = &*pit;
            hc = {kh, last_graphics_pipeline_};
        }
    }
    if (!pipe) {
    if (const auto pend = pending_pipelines_.find(key); pend != pending_pipelines_.end()) {
        if (pend->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            result = pend->second.get();
            pending_pipelines_.erase(pend);
            if (result.error) return result.error;
            pipe = result.pipeline;
            last_graphics_pipeline_ = &*graphics_pipelines_.emplace(key, pipe).first;
            record_pipeline_creation(result.elapsed, result.feedback);
        } else if (can_skip_async) {
            return PC_NVN_SKIP_DRAW;
        }
    } else {
        std::array<VkPipelineShaderStageCreateInfo, 5> stages{};
        uint32_t count = 0;
        auto add = [&](VkShaderModule module, VkShaderStageFlagBits stage) {
            if (!module) return;
            auto &s = stages[count++];
            s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            s.stage = stage;
            s.module = module;
            s.pName = "main";
        };
        add(key.shader_modules[0], VK_SHADER_STAGE_VERTEX_BIT);
        add(key.shader_modules[1], VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);
        add(key.shader_modules[2], VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT);
        add(key.shader_modules[3], VK_SHADER_STAGE_GEOMETRY_BIT);
        add(key.shader_modules[4], VK_SHADER_STAGE_FRAGMENT_BIT);
        const VkRenderPass pass = get_or_create_render_pass(active_pipeline_pass_);
        auto compile = [this, pass, stages, count, key](VkPipelineCreateFlags flags, GraphicsPipelineLibraries *libraries) {
            PipelineResult result;
            const auto start = std::chrono::steady_clock::now();
            result.error = create_graphics_pipeline(
                gpu_, device_, shader_lib_.pipeline_cache(), pass, key.layout, stages.data(), count, key,
                max_vertex_divisor_, supports_logic_op_, supports_depth_clamp_,
                supports_fill_non_solid_, supports_depth_clip_control_, dyn_caps_, &result.pipeline,
                supports_pipeline_feedback_ ? &result.feedback : nullptr, flags, libraries);
            result.elapsed = std::chrono::steady_clock::now() - start;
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
                std::packaged_task<PipelineResult()> job(compile_new);
                auto future = job.get_future();
                if (enqueue_pipeline_work(std::packaged_task<void()>(std::move(job)))) {
                    pending_pipelines_.emplace(key, std::move(future));
                    ++stats_.async_pipeline_jobs;
                    if (can_skip_async) return PC_NVN_SKIP_DRAW;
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

    // A cache miss can compile during texture uploads and descriptor setup.
    // Wait at the draw if needed so later passes always see its results.
    if (const char *err = ensure_render_pass(cmd)) return err;
    if (occ_needed_ && !occ_active_ && active_slot_ && active_slot_->occ_pool &&
        active_slot_->occ_next < OccQueriesPerSlot) {
        occ_cur_query_ = active_slot_->occ_next++;
        vkCmdBeginQuery(cmd, active_slot_->occ_pool, occ_cur_query_,
                        supports_occlusion_query_precise_ ? VK_QUERY_CONTROL_PRECISE_BIT : 0u);
        occ_active_ = true;
    }
    if (!skip_desc_prep) {
        if (const char *err = bind_descriptors_for_layout(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, *prog.gfx_layout, prog))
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
        const auto start = std::chrono::steady_clock::now();
        result = pending->second.get();
        stats_.async_pipeline_wait_ms += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        pending_pipelines_.erase(pending);
        if (result.error) return result.error;
        pipe = result.pipeline;
        last_graphics_pipeline_ = &*graphics_pipelines_.emplace(key, pipe).first;
        record_pipeline_creation(result.elapsed, result.feedback);
    }

    if (pipe != last_bound_pipe_) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        last_bound_pipe_ = pipe;
    }
#ifdef VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME
    if (dyn_caps_.vertex_input_dynamic && pfn_cmd_set_vertex_input_) {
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
        bool changed = !dyn_vin_valid_ || bind_cnt != dyn_vin_bind_cnt_ || attr_cnt != dyn_vin_attr_cnt_;
        if (!changed && bind_cnt &&
            std::memcmp(dyn_vin_bindings_.data(), vbinds, bind_cnt * sizeof(vbinds[0])) != 0)
            changed = true;
        if (!changed && attr_cnt &&
            std::memcmp(dyn_vin_attrs_.data(), vattrs, attr_cnt * sizeof(vattrs[0])) != 0)
            changed = true;
        if (changed) {
            pfn_cmd_set_vertex_input_(cmd, bind_cnt, bind_cnt ? vbinds : nullptr,
                                      attr_cnt, attr_cnt ? vattrs : nullptr);
            dyn_vin_bind_cnt_ = bind_cnt;
            dyn_vin_attr_cnt_ = attr_cnt;
            if (bind_cnt) std::memcpy(dyn_vin_bindings_.data(), vbinds, bind_cnt * sizeof(vbinds[0]));
            if (attr_cnt) std::memcpy(dyn_vin_attrs_.data(), vattrs, attr_cnt * sizeof(vattrs[0]));
            dyn_vin_valid_ = true;
        }
    }
#endif
    if (dyn_vp_dirty_) {
        apply_viewport_and_scissor(cmd);
        dyn_vp_dirty_ = false;
    }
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
        if (key.has_depth) {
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
                  << " dt=" << int(key.depth_stencil.dt) << " dw=" << int(key.depth_stencil.dw)
                  << " df=" << int(key.depth_stencil.df) << " st=" << int(key.depth_stencil.st)
                  << " sf=" << int(key.depth_stencil.sf_f) << "/" << int(key.depth_stencil.sf_b)
                  << " sop=" << int(key.depth_stencil.fail_f) << "," << int(key.depth_stencil.zfail_f) << "," << int(key.depth_stencil.zpass_f)
                  << " sref=" << ps->stencil_ref[0] << "/" << ps->stencil_compare_mask[0] << "/" << ps->stencil_write_mask[0]
                  << " cull=" << int(key.polygon.cull) << " ff=" << int(key.polygon.front)
                  << " po=" << int(key.polygon.offset_en) << "(" << ps->depth_bias_units << "," << ps->depth_bias_factor << "," << ps->depth_bias_clamp << ")"
                  << " bl=0x" << std::hex << key.color.blend_en
                  << " b0=(" << std::dec << key.blend[0].src_rgb << "," << key.blend[0].dst_rgb << "," << key.blend[0].eq_rgb
                  << "|" << key.blend[0].src_a << "," << key.blend[0].dst_a << "," << key.blend[0].eq_a
                  << "|adv=" << key.blend[0].adv << ")"
                  << " cm=0x" << std::hex << key.channels.mask
                  << " af=" << std::dec << int(ps->color.alpha_func) << "(" << ps->alpha_ref << ")"
                  << " a2c=" << int(key.multisample.a2c)
                  << " dm1=" << key.depth_minus_one << " dc=" << key.depth_clamp
                  << " fb=0x" << std::hex << int(active_color_feedback_mask_) << "/d" << int(active_depth_feedback_)
                  << " dro=" << int(active_depth_read_only_) << " cgen=0x" << int(active_color_general_mask_)
                  << std::dec;
        const auto pit = bound_tex_pool_ ? horizon_.texture_descriptors.find(bound_tex_pool_) : horizon_.texture_descriptors.end();
        for (const auto &b : prog.gfx_layout->bindings) {
            if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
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
            if (pit != horizon_.texture_descriptors.end()) {
                if (const auto tit = pit->second.find(tid); tit != pit->second.end()) {
                    const auto &d = tit->second.texture.state.description;
                    const auto &v = tit->second.view;
                    auto *ct = get_or_create_texture(tit->second.texture, false, nullptr);
                    const bool snapped = ct && std::ranges::find(draw_feedback_sources_, ct) != draw_feedback_sources_.end();
                    std::cerr << ":" << d.width << "x" << d.height << "x" << std::max(1u, d.depth)
                              << ",nf0x" << std::hex << d.format << std::dec
                              << ",nt" << d.target << ",vf" << int(v.set_format) << "/0x" << std::hex << v.format
                              << ",vt" << int(v.set_target) << "/" << int(v.target)
                              << ",vs" << int(v.set_swizzle)
                              << ",a0x" << tit->second.texture.address << std::dec
                              << (snapped ? ",SNAP" : "");
                } else {
                    std::cerr << ":MISS";
                }
            }
            std::cerr << "]";
        }
        std::cerr << "\n";
    }
    last_draw_vs_ = prog.vs;
    last_draw_fs_ = prog.fs;
    ++stats_.draws;
    ++part_draws_;
    ++gpu_work_epoch_;
    return nullptr;
}

VkCommandBuffer VulkanNvnEngine::cb_maybe_split(VkCommandBuffer cmd, int *out_rebind_vb_ib) {
    if (out_rebind_vb_ib) *out_rebind_vb_ib = 0;
    if (!split_submit_enabled_ || !active_slot_ || part_idx_ + 1 >= MaxSubmitParts)
        return cmd;
    // Longshot maybe_split(): flush Part 0 early at the first natural pass boundary after 64 draws
    // so the GPU starts executing immediately while the CPU records the rest of the frame, then
    // flush subsequent parts every 240 draws (or force-split giant single passes at 640 draws).
    constexpr uint32_t kPartFirstDraws = 64;
    constexpr uint32_t kPartMinDraws = 240;
    constexpr uint32_t kPartMaxDraws = 640;
    const uint32_t threshold = (part_idx_ == 0) ? kPartFirstDraws : kPartMinDraws;
    const bool at_natural_boundary = !in_render_pass_ && part_draws_ >= threshold;
    const bool at_giant_pass_cap = in_render_pass_ && part_draws_ >= kPartMaxDraws;
    if (!at_natural_boundary && !at_giant_pass_cap)
        return cmd;

    if (in_render_pass_) end_render_pass(cmd);
    vk_check_dev(vkEndCommandBuffer(cmd), "vkEndCommandBuffer (split part)");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vk_check_dev(vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit (split part)");

    ++part_idx_;
    ++acc_parts_;
    part_draws_ = 0;
    VkCommandBuffer next = active_slot_->part_cmds[part_idx_];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(next, &bi), "vkBeginCommandBuffer (split part)", &device_lost_);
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
    auto read_snap = [&](const tex_t *tag) -> CachedTexture * {
        const size_t idx = reinterpret_cast<uintptr_t>(tag);
        if (!idx || idx * 0x80 > snap_bytes) return nullptr;
        pc_aot::NvnTexture tex{};
        std::memcpy(&tex, snaps + (idx - 1) * 0x80, sizeof tex);
        return get_or_create_texture(tex, false, cmd);
    };

    auto make_rt_view = [&](CachedTexture *ct, bool has_v, const view_t &v,
                            uint32_t &out_w, uint32_t &out_h, uint32_t &out_layers, VkFormat &out_fmt) -> VkImageView {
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
        out_layers = layer_count;
        out_w = std::max(1u, ct->width >> level);
        out_h = std::max(1u, ct->height >> level);
        VkFormat view_fmt = ct->vk_format;
        bool block_attachment = false;
        const auto &base_fmt = nvk::format(ct->nvn_format);
        if (has_v && v.set_format && v.format != 0) {
            const auto &f = nvk::format(v.format);
            if (f.vk != VK_FORMAT_UNDEFINED) {
                view_fmt = f.vk;
                if (base_fmt.block_w > 1 && f.block_w == 1 && f.block_h == 1) {
                    VkFormatProperties props{};
                    vkGetPhysicalDeviceFormatProperties(gpu_, view_fmt, &props);
                    if (!ct->block_attachment || base_fmt.bytes != f.bytes ||
                        !(props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
                        return VK_NULL_HANDLE;
                    block_attachment = true;
                    out_w = (out_w + base_fmt.block_w - 1) / base_fmt.block_w;
                    out_h = (out_h + base_fmt.block_h - 1) / base_fmt.block_h;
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
        svk.aspect = (ct->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? ct->aspect : VK_IMAGE_ASPECT_COLOR_BIT;
        svk.swizzle = kIdentitySwizzle;
        svk.block_attachment = block_attachment;
        return get_or_create_subview(*ct, svk);
    };

    std::array<CachedTexture *, 8> new_color{};
    std::array<VkImageView, 8> new_color_views{};
    std::array<VkFormat, 8> new_color_formats{};
    uint32_t new_color_count = 0;
    CachedTexture *new_depth = nullptr;
    VkImageView new_depth_view = VK_NULL_HANDLE;
    VkFormat new_depth_format = VK_FORMAT_UNDEFINED;
    uint32_t new_samples = 1;
    uint32_t new_rt_layers = UINT32_MAX;
    VkExtent2D new_extent = active_rt_extent_;

    bool extent_set = false;
    for (int32_t i = 0; i < rt->n && i < 8; ++i) {
        if (auto *ct = read_snap(rt->color[i])) {
            uint32_t w = ct->width, h = ct->height, lc = 1;
            VkFormat fmt = ct->vk_format;
            const VkImageView v = make_rt_view(ct, rt->has_cview[i] != 0, rt->cview[i], w, h, lc, fmt);
            if (!v) return "Unsupported NVN color attachment view";
            new_color[new_color_count] = ct;
            new_color_views[new_color_count] = v;
            new_color_formats[new_color_count] = fmt;
            new_rt_layers = std::min(new_rt_layers, lc);
            ct->uploaded = true; // GPU render target: never overwrite with zero guest RAM on first sample.
            ct->is_linear = false;
            ++new_color_count;
            if (!extent_set) {
                new_extent = {w, h};
                new_samples = std::max(1u, ct->samples);
                extent_set = true;
            }
        }
    }
    if (rt->depth) {
        new_depth = read_snap(rt->depth);
        if (new_depth) {
            uint32_t w = new_depth->width, h = new_depth->height, lc = 1;
            VkFormat dfmt = new_depth->vk_format;
            new_depth_view = make_rt_view(new_depth, rt->has_dview != 0, rt->dview, w, h, lc, dfmt);
            if (!new_depth_view) return "Unsupported NVN depth attachment view";
            new_depth_format = dfmt;
            new_rt_layers = std::min(new_rt_layers, lc);
            new_depth->uploaded = true;
            if (!extent_set) {
                new_extent = {w, h};
                new_samples = std::max(1u, new_depth->samples);
            }
        }
    }
    if (new_rt_layers == UINT32_MAX || new_rt_layers == 0) new_rt_layers = 1u;

    // Skip ending/restarting the render pass when the game rebinds the exact same targets.
    if (in_render_pass_ &&
        new_color_count == active_color_count_ &&
        new_depth == active_depth_ &&
        new_depth_view == active_depth_view_ &&
        new_depth_format == active_depth_format_ &&
        new_samples == active_rt_samples_ &&
        new_rt_layers == active_rt_layers_ &&
        new_extent.width == active_rt_extent_.width &&
        new_extent.height == active_rt_extent_.height) {
        bool same_colors = true;
        for (uint32_t i = 0; i < new_color_count; ++i) {
            if (new_color[i] != active_color_[i] ||
                new_color_views[i] != active_color_views_[i] ||
                new_color_formats[i] != active_color_formats_[i]) {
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
    active_color_count_ = new_color_count;
    linear_color_mask_ = 0;
    for (uint32_t i = 0; i < active_color_count_; ++i)
        if (active_color_[i]->linear_pitch) linear_color_mask_ |= 1u << i;
    active_depth_ = new_depth;
    active_depth_view_ = new_depth_view;
    active_depth_format_ = new_depth_format;
    active_depth_read_only_ = false;
    active_depth_feedback_ = false;
    active_color_general_mask_ = 0;
    active_color_feedback_mask_ = 0;
    active_rt_samples_ = new_samples;
    active_rt_layers_ = new_rt_layers;
    active_rt_extent_ = new_extent;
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
    ++feedback_epoch_;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_ds(VkCommandBuffer cmd, const p_clear_ds *clear) {
    if (!active_depth_) return nullptr;
    if (active_depth_read_only_) {
        end_render_pass(cmd);
        active_depth_read_only_ = false;
    }
    if (const char *err = ensure_render_pass(cmd)) return err;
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
    if (!clear_s || smask == 0xffu) {
        VkClearAttachment att{};
        att.aspectMask = (clear_d ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (clear_s ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
        att.clearValue.depthStencil = {clear->depth, static_cast<uint32_t>(clear->stencil)};
        vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
    } else {
        draw_partial_clear(cmd, rect.rect, -1, 0, nullptr, clear_d, clear->depth,
                           true, static_cast<uint8_t>(clear->stencil & 0xffu), smask);
    }
    ++feedback_epoch_;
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
    pending_ub_data_.resize(data_off + size);
    std::memcpy(pending_ub_data_.data() + data_off, data, size);
    const size_t idx = pending_ub_updates_.size();
    pending_ub_updates_.push_back({dst_addr, size, data_off, false});
    const uint64_t p0 = dst_addr >> 12;
    const uint64_t p1 = (dst_addr + size - 1) >> 12;
    for (uint64_t p = p0; p <= p1; ++p) {
        auto &b = ub_updates_by_page_[p];
        if (b.epoch != submit_epoch_) {
            b.epoch = submit_epoch_;
            b.idxs.clear();
            dirty_ub_pages_.push_back(p);
        }
        ++b.gen;
        b.idxs.push_back(idx);
    }
    ++ub_shadow_gen_;
    ++pending_unflushed_ubs_;
    ++acc_ub_updates_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_b2b(VkCommandBuffer cmd, uint64_t src_addr, uint64_t dst_addr, uint64_t size) {
    if (!size) return nullptr;
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    pc_nvn_buffer src{}, dst{};
    resolve_guest_buffer(src_addr, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src);
    resolve_guest_buffer(dst_addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!src.buffer || !dst.buffer || size > src.available || size > dst.available) return nullptr;
    invalidate_known_counters(dst_addr, size);
    VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    pre.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    pre.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &pre, 0, nullptr, 0, nullptr);
    VkBufferCopy copy{src.offset, dst.offset, size};
    vkCmdCopyBuffer(cmd, src.buffer, dst.buffer, 1, &copy);
    VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    post.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                         VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                         0, 1, &post, 0, nullptr, 0, nullptr);
    if (!dirty_ub_pages_.empty()) {
        const uint64_t p0 = dst_addr >> 12;
        const uint64_t p1 = (dst_addr + size - 1) >> 12;
        for (uint64_t p = p0; p <= p1; ++p) {
            if (const auto it = ub_updates_by_page_.find(p);
                it != ub_updates_by_page_.end() && it->second.epoch == submit_epoch_) {
                it->second.epoch = 0;
                ++it->second.gen;
            }
        }
    }
    ub_snap_cache_.clear();
    ++ub_shadow_gen_;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_b2t(VkCommandBuffer cmd, const p_copy_b2t *cp,
                                         const void *tex_snap, const p_copy_strides *strides) {
    end_render_pass(cmd);
    pc_aot::NvnTexture tex{};
    std::memcpy(&tex, tex_snap, sizeof tex);
    auto *ct = get_or_create_texture(tex, false, cmd);
    if (!ct) return nullptr;
    pc_nvn_buffer src{};
    resolve_guest_buffer(cp->src, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src);
    if (!src.buffer) return nullptr;
    const auto &fmt = nvk::format(tex.state.description.format);
    if (!fmt.bytes) return nullptr;
    transition_image(cmd, *ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const bool is_3d = tex.state.description.target == NVN_TEXTURE_TARGET_3D;
    const uint32_t mip = (cp->has_view && cp->view.set_levels) ? std::min<uint32_t>(cp->view.base_level, ct->levels - 1) : 0u;
    const uint32_t base_layer = (cp->has_view && cp->view.set_layers) ? cp->view.min_layer : 0u;
    VkBufferImageCopy region{};
    region.bufferOffset = src.offset;
    if (strides && strides->row > 0)
        region.bufferRowLength = static_cast<uint32_t>((strides->row / fmt.bytes) * fmt.block_w);
    if (strides && strides->image > 0 && strides->row > 0)
        region.bufferImageHeight = static_cast<uint32_t>((strides->image / strides->row) * fmt.block_h);
    const uint32_t mip_depth = is_3d ? std::max(1u, ct->depth >> mip) : 1u;
    const uint32_t z_off = is_3d ? std::min<uint32_t>(base_layer + static_cast<uint32_t>(std::max(0, cp->r.zoffset)), mip_depth - 1) : 0u;
    region.imageSubresource = {ct->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT,
                               mip,
                               is_3d ? 0u : std::min<uint32_t>(base_layer + static_cast<uint32_t>(std::max(0, cp->r.zoffset)), ct->layers - 1),
                               is_3d ? 1u : std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->r.depth)), ct->layers)};
    region.imageOffset = {cp->r.xoffset, cp->r.yoffset, static_cast<int32_t>(z_off)};
    region.imageExtent = {static_cast<uint32_t>(std::max(1, cp->r.width)),
                          static_cast<uint32_t>(std::max(1, cp->r.height)),
                          is_3d ? std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->r.depth)), mip_depth - z_off) : 1u};
    vkCmdCopyBufferToImage(cmd, src.buffer, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    ct->uploaded = true;
    ++feedback_epoch_;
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
    const auto &fmt = nvk::format(tex.state.description.format);
    if (!fmt.bytes || ct->samples > 1) return "Unsupported NVN texture readback format or sample count";
    const bool is_3d = tex.state.description.target == NVN_TEXTURE_TARGET_3D;
    const uint32_t mip = (cp->has_view && cp->view.set_levels) ? std::min<uint32_t>(cp->view.base_level, ct->levels - 1) : 0u;
    const uint32_t base_layer = (cp->has_view && cp->view.set_layers) ? cp->view.min_layer : 0u;
    VkBufferImageCopy region{};
    region.bufferOffset = dst.offset;
    const uint32_t mip_depth = is_3d ? std::max(1u, ct->depth >> mip) : 1u;
    const uint32_t z_off = is_3d ? std::min<uint32_t>(base_layer + static_cast<uint32_t>(std::max(0, cp->r.zoffset)), mip_depth - 1) : 0u;
    const VkImageAspectFlags aspect = (ct->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
        ? VK_IMAGE_ASPECT_DEPTH_BIT : ct->aspect;
    region.imageSubresource = {aspect,
                               mip,
                               is_3d ? 0u : std::min<uint32_t>(base_layer + static_cast<uint32_t>(std::max(0, cp->r.zoffset)), ct->layers - 1),
                               is_3d ? 1u : std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->r.depth)), ct->layers)};
    region.imageSubresource.layerCount = std::min(region.imageSubresource.layerCount,
                                                 ct->layers - region.imageSubresource.baseArrayLayer);
    region.imageOffset = {cp->r.xoffset, cp->r.yoffset, static_cast<int32_t>(z_off)};
    region.imageExtent = {static_cast<uint32_t>(std::max(1, cp->r.width)),
                          static_cast<uint32_t>(std::max(1, cp->r.height)),
                          is_3d ? std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->r.depth)), mip_depth - z_off) : 1u};
    const VkDeviceSize texel_bytes = aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? 1u :
        (ct->vk_format == VK_FORMAT_D32_SFLOAT_S8_UINT ? 4u : fmt.bytes);
    const uint32_t rows = (region.imageExtent.height + fmt.block_h - 1) / fmt.block_h;
    const VkDeviceSize row_bytes = VkDeviceSize((region.imageExtent.width + fmt.block_w - 1) / fmt.block_w) * texel_bytes;
    const VkDeviceSize row_pitch = strides && strides->row > 0 ? VkDeviceSize(strides->row) : row_bytes;
    if (row_pitch < row_bytes || row_pitch % texel_bytes || row_pitch > UINT32_MAX ||
        dst.offset % (aspect == VK_IMAGE_ASPECT_COLOR_BIT ? texel_bytes : 4u))
        return "Invalid NVN texture readback row pitch or buffer offset";
    const VkDeviceSize min_slice_pitch = row_pitch * rows;
    const VkDeviceSize slice_pitch = strides && strides->image > 0 ? VkDeviceSize(strides->image) : min_slice_pitch;
    const uint32_t slices = is_3d ? region.imageExtent.depth : region.imageSubresource.layerCount;
    const VkDeviceSize last_slice_bytes = row_pitch * (rows - 1) + row_bytes;
    if (slices > 1 && (slice_pitch < min_slice_pitch || slice_pitch % row_pitch ||
                       slice_pitch / row_pitch > UINT32_MAX / fmt.block_h))
        return "Unsupported NVN texture readback slice pitch";
    if (last_slice_bytes > dst.available || (slices > 1 && slice_pitch > (dst.available - last_slice_bytes) / (slices - 1)))
        return "NVN texture readback exceeds the destination buffer";
    if (row_pitch != row_bytes) {
        if (row_pitch / texel_bytes > UINT32_MAX / fmt.block_w)
            return "NVN texture readback row pitch is too large";
        region.bufferRowLength = static_cast<uint32_t>(row_pitch / texel_bytes) * fmt.block_w;
    }
    if (slices > 1 && slice_pitch != min_slice_pitch) {
        if (!region.bufferRowLength)
            region.bufferRowLength = static_cast<uint32_t>(row_pitch / texel_bytes) * fmt.block_w;
        region.bufferImageHeight = static_cast<uint32_t>(slice_pitch / row_pitch) * fmt.block_h;
    }
    const VkDeviceSize span = last_slice_bytes + (slices > 1 ? slice_pitch * (slices - 1) : 0);
    transition_image(cmd, *ct, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferMemoryBarrier before{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    before.buffer = dst.buffer;
    before.offset = dst.offset;
    before.size = span;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &before, 0, nullptr);
    vkCmdCopyImageToBuffer(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.buffer, 1, &region);

    if (active_slot_ && non_imported_cpu_pools_.load(std::memory_order_acquire)) {
        VkDeviceSize offset = 0, available = 0;
        const auto *pool = find_buffer_pool(cp->src, offset, available);
        const uint64_t backing = horizon_.virtual_memory.contiguous_backing(cp->src, span);
        if (backing && pool && !pool->host_imported && !(pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) {
            // Snapshot the GPU result for host reads at fence completion. Reusing
            // pool.gpu.mapped here would let a later submission overwrite the result.
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceSize staging_offset = 0;
            uint8_t *pixels = nullptr;
            const VkDeviceSize tight_slice = row_bytes * rows;
            const VkDeviceSize alignment = aspect == VK_IMAGE_ASPECT_COLOR_BIT ? texel_bytes : 4u;
            if (!allocate_staging(*active_slot_, tight_slice * slices + alignment - 1, 16,
                                  buffer, staging_offset, pixels))
                return "Could not allocate NVN texture readback staging";
            const VkDeviceSize pad = (alignment - staging_offset % alignment) % alignment;
            region.bufferOffset = staging_offset + pad;
            region.bufferRowLength = 0;
            region.bufferImageHeight = 0;
            vkCmdCopyImageToBuffer(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
            for (uint32_t i = 0; i < slices; ++i) {
                active_slot_->linear_readbacks.push_back({pixels + pad + tight_slice * i,
                    backing + slice_pitch * i, static_cast<uint32_t>(row_pitch),
                    static_cast<uint32_t>(row_bytes), rows});
            }
        }
    }
    if (passdump_active_)
        std::cerr << "[PD] COPY_T2B src=0x" << std::hex << ct->guest_address << " dst=0x" << cp->src
                  << std::dec << " row=" << row_pitch << " slice=" << slice_pitch << " bytes=" << span << '\n';
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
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
    if (cp->flags & DM_COPY_RESOLVE) {
        VkImageResolve r{};
        r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, smip, sl_base, layer_cnt};
        r.srcOffset = {cp->sr.xoffset, cp->sr.yoffset, 0};
        r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dmip, dl_base, layer_cnt};
        r.dstOffset = {cp->dr.xoffset, cp->dr.yoffset, 0};
        r.extent = {static_cast<uint32_t>(std::max(1, std::min(cp->sr.width, cp->dr.width))),
                    static_cast<uint32_t>(std::max(1, std::min(cp->sr.height, cp->dr.height))), 1};
        vkCmdResolveImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    } else if (!mirror_y && cp->sr.width == cp->dr.width && cp->sr.height == cp->dr.height &&
               src->vk_format == dst->vk_format && src->aspect == dst->aspect) {
        VkImageCopy c{};
        c.srcSubresource = {src->aspect, smip, sl_base, layer_cnt};
        c.srcOffset = {cp->sr.xoffset, cp->sr.yoffset, sz_off};
        c.dstSubresource = {dst->aspect, dmip, dl_base, layer_cnt};
        c.dstOffset = {cp->dr.xoffset, cp->dr.yoffset, dz_off};
        c.extent = {static_cast<uint32_t>(std::max(1, cp->sr.width)),
                    static_cast<uint32_t>(std::max(1, cp->sr.height)),
                    (s3d && d3d) ? std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->sr.depth)),
                                                      std::min(smip_depth - static_cast<uint32_t>(sz_off),
                                                               dmip_depth - static_cast<uint32_t>(dz_off))) : 1u};
        vkCmdCopyImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    } else {
        const VkImageAspectFlags blit_aspect = (src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageBlit b{};
        b.srcSubresource = {blit_aspect, smip, sl_base, layer_cnt};
        b.srcOffsets[0] = {cp->sr.xoffset, cp->sr.yoffset, sz_off};
        b.srcOffsets[1] = {cp->sr.xoffset + cp->sr.width, cp->sr.yoffset + cp->sr.height,
                           s3d ? sz_off + static_cast<int32_t>(std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->sr.depth)), smip_depth - static_cast<uint32_t>(sz_off))) : 1};
        b.dstSubresource = {blit_aspect, dmip, dl_base, layer_cnt};
        const int32_t dy0 = mirror_y ? (cp->dr.yoffset + cp->dr.height) : cp->dr.yoffset;
        const int32_t dy1 = mirror_y ? cp->dr.yoffset : (cp->dr.yoffset + cp->dr.height);
        b.dstOffsets[0] = {cp->dr.xoffset, dy0, dz_off};
        b.dstOffsets[1] = {cp->dr.xoffset + cp->dr.width, dy1,
                           d3d ? dz_off + static_cast<int32_t>(std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->dr.depth)), dmip_depth - static_cast<uint32_t>(dz_off))) : 1};
        const VkFilter flt = (blit_aspect == VK_IMAGE_ASPECT_COLOR_BIT && (cp->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT))
            ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        vkCmdBlitImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, flt);
    }
    dst->uploaded = true;
    ++feedback_epoch_;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_buf(VkCommandBuffer cmd, const p_clear_buf *cb) {
    if (!cb->size) return nullptr;
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    invalidate_known_counters(cb->addr, cb->size);
    const uint64_t fill_sz = cb->size & ~uint64_t(3);
    if (fill_sz >= 8 && fill_sz <= 64 && (cb->addr % 8 == 0)) {
        const uint64_t fill64 = (uint64_t(cb->value) << 32) | uint64_t(cb->value);
        for (uint64_t off = 0; off + 8 <= fill_sz; off += 8)
            same_submit_counters_[cb->addr + off] = fill64;
    }
    if (fill_sz) {
        const uint64_t backing = horizon_.virtual_memory.contiguous_backing(cb->addr, fill_sz);
        const uint64_t phys = backing ? backing : cb->addr;
        bool is_host_imported = false;
        if (const auto next = pools_by_storage_.upper_bound(phys); next != pools_by_storage_.begin()) {
            const auto &pool = std::prev(next)->second;
            if (phys >= pool.storage_addr && phys < pool.storage_addr + pool.size)
                is_host_imported = pool.host_imported;
        }
        if (!is_host_imported) {
            if (auto w = horizon_.arena.writable(phys, fill_sz); w.size() == fill_sz) {
                for (uint64_t off = 0; off < fill_sz; off += 4)
                    std::memcpy(w.data() + off, &cb->value, 4);
            }
        }
    }
    pc_nvn_buffer dst{};
    resolve_guest_buffer(cb->addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!dst.buffer || cb->size > dst.available) return nullptr;
    vkCmdFillBuffer(cmd, dst.buffer, dst.offset, fill_sz, cb->value);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                       VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT |
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    ++ub_shadow_gen_;
    ++gpu_work_epoch_;
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_tex(VkCommandBuffer cmd, const p_clear_tex *ct_rec, const void *tex_snap) {
    end_render_pass(cmd);
    pc_aot::NvnTexture tex{};
    std::memcpy(&tex, tex_snap, sizeof tex);
    auto *ct = get_or_create_texture(tex, false, cmd);
    if (!ct || ct->aspect != VK_IMAGE_ASPECT_COLOR_BIT) return nullptr;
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
    if (passdump_active_) {
        std::cerr << "[PD] CLEAR_TEX dst=0x" << std::hex << ct->guest_address << "(f" << std::dec << int(ct->vk_format)
                  << ") lvl=" << base_lvl << "+" << lvl_cnt << " lay=" << base_lay << "+" << lay_cnt << "\n";
    }
    vkCmdClearColorImage(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &val, 1, &range);
    ct->uploaded = true;
    ++feedback_epoch_;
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
            const auto start = std::chrono::steady_clock::now();
            const auto res = pit->second.get();
            stats_.async_pipeline_wait_ms += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            pending_compute_pipelines_.erase(pit);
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
    b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[0] = {static_cast<int32_t>(dt->s.x0), static_cast<int32_t>(dt->s.y0), 0};
    b.srcOffsets[1] = {static_cast<int32_t>(dt->s.x1), static_cast<int32_t>(dt->s.y1), 1};
    b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.dstOffsets[0] = {static_cast<int32_t>(dt->d.x0), static_cast<int32_t>(dt->d.y0), 0};
    b.dstOffsets[1] = {static_cast<int32_t>(dt->d.x1), static_cast<int32_t>(dt->d.y1), 1};
    vkCmdBlitImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    dst->uploaded = true;
    ++feedback_epoch_;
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
    {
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

void VulkanNvnEngine::drain_submit_queue() {
    if (!async_submit_enabled_) return;
    std::exception_ptr err;
    {
        std::unique_lock qlock(submit_q_mutex_);
        const uint64_t target = queued_ticket_;
        submit_done_cv_.wait(qlock, [this, target] {
            return submit_worker_stop_ ||
                   (submit_queue_.empty() && queued_presents_ == 0 &&
                    submitted_ticket_.load(std::memory_order_acquire) >= target);
        });
        err = submit_error_;
    }
    if (err) std::rethrow_exception(err);
}

uint64_t VulkanNvnEngine::submit_commands(uint64_t, uint32_t origin_mode, std::span<const uint8_t> stream) {
    if (async_submit_enabled_) {
        std::exception_ptr err;
        uint64_t ticket = 0;
        {
            std::unique_lock qlock(submit_q_mutex_);
            submit_done_cv_.wait(qlock, [this] {
                return submit_worker_stop_ || submit_queue_.size() < FramesInFlight - 1;
            });
            err = submit_error_;
            if (!submit_worker_stop_) {
                std::vector<uint8_t> buf;
                if (!submit_buf_pool_.empty()) {
                    buf = std::move(submit_buf_pool_.back());
                    submit_buf_pool_.pop_back();
                }
                buf.assign(stream.begin(), stream.end());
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
    (void)lock;
    auto &slot = frames_[current_frame_];
    vk_check_dev(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait frame slot fence");
    {
        std::unique_lock flock(fence_mutex_);
        if (slot.fence_waiters > 0)
            fence_waiter_cv_.wait(flock, [&] { return slot.fence_waiters == 0; });
        complete_through_fence_locked(slot.fence_ticket, true);
        slot.fence_ticket = 0;
    }
    if (slot.ts_written && slot.ts_pool && timestamp_period_ns_ > 0.0f) {
        uint64_t ts[2]{};
        if (vkGetQueryPoolResults(device_, slot.ts_pool, 0, 2, sizeof ts, ts, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] >= ts[0]) {
            const double gms = double(ts[1] - ts[0]) * double(timestamp_period_ns_) * 1e-6;
            acc_gpu_ms_ += gms;
            last_submit_gpu_ms_ = gms;
        }
        slot.ts_written = false;
    }
    poll_completed_fences();
    flush_deferred_buffers(completed_ticket_atomic_.load(std::memory_order_acquire));
    vk_check(vkResetFences(device_, 1, &slot.fence), "reset frame slot fence", &device_lost_);
    vk_check(vkResetCommandPool(device_, slot.cmd_pool, 0), "reset frame command pool", &device_lost_);
    vk_check(vkResetDescriptorPool(device_, slot.desc_pool, 0), "reset frame descriptor pool", &device_lost_);
    for (VkDescriptorPool p : slot.overflow_desc_pools) vkDestroyDescriptorPool(device_, p, nullptr);
    slot.overflow_desc_pools.clear();
    for (auto &[l, vec] : slot.free_desc_sets) vec.clear();
    if (++slot.desc_cache_gen == 0) {
        for (auto &e : slot.desc_cache) e.gen = 0;
        slot.desc_cache_gen = 1;
    }
    slot.desc_cache_count = 0;
    slot.support_buf = VK_NULL_HANDLE;
    slot.support_off = 0;
    slot.cached_c0 = {};
    slot.cached_c2 = {};
    slot.cached_cbsize = {};
    slot.staging_cursor = 0;
    pending_ub_updates_.clear();
    pending_ub_data_.clear();
    dirty_ub_pages_.clear();
    if (ub_updates_by_page_.size() > 2048) ub_updates_by_page_.clear();
    if (ub_snap_cache_.size() > 2048) ub_snap_cache_.clear();
    pending_unflushed_ubs_ = 0;
    for (auto &ob : slot.overflow_staging) destroy_buffer(ob);
    slot.overflow_staging.clear();
    slot.overflow_staging_cursor = 0;
    ++submit_epoch_;
    drain_pending_flushes_locked();

    active_slot_ = &slot;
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
        vkCmdResetQueryPool(slot.cmd, slot.ts_pool, 0, 2);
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
            bool changed = false;
            for (uint32_t i = 0; i < count; ++i) {
                const int32_t slot_i = idx + static_cast<int32_t>(i);
                if (slot_i < 0 || slot_i >= 16) continue;
                NVNbufferRange range{};
                std::memcpy(&range, src.data() + size_t(i) * sizeof range, sizeof range);
                auto &slot = e.bound_ubos_[real_st][slot_i];
                if (slot.addr != range.address || slot.size != range.size) {
                    slot = {range.address, range.size};
                    changed = true;
                }
            }
            if (changed) ++e.ubo_gen_[real_st];
            return nullptr;
        }
        if (st >= 0 && st < 6 && idx >= 0 && idx < 16) {
            auto &slot = e.bound_ubos_[st][idx];
            if (slot.addr != a || slot.size != sz) {
                slot = {a, sz};
                ++e.ubo_gen_[st];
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
        return static_cast<VulkanNvnEngine *>(c)->cb_maybe_split(cmd, rebind);
    };

    const auto t_rec0 = std::chrono::steady_clock::now();
    const uint64_t passes_before = acc_passes_;
    const uint64_t ubs_before = acc_ub_updates_;
    const char *replay_err = pc_nvn_replay(active_cmd_, stream.data(), stream.size(), active_rt_extent_, &rs);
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
        vkCmdWriteTimestamp(final_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slot.ts_pool, 1);
        slot.ts_written = true;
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
    vk_check_dev(vkQueueSubmit(queue_, 1, &si, slot.fence), "vkQueueSubmit");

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
            for (uint32_t y = 0; y < copy.rows; ++y)
                std::memcpy(guest.data() + size_t(y) * copy.pitch,
                            copy.pixels + size_t(y) * copy.row_bytes, copy.row_bytes);
        }
        readbacks.clear();
        if (!slot.occ_reports.empty()) {
            std::vector<uint64_t> qres;
            if (slot.occ_pool && slot.occ_next > 0) {
                qres.assign(slot.occ_next, 0ull);
                vkGetQueryPoolResults(device_, slot.occ_pool, 0, slot.occ_next,
                                      qres.size() * sizeof(uint64_t), qres.data(), sizeof(uint64_t),
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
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
    vk_check_dev(vkQueueWaitIdle(queue_), "vkQueueWaitIdle");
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
            submit_done_cv_.wait(qlock, ready);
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
        res = vkWaitForFences(device_, 1, &fence, VK_TRUE, timeout_ns);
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
            int32_t dx0 = 0, dy0 = 0;
            int32_t dx1 = static_cast<int32_t>(swapchain_extent_.width);
            int32_t dy1 = static_cast<int32_t>(swapchain_extent_.height);
            if (config_.aspect_mode == 0 && src_w > 0 && src_h > 0 && dx1 > 0 && dy1 > 0) {
                const double src_ar = double(src_w) / double(src_h);
                const double dst_ar = double(dx1) / double(dy1);
                if (dst_ar > src_ar * 1.005) {
                    const int32_t fit_w = std::clamp(static_cast<int32_t>(std::lround(double(dy1) * src_ar)), 1, dx1);
                    dx0 = (dx1 - fit_w) / 2;
                    dx1 = dx0 + fit_w;
                } else if (dst_ar < src_ar * 0.995) {
                    const int32_t fit_h = std::clamp(static_cast<int32_t>(std::lround(double(dx1) / src_ar)), 1, dy1);
                    dy0 = (dy1 - fit_h) / 2;
                    dy1 = dy0 + fit_h;
                }
                if (dx0 > 0 || dy0 > 0 || dx1 < static_cast<int32_t>(swapchain_extent_.width) ||
                    dy1 < static_cast<int32_t>(swapchain_extent_.height)) {
                    VkClearColorValue black{};
                    VkImageSubresourceRange clr_rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    vkCmdClearColorImage(slot.cmd, swapchain_images_[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         &black, 1, &clr_rng);
                }
            }
            blit.dstOffsets[0] = {dx0, dy0, 0};
            blit.dstOffsets[1] = {dx1, dy1, 1};
            vkCmdBlitImage(slot.cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           swapchain_images_[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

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
            vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "submit present");

            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &present_sems_[img_idx];
            pi.swapchainCount = 1;
            pi.pSwapchains = &swapchain_;
            pi.pImageIndices = &img_idx;
            const VkResult pr = vkQueuePresentKHR(queue_, &pi);
            if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR)
                recreate_swapchain(swapchain_extent_.width, swapchain_extent_.height);
            current_frame_ = (current_frame_ + 1) % FramesInFlight;
        } else if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain(fb_w, fb_h);
        } else if (acq != VK_TIMEOUT && acq != VK_NOT_READY) {
            vk_check(acq, "acquire swapchain image", &device_lost_);
        }
    }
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
    }
    poll_pending_pipelines();
    const auto now = std::chrono::steady_clock::now();
    const uint64_t pipeline_misses = pipeline_cache_changes_;
    if (!config_.pipeline_cache_path.empty() && !device_lost_ && now >= next_cache_save_ &&
        pipeline_misses > saved_pipeline_misses_) {
        if (enqueue_pipeline_work(std::packaged_task<void()>([this, pipeline_misses] {
                if (shader_lib_.save_pipeline_cache(false)) saved_pipeline_misses_ = pipeline_misses;
            }))) {
            next_cache_save_ = now + std::chrono::seconds(5);
        }
    }
    ++stats_.presents;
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
        last_log_desc_hits_ = stats_.descriptor_cache_hits;
        last_log_desc_writes_ = stats_.descriptor_sets_written;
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
                  << ", frame_ms=" << stats_.last_frame_ms
                  << ", max_frame_ms=" << max_frame_ms_
                  << ", gpu_ms=" << avg_gpu
                  << ", rec_ms=" << avg_rec
                  << ", ub_ms=" << avg_ub_ms
                  << ", pres_ms=" << avg_pres
                  << ", wait_ms=" << avg_wait
                  << ", desc=" << d_hits << '/' << d_wr
                  << ", parts=" << avg_parts
                  << ", mir=" << (mirror_bytes_used_ >> 20) << "MB(" << mirror_pool_count_ << '/' << mirror_demoted_count_ << ')'
                  << ", bskip=" << acc_barriers_skipped_
                  << ", passes=" << avg_pass
                  << ", depth_feedback=" << diag_depth_ro_hits_
                  << ", color_feedback=" << diag_color_fb_hits_
                  << ", feedback_copies=" << stats_.feedback_copies
                  << ", ubs=" << avg_ub
                  << ", occ=" << acc_occ_reports_
                  << ")\n";
        log_memory_budget("present");
        acc_gpu_ms_ = 0.0;
        max_frame_ms_ = 0.0;
        acc_rec_ms_ = 0.0;
        acc_ub_ms_ = 0.0;
        acc_pres_ms_ = 0.0;
        acc_submits_ = 0;
        acc_parts_ = 0;
        acc_passes_ = 0;
        acc_barriers_skipped_ = 0;
        acc_ub_updates_ = 0;
        acc_occ_reports_ = 0;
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
                glfwPollEvents();
                const bool f11_down = glfwGetKey(glfw_window_, GLFW_KEY_F11) == GLFW_PRESS;
                const bool alt_down = glfwGetKey(glfw_window_, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                                      glfwGetKey(glfw_window_, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS;
                const bool enter_down = glfwGetKey(glfw_window_, GLFW_KEY_ENTER) == GLFW_PRESS ||
                                        glfwGetKey(glfw_window_, GLFW_KEY_KP_ENTER) == GLFW_PRESS;
                const bool fs_key = f11_down || (alt_down && enter_down);
                if (fs_key && !fullscreen_key_was_down_) toggle_fullscreen();
                fullscreen_key_was_down_ = fs_key;
            }
            const bool f3_down = glfwGetKey(glfw_window_, GLFW_KEY_F3) == GLFW_PRESS;
            if (f3_down && !f3_was_down_)
                perf_overlay_enabled_.store(!perf_overlay_enabled_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            f3_was_down_ = f3_down;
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
            submit_done_cv_.wait(qlock, [this] {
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
                std::this_thread::sleep_until(sleep_target);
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
            const bool saved = stats_.pipelines_compiled && vkQueueWaitIdle(queue_) == VK_SUCCESS &&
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
        if (f3_down_sync && !f3_was_down_)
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
            int32_t dx0 = 0, dy0 = 0;
            int32_t dx1 = static_cast<int32_t>(swapchain_extent_.width);
            int32_t dy1 = static_cast<int32_t>(swapchain_extent_.height);
            if (config_.aspect_mode == 0 && src_w > 0 && src_h > 0 && dx1 > 0 && dy1 > 0) {
                const double src_ar = double(src_w) / double(src_h);
                const double dst_ar = double(dx1) / double(dy1);
                if (dst_ar > src_ar * 1.005) {
                    const int32_t fit_w = std::clamp(static_cast<int32_t>(std::lround(double(dy1) * src_ar)), 1, dx1);
                    dx0 = (dx1 - fit_w) / 2;
                    dx1 = dx0 + fit_w;
                } else if (dst_ar < src_ar * 0.995) {
                    const int32_t fit_h = std::clamp(static_cast<int32_t>(std::lround(double(dx1) / src_ar)), 1, dy1);
                    dy0 = (dy1 - fit_h) / 2;
                    dy1 = dy0 + fit_h;
                }
                if (dx0 > 0 || dy0 > 0 || dx1 < static_cast<int32_t>(swapchain_extent_.width) ||
                    dy1 < static_cast<int32_t>(swapchain_extent_.height)) {
                    VkClearColorValue black{};
                    VkImageSubresourceRange clr_rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    vkCmdClearColorImage(slot.cmd, swapchain_images_[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         &black, 1, &clr_rng);
                }
            }
            blit.dstOffsets[0] = {dx0, dy0, 0};
            blit.dstOffsets[1] = {dx1, dy1, 1};
            vkCmdBlitImage(slot.cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           swapchain_images_[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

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
            vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "submit present");

            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &present_sems_[img_idx];
            pi.swapchainCount = 1;
            pi.pSwapchains = &swapchain_;
            pi.pImageIndices = &img_idx;
            const VkResult pr = vkQueuePresentKHR(queue_, &pi);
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
        vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "submit readback");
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
    last_present_ = now;
    poll_pending_pipelines();
    const uint64_t pipeline_misses = pipeline_cache_changes_;
    if (!config_.pipeline_cache_path.empty() && !device_lost_ && now >= next_cache_save_ &&
        pipeline_misses > saved_pipeline_misses_) {
        if (enqueue_pipeline_work(std::packaged_task<void()>([this, pipeline_misses] {
                if (shader_lib_.save_pipeline_cache(false)) saved_pipeline_misses_ = pipeline_misses;
            }))) {
            next_cache_save_ = now + std::chrono::seconds(5);
        }
    }
    ++stats_.presents;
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
        vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "submit dump");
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
                  << ", frame_ms=" << stats_.last_frame_ms
                  << ", max_frame_ms=" << max_frame_ms_
                  << ", gpu_ms=" << avg_gpu
                  << ", rec_ms=" << avg_rec
                  << ", passes=" << avg_pass
                  << ", depth_feedback=" << diag_depth_ro_hits_
                  << ", color_feedback=" << diag_color_fb_hits_
                  << ", feedback_copies=" << stats_.feedback_copies
                  << ", ubs=" << avg_ub
                  << ", occ=" << acc_occ_reports_
                  << ")\n";
        log_memory_budget("present");
        acc_gpu_ms_ = 0.0;
        max_frame_ms_ = 0.0;
        acc_rec_ms_ = 0.0;
        acc_submits_ = 0;
        acc_passes_ = 0;
        acc_ub_updates_ = 0;
        acc_occ_reports_ = 0;
    }
    if (stop_frame_ && stats_.presents >= stop_frame_) {
        std::cerr << "[PC Vulkan] stopping at present #" << stats_.presents << "\n";
        std::cerr.flush();
        std::_Exit(0);
    }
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
        const auto now = std::chrono::steady_clock::now();
        if (!has_cached_input_ || (now - last_input_poll_) >= std::chrono::milliseconds(2)) {
            const bool alt_held = glfwGetKey(glfw_window_, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                                  glfwGetKey(glfw_window_, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS;
            if (std::this_thread::get_id() == window_thread_id_) {
                glfwPollEvents();
                const bool f11_down = glfwGetKey(glfw_window_, GLFW_KEY_F11) == GLFW_PRESS;
                const bool enter_down = glfwGetKey(glfw_window_, GLFW_KEY_ENTER) == GLFW_PRESS ||
                                        glfwGetKey(glfw_window_, GLFW_KEY_KP_ENTER) == GLFW_PRESS;
                const bool fs_key = f11_down || (alt_held && enter_down);
                if (fs_key && !fullscreen_key_was_down_) toggle_fullscreen();
                fullscreen_key_was_down_ = fs_key;
            }
            if (alt_held && glfwGetKey(glfw_window_, GLFW_KEY_F4) == GLFW_PRESS) {
                glfwSetWindowShouldClose(glfw_window_, GLFW_TRUE);
            }
            should_close = glfwWindowShouldClose(glfw_window_) != 0;
            uint64_t b = 0;
            auto key = [&](int k) { return glfwGetKey(glfw_window_, k) == GLFW_PRESS; };
            // Switch Pro Controller bit layout (nn::hid::NpadButton)
            if (key(GLFW_KEY_SPACE) || key(GLFW_KEY_K)) b |= (1ull << 0);        // A
            if (key(GLFW_KEY_LEFT_SHIFT) || key(GLFW_KEY_L)) b |= (1ull << 1);   // B
            if (key(GLFW_KEY_J)) b |= (1ull << 2);                               // X
            if (key(GLFW_KEY_I)) b |= (1ull << 3);                               // Y
            if (key(GLFW_KEY_Q)) b |= (1ull << 6);                               // L
            if (key(GLFW_KEY_E)) b |= (1ull << 7);                               // R
            if (key(GLFW_KEY_1)) b |= (1ull << 8);                               // ZL
            if (key(GLFW_KEY_3)) b |= (1ull << 9);                               // ZR
            if (key(GLFW_KEY_ENTER) && !alt_held) b |= (1ull << 10);             // Plus
            if (key(GLFW_KEY_TAB)) b |= (1ull << 11);                            // Minus
            if (key(GLFW_KEY_LEFT)) b |= (1ull << 12);                           // D-Left
            if (key(GLFW_KEY_UP)) b |= (1ull << 13);                             // D-Up
            if (key(GLFW_KEY_RIGHT)) b |= (1ull << 14);                          // D-Right
            if (key(GLFW_KEY_DOWN)) b |= (1ull << 15);                           // D-Down

            int32_t lx = (key(GLFW_KEY_D) ? 32767 : 0) - (key(GLFW_KEY_A) ? 32767 : 0);
            int32_t ly = (key(GLFW_KEY_W) ? 32767 : 0) - (key(GLFW_KEY_S) ? 32767 : 0);
            int32_t rx = 0, ry = 0;

            GLFWgamepadstate pad{};
            if (glfwJoystickIsGamepad(GLFW_JOYSTICK_1) && glfwGetGamepadState(GLFW_JOYSTICK_1, &pad)) {
                auto axis = [](float v) -> int32_t {
                    if (std::fabs(v) < 0.08f) return 0;
                    return static_cast<int32_t>(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
                };
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_B]) b |= (1ull << 0);        // A (Switch East)
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_A]) b |= (1ull << 1);        // B (Switch South)
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_Y]) b |= (1ull << 2);        // X (Switch North)
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_X]) b |= (1ull << 3);        // Y (Switch West)
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_LEFT_THUMB]) b |= (1ull << 4);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_RIGHT_THUMB]) b |= (1ull << 5);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_LEFT_BUMPER]) b |= (1ull << 6);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER]) b |= (1ull << 7);
                if (pad.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] > 0.25f) b |= (1ull << 8);
                if (pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] > 0.25f) b |= (1ull << 9);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_START]) b |= (1ull << 10);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_BACK]) b |= (1ull << 11);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_LEFT]) b |= (1ull << 12);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_UP]) b |= (1ull << 13);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_RIGHT]) b |= (1ull << 14);
                if (pad.buttons[GLFW_GAMEPAD_BUTTON_DPAD_DOWN]) b |= (1ull << 15);
                if (!lx) lx = axis(pad.axes[GLFW_GAMEPAD_AXIS_LEFT_X]);
                if (!ly) ly = axis(-pad.axes[GLFW_GAMEPAD_AXIS_LEFT_Y]);
                rx = axis(pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_X]);
                ry = axis(-pad.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y]);
            }
            cached_input_ = {b, lx, ly, rx, ry};
            has_cached_input_ = true;
            last_input_poll_ = now;
        }
        cur = cached_input_;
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
#ifdef INKYPAINT_PC_MAC_WINDOW
    uint32_t w = 1280, h = 720;
    if (mac_window_) mac_window_->framebuffer_size(w, h);
    recreate_swapchain(std::max(1u, w), std::max(1u, h));
#else
    int w = 0, h = 0;
    glfwGetFramebufferSize(glfw_window_, &w, &h);
    recreate_swapchain(static_cast<uint32_t>(std::max(1, w)), static_cast<uint32_t>(std::max(1, h)));
#endif
}

void VulkanNvnEngine::recreate_swapchain(uint32_t w, uint32_t h) {
    vkDeviceWaitIdle(device_);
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
    if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end())
        mode = VK_PRESENT_MODE_MAILBOX_KHR;
    static bool logged_pm = false;
    if (!logged_pm) {
        logged_pm = true;
        std::cerr << "[PC Vulkan] swapchain " << swapchain_extent_.width << "x" << swapchain_extent_.height
                  << " presentMode=" << int(mode) << " (0=IMMEDIATE,1=MAILBOX,2=FIFO)\n";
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
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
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
    for (auto handle : present_sems_)
        if (handle) vkDestroySemaphore(device_, handle, nullptr);
    present_sems_.clear();
    if (swapchain_ && device_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    swapchain_images_.clear();
}
#endif

} // namespace nvk
