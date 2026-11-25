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
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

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

uint64_t fnv1a(const void *data, size_t size, uint64_t seed = 14695981039346656037ull) {
    const auto *b = static_cast<const uint8_t *>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < size; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

constexpr uint16_t kIdentitySwizzle = 2u | (3u << 3) | (4u << 6) | (5u << 9);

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
    init_vulkan();
}

VulkanNvnEngine::~VulkanNvnEngine() { destroy_vulkan(); }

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
        glfwInitVulkanLoader(vkGetInstanceProcAddr);
        if (!glfwInit()) throw std::runtime_error("Could not initialize GLFW");
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfw_window_ = glfwCreateWindow(static_cast<int>(config_.window_width),
                                        static_cast<int>(config_.window_height),
                                        config_.window_title.c_str(), nullptr, nullptr);
        if (!glfw_window_) {
            glfwTerminate();
            throw std::runtime_error("Could not create GLFW Vulkan window");
        }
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
            max_anisotropy_ = props.limits.maxSamplerAnisotropy;
            timestamp_period_ns_ = props.limits.timestampPeriod;
            max_vertex_bindings_ = std::min<uint32_t>(props.limits.maxVertexInputBindings, 16);
            enabled_dev_exts.clear();
#ifdef INKYPAINT_PC_WINDOW
            if (surface_) enabled_dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
#endif
            if (has_ext("VK_KHR_portability_subset")) enabled_dev_exts.push_back("VK_KHR_portability_subset");
            if (has_ext(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME))
                enabled_dev_exts.push_back(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
#ifdef VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME
            supports_depth_clip_control_ = false;
            if (has_ext(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME)) {
                enabled_dev_exts.push_back(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
                supports_depth_clip_control_ = true;
            }
#endif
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

    VkPhysicalDeviceFeatures avail_feats{};
    vkGetPhysicalDeviceFeatures(gpu_, &avail_feats);
    VkPhysicalDeviceFeatures req_feats{};
    if (avail_feats.logicOp) { req_feats.logicOp = VK_TRUE; supports_logic_op_ = true; }
    if (avail_feats.depthClamp) { req_feats.depthClamp = VK_TRUE; supports_depth_clamp_ = true; }
    if (avail_feats.fillModeNonSolid) { req_feats.fillModeNonSolid = VK_TRUE; supports_fill_non_solid_ = true; }
    if (avail_feats.samplerAnisotropy) { req_feats.samplerAnisotropy = VK_TRUE; supports_anisotropy_ = true; }
    if (avail_feats.textureCompressionASTC_LDR) { req_feats.textureCompressionASTC_LDR = VK_TRUE; supports_astc_ldr_ = true; }
    if (avail_feats.independentBlend) req_feats.independentBlend = VK_TRUE;
    if (avail_feats.drawIndirectFirstInstance) req_feats.drawIndirectFirstInstance = VK_TRUE;
    if (avail_feats.wideLines) req_feats.wideLines = VK_TRUE;
    if (avail_feats.geometryShader) req_feats.geometryShader = VK_TRUE;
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
    if (avail_feats.depthBiasClamp) req_feats.depthBiasClamp = VK_TRUE;
    if (avail_feats.depthBounds) req_feats.depthBounds = VK_TRUE;
    if (avail_feats.shaderInt64) req_feats.shaderInt64 = VK_TRUE;
    if (avail_feats.shaderInt16) req_feats.shaderInt16 = VK_TRUE;
    if (avail_feats.occlusionQueryPrecise) req_feats.occlusionQueryPrecise = VK_TRUE;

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
#ifdef VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME
    VkPhysicalDeviceDepthClipControlFeaturesEXT dcc_feat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    if (supports_depth_clip_control_) {
        dcc_feat.depthClipControl = VK_TRUE;
        dci.pNext = &dcc_feat;
    }
#endif
    vk_check(vkCreateDevice(gpu_, &dci, nullptr, &device_), "vkCreateDevice");
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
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
                     supports_push_descriptor_, max_push_descriptors_);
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
        const float vp_sz[4] = {1280.0f, 720.0f, 0.0f, 0.0f};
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
        ca.commandBufferCount = 1;
        vk_check(vkAllocateCommandBuffers(device_, &ca, &slot.cmd), "allocate frame command buffer");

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
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    }

    // Transition dummy texture once into GENERAL so both sampled & storage descriptors are valid.
    {
        auto &slot = frames_[0];
        vk_check(vkResetFences(device_, 1, &slot.fence), "reset init fence");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "begin dummy init");
        transition_image(slot.cmd, dummy_texture_, VK_IMAGE_LAYOUT_GENERAL);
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

void VulkanNvnEngine::destroy_vulkan() {
    if (device_) {
        vkDeviceWaitIdle(device_);
#ifdef INKYPAINT_PC_WINDOW
        destroy_swapchain();
        if (acquire_sem_) vkDestroySemaphore(device_, acquire_sem_, nullptr);
        if (present_sem_) vkDestroySemaphore(device_, present_sem_, nullptr);
#endif
        destroy_buffer(readback_);
        for (auto &[k, fb] : framebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
        for (auto &[k, rp] : render_passes_) vkDestroyRenderPass(device_, rp, nullptr);
        for (auto &[k, p] : graphics_pipelines_) vkDestroyPipeline(device_, p, nullptr);
        for (auto &[k, prog] : programs_) {
            if (prog.compute_pipeline) vkDestroyPipeline(device_, prog.compute_pipeline, nullptr);
        }
        for (auto &[k, tex] : textures_) {
            for (auto &[vk, sv] : tex.sub_views) vkDestroyImageView(device_, sv, nullptr);
            tex.sub_views.clear();
            if (tex.view) vkDestroyImageView(device_, tex.view, nullptr);
            if (tex.image) vkDestroyImage(device_, tex.image, nullptr);
            if (tex.memory) vkFreeMemory(device_, tex.memory, nullptr);
        }
        mru_pool_ = nullptr;
        for (auto &[addr, pool] : pools_by_storage_) destroy_buffer(pool.gpu);
        for (auto &slot : frames_) {
            destroy_buffer(slot.staging);
            for (auto &ob : slot.overflow_staging) destroy_buffer(ob);
            slot.overflow_staging.clear();
            for (VkDescriptorPool p : slot.overflow_desc_pools) vkDestroyDescriptorPool(device_, p, nullptr);
            slot.overflow_desc_pools.clear();
            if (slot.desc_pool) vkDestroyDescriptorPool(device_, slot.desc_pool, nullptr);
            if (slot.occ_pool) vkDestroyQueryPool(device_, slot.occ_pool, nullptr);
            if (slot.ts_pool) vkDestroyQueryPool(device_, slot.ts_pool, nullptr);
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
        shader_lib_.destroy(device_lost_);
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
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

uint32_t VulkanNvnEngine::find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(gpu_, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    throw std::runtime_error("No compatible Vulkan memory type");
}

VulkanNvnEngine::BufferAlloc VulkanNvnEngine::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                                            VkMemoryPropertyFlags props, bool map_persistently) {
    BufferAlloc out{};
    out.size = std::max<VkDeviceSize>(size, 64);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = out.size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vk_check(vkCreateBuffer(device_, &bi, nullptr, &out.buffer), "vkCreateBuffer", &device_lost_);
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, out.buffer, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, props);
    vk_check(vkAllocateMemory(device_, &ai, nullptr, &out.memory), "vkAllocateMemory", &device_lost_);
    vk_check(vkBindBufferMemory(device_, out.buffer, out.memory, 0), "vkBindBufferMemory", &device_lost_);
    if (map_persistently)
        vk_check(vkMapMemory(device_, out.memory, 0, out.size, 0, &out.mapped), "vkMapMemory", &device_lost_);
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
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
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

void VulkanNvnEngine::on_memory_pool_init(uint64_t pool_guest_addr, uint64_t storage_addr,
                                          uint64_t size, uint32_t flags) {
    if (!storage_addr || !size || (flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) return;
    std::lock_guard lock(mutex_);
    if (const auto old = pool_guest_to_storage_.find(pool_guest_addr); old != pool_guest_to_storage_.end()) {
        if (const auto it = pools_by_storage_.find(old->second); it != pools_by_storage_.end()) {
            vkDeviceWaitIdle(device_);
            destroy_buffer(it->second.gpu);
            if (mru_pool_ == &it->second) mru_pool_ = nullptr;
            pools_by_storage_.erase(it);
        }
        pool_guest_to_storage_.erase(old);
    }

    const VkBufferUsageFlags usage =
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    PoolEntry entry{};
    entry.pool_guest_addr = pool_guest_addr;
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
                        if (mem_idx == UINT32_MAX) {
                            for (uint32_t i = 0; i < mprops.memoryTypeCount; ++i) {
                                if (valid_bits & (1u << i)) { mem_idx = i; break; }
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
    std::lock_guard lock(mutex_);
    const auto map_it = pool_guest_to_storage_.find(pool_guest_addr);
    if (map_it == pool_guest_to_storage_.end()) return;
    if (const auto it = pools_by_storage_.find(map_it->second); it != pools_by_storage_.end()) {
        vkDeviceWaitIdle(device_);
        destroy_buffer(it->second.gpu);
        if (mru_pool_ == &it->second) mru_pool_ = nullptr;
        pools_by_storage_.erase(it);
    }
    pool_guest_to_storage_.erase(map_it);
}

void VulkanNvnEngine::on_memory_pool_flush(uint64_t storage_addr, uint64_t size) {
    if (!size) return;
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
    std::lock_guard lock(mutex_);
    for (auto &[k, ct] : textures_) {
        if (k.address == texture_address) ct.uploaded = false;
    }
}

void VulkanNvnEngine::on_texture_read_texels(const pc_aot::NvnTexture &texture) {
    if (!texture.address) return;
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
        VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpi.stage.module = bp.cs->module;
        cpi.stage.pName = "main";
        cpi.layout = bp.cs_layout->pipeline_layout;
        if (vkCreateComputePipelines(device_, shader_lib_.pipeline_cache(), 1, &cpi, nullptr, &bp.compute_pipeline) == VK_SUCCESS)
            ++stats_.pipelines_compiled;
    }
    programs_.insert_or_assign(program.serial, bp);
}

void VulkanNvnEngine::on_program_finalize(uint64_t serial) {
    std::lock_guard lock(mutex_);
    if (const auto it = programs_.find(serial); it != programs_.end()) {
        if (it->second.compute_pipeline) {
            vkDeviceWaitIdle(device_);
            vkDestroyPipeline(device_, it->second.compute_pipeline, nullptr);
        }
        programs_.erase(it);
    }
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
    if (!ub_updates_by_page_.empty()) {
        const uint64_t pg0 = addr >> 12;
        if (const auto it = ub_updates_by_page_.find(pg0); it != ub_updates_by_page_.end()) {
            const auto &idxs = it->second;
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

bool VulkanNvnEngine::has_pending_ub_for_range(uint64_t addr, uint64_t size) const {
    if (ub_updates_by_page_.empty() || !addr || !size) return false;
    const uint64_t p0 = addr >> 12;
    const uint64_t p1 = (addr + size - 1) >> 12;
    for (uint64_t p = p0; p <= p1; ++p) {
        if (const auto it = ub_updates_by_page_.find(p); it != ub_updates_by_page_.end()) {
            for (size_t idx : it->second) {
                const auto &u = pending_ub_updates_[idx];
                if (u.addr < addr + size && u.addr + u.size > addr) return true;
            }
        }
    }
    return false;
}

void VulkanNvnEngine::flush_pending_ub_updates(VkCommandBuffer cmd) {
    if (!pending_unflushed_ubs_ || !cmd) return;
    end_render_pass(cmd);
    bool wrote_any = false;
    for (auto &u : pending_ub_updates_) {
        if (u.flushed || !u.size) continue;
        u.flushed = true;
        pc_nvn_buffer dst{};
        resolve_guest_buffer(u.addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
        if (!dst.buffer || u.size > dst.available) continue;
        const uint8_t *src_ptr = pending_ub_data_.data() + u.data_off;
        if (u.size <= 65536 && (dst.offset % 4 == 0) && (u.size % 4 == 0)) {
            vkCmdUpdateBuffer(cmd, dst.buffer, dst.offset, u.size, src_ptr);
            wrote_any = true;
        } else if (active_slot_) {
            VkBuffer stg_buf = VK_NULL_HANDLE;
            VkDeviceSize stg_off = 0;
            uint8_t *stg_ptr = nullptr;
            if (allocate_staging(*active_slot_, u.size, 16, stg_buf, stg_off, stg_ptr)) {
                std::memcpy(stg_ptr, src_ptr, u.size);
                VkBufferCopy copy{stg_off, dst.offset, u.size};
                vkCmdCopyBuffer(cmd, stg_buf, dst.buffer, 1, &copy);
                wrote_any = true;
            }
        }
    }
    pending_unflushed_ubs_ = 0;
    if (wrote_any) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                           VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                           VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    }
}

void VulkanNvnEngine::resolve_guest_buffer(uint64_t addr, VkBufferUsageFlags, pc_nvn_buffer *out) {
    *out = {};
    if (!addr) return;
    // Fast path: check 1-entry MRU cache (host-imported or materialized device-local pool).
    if (mru_pool_ && (mru_pool_->host_imported || mru_pool_->device_local) && mru_pool_->gpu.buffer &&
        addr >= mru_pool_->storage_addr && addr < mru_pool_->storage_addr + mru_pool_->size) {
        const uint64_t off = addr - mru_pool_->storage_addr;
        out->buffer = mru_pool_->gpu.buffer;
        out->offset = off;
        out->available = mru_pool_->size - off;
        return;
    }
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, 1);
    const uint64_t phys = backing ? backing : addr;
    const auto next = pools_by_storage_.upper_bound(phys);
    if (next == pools_by_storage_.begin()) return;
    auto &pool = std::prev(next)->second;
    if (phys < pool.storage_addr || phys >= pool.storage_addr + pool.size) return;
    if (pool.device_local && !pool.gpu.buffer) materialize_device_local_pool(pool);
    if ((pool.host_imported || pool.device_local) && pool.gpu.buffer && !backing) mru_pool_ = &pool;
    const uint64_t off = phys - pool.storage_addr;
    const uint64_t avail = pool.size - off;
    // Zero-copy host-imported and device-local pools need no per-submit full copy; fallback pools sync once per submit.
    if (!pool.host_imported && !pool.device_local && !(pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) &&
        !pool.uses_explicit_flush && pool.last_sync_epoch != submit_epoch_) {
        const auto src = horizon_.arena.readable_prefix(pool.storage_addr, pool.size);
        if (src.size() == pool.size) std::memcpy(pool.gpu.mapped, src.data(), pool.size);
        pool.last_sync_epoch = submit_epoch_;
    }
    out->buffer = pool.gpu.buffer;
    out->offset = off;
    out->available = avail;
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
            stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
            break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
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
        if ((fprops.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && ct.samples <= 1)
            ii.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        if (!fmt.depth && !fmt.stencil)
            ii.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        if (d.target == NVN_TEXTURE_TARGET_CUBEMAP || d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY)
            ii.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        if (d.target == NVN_TEXTURE_TARGET_3D)
            ii.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;

        vk_check(vkCreateImage(device_, &ii, nullptr, &ct.image), "vkCreateImage", &device_lost_);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device_, ct.image, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vk_check(vkAllocateMemory(device_, &ai, nullptr, &ct.memory), "vkAllocateMemory image", &device_lost_);
        vk_check(vkBindImageMemory(device_, ct.image, ct.memory, 0), "vkBindImageMemory", &device_lost_);

        const VkImageAspectFlags view_aspect = (ct.stencil && (ct.aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
            ? VK_IMAGE_ASPECT_STENCIL_BIT
            : (fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : ct.aspect);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = ct.image;
        vi.viewType = ct.view_type;
        vi.format = ct.vk_format;
        vi.components = make_component_mapping(ct.swizzle, fmt.noalpha);
        vi.subresourceRange = {view_aspect, 0, ct.levels, 0, ct.layers};
        vk_check(vkCreateImageView(device_, &vi, nullptr, &ct.view), "vkCreateImageView", &device_lost_);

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

    auto &ct = it->second;
    // Linear textures in CPU-visible pools (e.g. nn::font::TextureCache 2048x10240 R8 glyph atlas in
    // CPU_UNCACHED pools) are written directly by the CPU without WriteTexels or PoolFlush.
    // Hash 256-row bands once per submit and copy ONLY changed bands from the host-imported VkBuffer.
    if (upload_from_guest && ct.is_linear && ct.uploaded && ct.linear_sync_epoch != submit_epoch_ &&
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
        key.aspect == base_aspect && key.swizzle == tex.swizzle &&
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
    vi.subresourceRange.baseMipLevel = std::min(key.base_level, tex.levels - 1);
    vi.subresourceRange.levelCount = std::min(std::max(1u, key.level_count), tex.levels - vi.subresourceRange.baseMipLevel);
    vi.subresourceRange.baseArrayLayer = std::min(key.base_layer, tex.layers - 1);
    vi.subresourceRange.layerCount = std::min(std::max(1u, key.layer_count), tex.layers - vi.subresourceRange.baseArrayLayer);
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
        const VkImageLayout cl = ((key.color_general_mask >> i) & 1u)
            ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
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
        const VkImageLayout dl = key.depth_read_only
            ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        a.format = key.depth_format;
        a.samples = sample_count(key.samples);
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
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

    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = total;
    rp.pAttachments = descs.data();
    rp.subpassCount = 1;
    rp.pSubpasses = &sub;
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
    fb.layers = 1;
    VkFramebuffer handle = VK_NULL_HANDLE;
    vk_check(vkCreateFramebuffer(device_, &fb, nullptr, &handle), "vkCreateFramebuffer", &device_lost_);
    framebuffers_.emplace(key, handle);
    return handle;
}

const char *VulkanNvnEngine::ensure_render_pass(VkCommandBuffer cmd) {
    if (in_render_pass_) return nullptr;
    if (!active_color_count_ && !active_depth_) return "No active NVN render target";

    RenderPassKey rp_key{};
    FramebufferKey fb_key{};
    rp_key.color_count = active_color_count_;
    rp_key.samples = active_rt_samples_ ? active_rt_samples_ : 1u;
    rp_key.color_general_mask = active_color_general_mask_;
    for (uint32_t i = 0; i < active_color_count_; ++i) {
        auto *ct = active_color_[i];
        const VkImageLayout want_cl = ((active_color_general_mask_ >> i) & 1u)
            ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        transition_image(cmd, *ct, want_cl);
        rp_key.color_formats[i] = active_color_formats_[i] != VK_FORMAT_UNDEFINED ? active_color_formats_[i] : ct->vk_format;
        fb_key.views[fb_key.count++] = active_color_views_[i] ? active_color_views_[i] : ct->view;
    }
    if (active_depth_) {
        const VkImageLayout want_dl = active_depth_read_only_
            ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        transition_image(cmd, *active_depth_, want_dl);
        rp_key.depth_format = active_depth_format_ != VK_FORMAT_UNDEFINED ? active_depth_format_ : active_depth_->vk_format;
        rp_key.depth_read_only = active_depth_read_only_ ? 1u : 0u;
        fb_key.views[fb_key.count++] = active_depth_view_ ? active_depth_view_ : active_depth_->view;
    }
    active_render_pass_ = get_or_create_render_pass(rp_key);
    active_render_pass_hash_ = RenderPassKeyHash{}(rp_key);
    fb_key.pass = active_render_pass_;
    fb_key.width = active_rt_extent_.width;
    fb_key.height = active_rt_extent_.height;
    const VkFramebuffer fb = get_or_create_framebuffer(fb_key);

    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = active_render_pass_;
    bi.framebuffer = fb;
    bi.renderArea.extent = active_rt_extent_;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    ++acc_passes_;
    in_render_pass_ = true;
    last_bound_pipe_ = VK_NULL_HANDLE;
    dyn_valid_ = false;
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
    last_bound_pipe_ = VK_NULL_HANDLE;
    dyn_valid_ = false;
    dyn_vp_dirty_ = true;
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

void VulkanNvnEngine::prepare_textures_for_layout(VkCommandBuffer cmd, const ProgramLayout &layout, bool for_graphics) {
    if (!bound_tex_pool_) return;
    const auto pit = horizon_.texture_descriptors.find(bound_tex_pool_);
    if (pit == horizon_.texture_descriptors.end()) return;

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
    uint8_t want_color_gen = 0;
    for (const auto &b : layout.bindings) {
        if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            b.type == VK_DESCRIPTOR_TYPE_SAMPLER)
            continue;
        const uint32_t stage = vk_stage_to_nvn(b.stages);
        uint64_t tex_handle = 0;
        if (b.kind == BindingKind::TextureBindless || b.kind == BindingKind::ImageBindless) {
            tex_handle = read_guest_ubo_u32(stage, b.slot, b.byte_offset);
        } else if (b.kind == BindingKind::ImageSlot) {
            if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_images_[stage].size()))
                tex_handle = bound_images_[stage][b.slot];
        } else if (b.kind == BindingKind::TextureSeparate) {
            if (b.slot >= 0 && b.slot < static_cast<int32_t>(bound_textures_[stage].size()))
                tex_handle = bound_textures_[stage][b.slot];
        } else {
            const int32_t idx = (b.kind == BindingKind::TextureCombined) ? b.slot : static_cast<int32_t>(b.binding);
            if (idx >= 0 && idx < static_cast<int32_t>(bound_textures_[stage].size()))
                tex_handle = bound_textures_[stage][idx];
        }
        const uint32_t tex_id = static_cast<uint32_t>(tex_handle & 0xfffffu);
        const auto tit = pit->second.find(tex_id);
        if (tit == pit->second.end()) continue;
        auto *ct = get_or_create_texture(tit->second.texture, true, cmd);
        if (!ct) continue;
        if (for_graphics && ct == active_depth_) {
            want_depth_ro = true;
            ++diag_depth_ro_hits_;
            continue;
        }
        if (const uint8_t cm = active_color_mask_for(ct)) {
            want_color_gen |= cm;
            ++diag_color_fb_hits_;
            continue;
        }
        const VkImageLayout want = (b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
            ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (ct->layout != want) {
            end_render_pass(cmd);
            transition_image(cmd, *ct, want);
        }
        if (b.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) ct->uploaded = true;
    }
    if (for_graphics && ((active_depth_ && want_depth_ro != active_depth_read_only_) ||
                         want_color_gen != active_color_general_mask_)) {
        end_render_pass(cmd);
        active_depth_read_only_ = active_depth_ ? want_depth_ro : false;
        active_color_general_mask_ = want_color_gen;
    }
}

const char *VulkanNvnEngine::bind_descriptors_for_layout(VkCommandBuffer cmd, VkPipelineBindPoint bind_point,
                                                         const ProgramLayout &layout, const BoundProgram &prog) {
    if (layout.bindings.empty() || !active_slot_) return nullptr;

    // Hash the exact set of bound Vulkan resources so identical draws skip vkUpdateDescriptorSets.
    uint64_t sig = fnv1a(&layout.set_layout, sizeof layout.set_layout);
    struct ResolvedWrite {
        const ReflectedBinding *b;
        VkDescriptorBufferInfo buf{};
        VkDescriptorImageInfo img{};
    };
    constexpr size_t kStackWrites = 64;
    std::array<ResolvedWrite, kStackWrites> stack_writes{};
    std::vector<ResolvedWrite> heap_writes;
    ResolvedWrite *writes_ptr = stack_writes.data();
    size_t write_count = 0;
    if (layout.bindings.size() > kStackWrites) {
        heap_writes.resize(layout.bindings.size());
        writes_ptr = heap_writes.data();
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

    for (const auto &b : layout.bindings) {
        ResolvedWrite rw{&b};
        const uint32_t stage = vk_stage_to_nvn(b.stages);
        if (b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            const bool is_ubo = b.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            if (b.kind == BindingKind::CbufDriver0) {
                // Build NVN driver c[0] segment in staging ring (cached per-stage while SSBO/CS-UBO state is unchanged).
                const bool is_cs = (stage == NVN_SHADER_STAGE_COMPUTE);
                const uint64_t want_gen = ssbo_gen_ ^ (is_cs ? ubo_gen_[NVN_SHADER_STAGE_COMPUTE] : 0ull);
                auto &c0 = active_slot_->cached_c0[stage];
                if (!is_cs && c0.buf && c0.gen == want_gen) {
                    rw.buf = {c0.buf, c0.off, DMSH_DRV_SIZE};
                    if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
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
                        if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, DMSH_DRV_SIZE};
                    }
                }
            } else if (b.kind == BindingKind::CbufDriver1) {
                const auto *sh = stage_shader(stage);
                if (sh && sh->c1_buffer) {
                    rw.buf = {sh->c1_buffer, 0, std::max<VkDeviceSize>(sh->c1_bytes.size(), 256)};
                } else {
                    rw.buf = {dummy_ubo_.buffer, 0, 4096};
                }
                if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
            } else if (b.kind == BindingKind::CbufDriver2) {
                // Build NVN driver c[2] handle tables (cached per-stage while handles are unchanged).
                auto &c2 = active_slot_->cached_c2[stage];
                if (c2.buf && c2.gen == handle_gen_[stage]) {
                    rw.buf = {c2.buf, c2.off, DMSH_DRV_SIZE};
                    if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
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
                        if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, DMSH_DRV_SIZE};
                    }
                }
            } else if (b.kind == BindingKind::CbufSupport) {
                const float w = vp_custom_ && vp_w_ > 0.0f ? vp_w_ : static_cast<float>(std::max(1u, active_rt_extent_.width));
                const float h = vp_custom_ && vp_h_ > 0.0f ? vp_h_ : static_cast<float>(std::max(1u, active_rt_extent_.height));
                constexpr VkDeviceSize SupportBytes = 2048;
                if (active_slot_->support_buf && active_slot_->support_w == w && active_slot_->support_h == h) {
                    rw.buf = {active_slot_->support_buf, active_slot_->support_off, SupportBytes};
                    sig = fnv1a(&w, sizeof w, fnv1a(&h, sizeof h, sig));
                } else {
                    VkBuffer sb = VK_NULL_HANDLE;
                    VkDeviceSize so = 0;
                    uint8_t *ptr = nullptr;
                    if (allocate_staging(*active_slot_, SupportBytes, 256, sb, so, ptr)) {
                        std::memcpy(ptr, support_ubo_.mapped, SupportBytes);
                        const float vp_inv[4] = {1.0f / w, 1.0f / h, 0.0f, 0.0f};
                        const float vp_sz[4] = {w, h, 0.0f, 0.0f};
                        std::memcpy(ptr + 144, vp_inv, sizeof vp_inv);
                        std::memcpy(ptr + 160, vp_sz, sizeof vp_sz);
                        active_slot_->support_buf = sb;
                        active_slot_->support_off = so;
                        active_slot_->support_w = w;
                        active_slot_->support_h = h;
                        rw.buf = {sb, so, SupportBytes};
                        sig = fnv1a(&w, sizeof w, fnv1a(&h, sizeof h, sig));
                    } else {
                        rw.buf = {support_ubo_.buffer, 0, 65536};
                        sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
                    }
                }
            } else if (b.kind == BindingKind::CbufSizes) {
                // DMSH_CBSIZE_BANK (slot 25): 14 u32 bound UBO sizes rounded up to 256 bytes (cached per-stage).
                constexpr VkDeviceSize SizeBytes = 16 * ((DMSH_CBSIZE_SLOTS + 3) / 4);
                auto &csz = active_slot_->cached_cbsize[stage];
                if (csz.buf && csz.gen == ubo_gen_[stage]) {
                    rw.buf = {csz.buf, csz.off, SizeBytes};
                    if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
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
                        if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, SizeBytes};
                    }
                }
            } else if (b.kind == BindingKind::CbufSblen) {
                // DMSH_SBLEN_BANK (slot 27): static UBO allocated once at init.
                constexpr VkDeviceSize LenBytes = DMSH_SBLEN_SLOTS * 8u;
                rw.buf = {sblen_ubo_.buffer, 0, LenBytes};
                if (!layout.uses_push_descriptor) sig = fnv1a(&b.kind, sizeof b.kind, sig);
            } else if (b.kind == BindingKind::CbufTbias) {
                rw.buf = {dummy_ubo_.buffer, 0, DMSH_TBIAS_SLOTS * 4u};
                sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
            } else if (b.kind == BindingKind::SbufBindlessUbo) {
                const uint64_t addr = read_guest_ubo_u64(stage, b.slot, b.byte_offset);
                pc_nvn_buffer resolved{};
                if (addr) resolve_guest_buffer(addr, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &resolved);
                if (resolved.buffer) rw.buf = {resolved.buffer, resolved.offset, resolved.available};
                else rw.buf = {dummy_ubo_.buffer, 0, 65536};
                sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
            } else {
                const bool use_ubo_table = is_ubo || b.kind == BindingKind::SbufCsUbo;
                const auto &table = use_ubo_table ? bound_ubos_[stage] : bound_ssbos_[stage];
                const int32_t idx = (b.kind == BindingKind::CbufGame || b.kind == BindingKind::SbufSlot ||
                                     b.kind == BindingKind::SbufCsUbo)
                    ? b.slot : static_cast<int32_t>(b.binding);
                const auto slot_binding = (idx >= 0 && idx < static_cast<int32_t>(table.size()))
                    ? table[idx] : BufferBinding{};
                if (is_ubo && slot_binding.addr && slot_binding.size && slot_binding.size <= 65536 &&
                    has_pending_ub_for_range(slot_binding.addr, slot_binding.size)) {
                    // Longshot RX_VK_UB_SNAPSHOT: serve inline-updated UBOs directly from staging ring
                    // so cb_update_ub never has to break an active render pass.
                    const uint64_t snap_key = (slot_binding.addr << 16) ^ slot_binding.size;
                    auto &se = ub_snap_cache_[snap_key];
                    if (se.buf && se.gen == ub_shadow_gen_) {
                        rw.buf = {se.buf, se.off, slot_binding.size};
                    } else {
                        VkBuffer sb = VK_NULL_HANDLE;
                        VkDeviceSize so = 0;
                        uint8_t *ptr = nullptr;
                        if (allocate_staging(*active_slot_, slot_binding.size, 256, sb, so, ptr)) {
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
                                if (const auto pit = ub_updates_by_page_.find(p0); pit != ub_updates_by_page_.end()) {
                                    for (size_t uidx : pit->second) {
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
                                std::vector<size_t> merged;
                                for (uint64_t p = p0; p <= p1; ++p) {
                                    if (const auto pit = ub_updates_by_page_.find(p); pit != ub_updates_by_page_.end())
                                        merged.insert(merged.end(), pit->second.begin(), pit->second.end());
                                }
                                std::sort(merged.begin(), merged.end());
                                merged.erase(std::unique(merged.begin(), merged.end()), merged.end());
                                for (size_t uidx : merged) {
                                    const auto &u = pending_ub_updates_[uidx];
                                    const uint64_t lo = std::max(u0, u.addr);
                                    const uint64_t hi = std::min(u1, u.addr + u.size);
                                    if (lo < hi)
                                        std::memcpy(ptr + (lo - u0),
                                                    pending_ub_data_.data() + u.data_off + (lo - u.addr),
                                                    static_cast<size_t>(hi - lo));
                                }
                            }
                            se = {sb, so, ub_shadow_gen_};
                            rw.buf = {sb, so, slot_binding.size};
                        } else {
                            rw.buf = {dummy_ubo_.buffer, 0, 65536};
                        }
                    }
                    if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
                } else {
                    pc_nvn_buffer resolved{};
                    if (slot_binding.addr && slot_binding.size)
                        resolve_guest_buffer(slot_binding.addr,
                                             is_ubo ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                             &resolved);
                    if (resolved.buffer) {
                        rw.buf = {resolved.buffer, resolved.offset, std::min<VkDeviceSize>(slot_binding.size, resolved.available)};
                    } else {
                        rw.buf = {dummy_ubo_.buffer, 0, 65536};
                    }
                    if (!layout.uses_push_descriptor) sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
                }
            }
        } else {
            VkImageView view = dummy_texture_.view;
            VkImageLayout img_layout = VK_IMAGE_LAYOUT_GENERAL;
            VkSampler samp = sampler_cache_.default_sampler();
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
                const int32_t idx = (b.kind == BindingKind::TextureCombined) ? b.slot : static_cast<int32_t>(b.binding);
                if (idx >= 0 && idx < static_cast<int32_t>(bound_textures_[stage].size()))
                    tex_handle = samp_handle = bound_textures_[stage][idx];
            }

            const uint32_t tex_id = static_cast<uint32_t>(tex_handle & 0xfffffu);
            const uint32_t samp_id = static_cast<uint32_t>((samp_handle >> 20) & 0xfffu);
            if (bound_tex_pool_) {
                if (const auto pit = horizon_.texture_descriptors.find(bound_tex_pool_);
                    pit != horizon_.texture_descriptors.end()) {
                    if (const auto tit = pit->second.find(tex_id); tit != pit->second.end()) {
                        const auto &desc = tit->second;
                        if (auto *ct = get_or_create_texture(desc.texture, false, nullptr)) {
                            const auto &v = desc.view;
                            const bool view_type_mismatch = (b.view_type != VK_IMAGE_VIEW_TYPE_MAX_ENUM && ct->view_type != b.view_type);
                            if (!v.set_levels && !v.set_layers && !v.set_format &&
                                !v.set_target && !v.set_swizzle && !v.set_dsmode && !view_type_mismatch) {
                                view = ct->view;
                            } else {
                                SubViewKey svk{};
                                svk.base_level = v.set_levels ? std::min<uint32_t>(v.base_level, ct->levels - 1) : 0u;
                                svk.level_count = (v.set_levels && v.nlevels)
                                    ? std::min<uint32_t>(v.nlevels, ct->levels - svk.base_level)
                                    : (ct->levels - svk.base_level);
                                svk.base_layer = v.set_layers ? std::min<uint32_t>(v.min_layer, ct->layers - 1) : 0u;
                                svk.layer_count = (v.set_layers && v.nlayers)
                                    ? std::min<uint32_t>(v.nlayers, ct->layers - svk.base_layer)
                                    : (ct->layers - svk.base_layer);
                                svk.view_type = v.set_target ? nvn_target_to_view_type(v.target) : ct->view_type;
                                if (b.view_type != VK_IMAGE_VIEW_TYPE_MAX_ENUM && svk.view_type != b.view_type) {
                                    if (b.view_type == VK_IMAGE_VIEW_TYPE_2D && ct->view_type != VK_IMAGE_VIEW_TYPE_1D && ct->view_type != VK_IMAGE_VIEW_TYPE_1D_ARRAY) {
                                        svk.view_type = VK_IMAGE_VIEW_TYPE_2D;
                                        svk.layer_count = 1;
                                    } else if (b.view_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY && ct->view_type != VK_IMAGE_VIEW_TYPE_1D && ct->view_type != VK_IMAGE_VIEW_TYPE_1D_ARRAY) {
                                        svk.view_type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
                                    } else if (b.view_type == VK_IMAGE_VIEW_TYPE_CUBE && svk.layer_count >= 6) {
                                        svk.view_type = VK_IMAGE_VIEW_TYPE_CUBE;
                                        svk.layer_count = 6;
                                    } else if (b.view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && svk.layer_count >= 6) {
                                        svk.view_type = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
                                        svk.layer_count = (svk.layer_count / 6) * 6;
                                    } else if (b.view_type == VK_IMAGE_VIEW_TYPE_1D && (ct->view_type == VK_IMAGE_VIEW_TYPE_1D || ct->view_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY)) {
                                        svk.view_type = VK_IMAGE_VIEW_TYPE_1D;
                                        svk.layer_count = 1;
                                    }
                                }
                                if (svk.view_type == VK_IMAGE_VIEW_TYPE_CUBE && svk.layer_count < 6)
                                    svk.view_type = VK_IMAGE_VIEW_TYPE_2D;
                                if (svk.view_type == VK_IMAGE_VIEW_TYPE_2D || svk.view_type == VK_IMAGE_VIEW_TYPE_1D)
                                    svk.layer_count = 1;
                                svk.format = ct->vk_format;
                                bool noalpha = (ct->swizzle & 0x1000u) != 0;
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
                                uint16_t swz = ct->swizzle & 0xfffu;
                                if (v.set_swizzle) {
                                    swz = static_cast<uint16_t>(
                                        (v.swz[0] & 7u) | ((v.swz[1] & 7u) << 3) |
                                        ((v.swz[2] & 7u) << 6) | ((v.swz[3] & 7u) << 9));
                                }
                                svk.swizzle = static_cast<uint16_t>(swz | (noalpha ? 0x1000u : 0u));
                                const bool want_stencil = v.set_dsmode
                                    ? (v.dsmode == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL)
                                    : (ct->stencil != 0);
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
                                img_layout = VK_IMAGE_LAYOUT_GENERAL;
                            } else if (ct->layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) {
                                img_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
                            } else {
                                img_layout = (ct->layout == VK_IMAGE_LAYOUT_GENERAL)
                                    ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                            }
                        }
                    }
                }
            }
            if (bound_samp_pool_) {
                if (const auto pit = horizon_.sampler_descriptors.find(bound_samp_pool_);
                    pit != horizon_.sampler_descriptors.end()) {
                    if (const auto sit = pit->second.find(samp_id); sit != pit->second.end())
                        samp = sampler_cache_.get(sit->second);
                }
            }
            rw.img = {samp, view, img_layout};
            sig = fnv1a(&rw.img, sizeof rw.img, sig);
        }
        writes_ptr[write_count++] = rw;
    }

    if (layout.uses_push_descriptor && pfn_cmd_push_descriptor_set_) {
        std::array<VkWriteDescriptorSet, kStackWrites> stack_vk{};
        std::vector<VkWriteDescriptorSet> heap_vk;
        VkWriteDescriptorSet *vk_ptr = stack_vk.data();
        if (write_count > kStackWrites) {
            heap_vk.resize(write_count);
            vk_ptr = heap_vk.data();
        }
        for (size_t wi = 0; wi < write_count; ++wi) {
            const auto &rw = writes_ptr[wi];
            auto &w = vk_ptr[wi];
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = rw.b->binding;
            w.descriptorCount = 1;
            w.descriptorType = rw.b->type;
            if (rw.b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || rw.b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                w.pBufferInfo = &rw.buf;
            else
                w.pImageInfo = &rw.img;
        }
        pfn_cmd_push_descriptor_set_(cmd, bind_point, layout.pipeline_layout, 0,
                                     static_cast<uint32_t>(write_count), vk_ptr);
        ++stats_.descriptor_sets_written;
        return nullptr;
    }

    auto &cache = active_slot_->descriptor_cache;
    VkDescriptorSet dset = VK_NULL_HANDLE;
    if (const auto it = cache.find(sig); it != cache.end()) {
        dset = it->second;
        ++stats_.descriptor_cache_hits;
    } else {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = active_slot_->overflow_desc_pools.empty()
            ? active_slot_->desc_pool : active_slot_->overflow_desc_pools.back();
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout.set_layout;
        VkResult alloc_res = vkAllocateDescriptorSets(device_, &ai, &dset);
        if (alloc_res == VK_ERROR_OUT_OF_POOL_MEMORY || alloc_res == VK_ERROR_FRAGMENTED_POOL) {
            VkDescriptorPool extra = create_descriptor_pool();
            active_slot_->overflow_desc_pools.push_back(extra);
            ai.descriptorPool = extra;
            alloc_res = vkAllocateDescriptorSets(device_, &ai, &dset);
        }
        if (alloc_res != VK_SUCCESS)
            return "Frame descriptor pool exhausted";
        std::array<VkWriteDescriptorSet, kStackWrites> stack_vk{};
        std::vector<VkWriteDescriptorSet> heap_vk;
        VkWriteDescriptorSet *vk_ptr = stack_vk.data();
        if (write_count > kStackWrites) {
            heap_vk.resize(write_count);
            vk_ptr = heap_vk.data();
        }
        for (size_t wi = 0; wi < write_count; ++wi) {
            const auto &rw = writes_ptr[wi];
            auto &w = vk_ptr[wi];
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = dset;
            w.dstBinding = rw.b->binding;
            w.descriptorCount = 1;
            w.descriptorType = rw.b->type;
            if (rw.b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || rw.b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                w.pBufferInfo = &rw.buf;
            else
                w.pImageInfo = &rw.img;
        }
        vkUpdateDescriptorSets(device_, static_cast<uint32_t>(write_count), vk_ptr, 0, nullptr);
        cache.emplace(sig, dset);
        ++stats_.descriptor_sets_written;
    }
    vkCmdBindDescriptorSets(cmd, bind_point, layout.pipeline_layout, 0, 1, &dset, 0, nullptr);
    return nullptr;
}

const char *VulkanNvnEngine::cb_bind_program(VkCommandBuffer, const void *program, int32_t stages) {
    const uint64_t id = reinterpret_cast<uintptr_t>(program);
    if (stages & NVN_SHADER_STAGE_COMPUTE_BIT) bound_cs_program_ = id;
    if (stages & ~NVN_SHADER_STAGE_COMPUTE_BIT) bound_gfx_program_ = id;
    return nullptr;
}

const char *VulkanNvnEngine::cb_prepare_draw(VkCommandBuffer cmd, uint32_t primitive,
                                             const pc_nvn_pipeline_state *ps) {
    const auto it = programs_.find(bound_gfx_program_);
    if (it == programs_.end() || !it->second.vs || !it->second.gfx_layout) {
        if (skip_missing_shaders_) {
            if (missing_programs_.insert(bound_gfx_program_).second)
                std::cerr << "[RED] Skipping draws for NVN program " << bound_gfx_program_
                          << " without translated SPIR-V\n";
            return PC_NVN_SKIP_DRAW;
        }
        return "Unregistered or missing SPIR-V graphics program";
    }
    const auto &prog = it->second;

    // Upload any new guest textures and transition sampled render targets OUTSIDE the render pass.
    prepare_textures_for_layout(cmd, *prog.gfx_layout, true);
    if (const char *err = ensure_render_pass(cmd)) return err;
    if (occ_enabled_ && !occ_active_ && active_slot_ && active_slot_->occ_pool &&
        active_slot_->occ_next < OccQueriesPerSlot) {
        occ_cur_query_ = active_slot_->occ_next++;
        vkCmdBeginQuery(cmd, active_slot_->occ_pool, occ_cur_query_, VK_QUERY_CONTROL_PRECISE_BIT);
        occ_active_ = true;
    }

    PipelineKey key{};
    std::memset(&key, 0, sizeof key);
    key.program_id = prog.serial;
    key.render_pass_hash = active_render_pass_hash_;
    key.primitive = primitive;
    key.color_attachments = active_color_count_;
    key.has_depth = active_depth_ ? 1u : 0u;
    key.rp_samples = active_rt_samples_ ? active_rt_samples_ : 1u;
    key.y_flip = current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT ? 1u : 0u;
    key.depth_minus_one = (horizon_.nvn_depth_mode.load(std::memory_order_relaxed) == NVN_DEPTH_MODE_NEAR_IS_MINUS_W) ? 1u : 0u;
    key.prim_restart = ps->prim_restart_enable;
    key.depth_clamp = ps->depth_clamp_enable;
    key.rasterizer_discard = ps->rasterizer_discard;
    key.patch_size = static_cast<uint32_t>(ps->patch_size);
    key.frag_out_map = prog.fs ? prog.fs->frag_out_map : 0u;
    key.vertex = ps->vertex;
    std::memcpy(key.blend, ps->blend, sizeof key.blend);
    key.color = ps->color;
    key.channels = ps->channels;
    key.multisample = ps->multisample;
    key.polygon = ps->polygon;
    key.depth_stencil = ps->depth_stencil;

    VkPipeline pipe = VK_NULL_HANDLE;
    if (const auto pit = graphics_pipelines_.find(key); pit != graphics_pipelines_.end()) {
        pipe = pit->second;
    } else {
        std::array<VkPipelineShaderStageCreateInfo, 5> stages{};
        uint32_t count = 0;
        auto add = [&](const CompiledShader *sh) {
            if (!sh) return;
            auto &s = stages[count++];
            s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            s.stage = sh->stage;
            s.module = sh->module;
            s.pName = "main";
        };
        add(prog.vs);
        add(prog.tcs);
        add(prog.tes);
        add(prog.gs);
        add(prog.fs);
        const char *err = create_graphics_pipeline(
            gpu_, device_, shader_lib_.pipeline_cache(), active_render_pass_,
            prog.gfx_layout->pipeline_layout, stages.data(), count, key,
            max_vertex_divisor_, supports_logic_op_, supports_depth_clamp_,
            supports_fill_non_solid_, supports_depth_clip_control_, &pipe);
        if (err) return err;
        graphics_pipelines_.emplace(key, pipe);
        ++stats_.pipelines_compiled;
    }

    if (pipe != last_bound_pipe_) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        last_bound_pipe_ = pipe;
    }
    if (dyn_vp_dirty_) {
        apply_viewport_and_scissor(cmd);
        dyn_vp_dirty_ = false;
    }
    const float lw = ps->line_width > 0.0f ? ps->line_width : 1.0f;
    if (!dyn_valid_ || std::memcmp(dyn_blend_color_, ps->blend_color, sizeof dyn_blend_color_) != 0) {
        vkCmdSetBlendConstants(cmd, ps->blend_color);
        std::memcpy(dyn_blend_color_, ps->blend_color, sizeof dyn_blend_color_);
    }
    if (!dyn_valid_ || dyn_depth_bias_[0] != ps->depth_bias_units ||
        dyn_depth_bias_[1] != ps->depth_bias_clamp || dyn_depth_bias_[2] != ps->depth_bias_factor) {
        vkCmdSetDepthBias(cmd, ps->depth_bias_units, ps->depth_bias_clamp, ps->depth_bias_factor);
        dyn_depth_bias_[0] = ps->depth_bias_units;
        dyn_depth_bias_[1] = ps->depth_bias_clamp;
        dyn_depth_bias_[2] = ps->depth_bias_factor;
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
    dyn_valid_ = true;

    if (const char *err = bind_descriptors_for_layout(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, *prog.gfx_layout, prog))
        return err;
    if (prog.fs && prog.fs->key == "090670f92da91812") {
        static int txt_dbg = 0;
        if (txt_dbg++ < 8) {
            float c3[24]{};
            uint32_t c4[4]{};
            if (bound_ubos_[NVN_SHADER_STAGE_FRAGMENT][0].addr)
                read_guest_ubo_bytes(bound_ubos_[NVN_SHADER_STAGE_FRAGMENT][0].addr, c3, sizeof c3);
            if (bound_ubos_[NVN_SHADER_STAGE_FRAGMENT][1].addr)
                read_guest_ubo_bytes(bound_ubos_[NVN_SHADER_STAGE_FRAGMENT][1].addr, c4, sizeof c4);
            float vc3[16]{};
            if (bound_ubos_[NVN_SHADER_STAGE_VERTEX][0].addr)
                read_guest_ubo_bytes(bound_ubos_[NVN_SHADER_STAGE_VERTEX][0].addr, vc3, sizeof vc3);
            const auto &vs0 = bound_ssbos_[NVN_SHADER_STAGE_VERTEX][0];
            float g0[16]{};
            if (vs0.addr) read_guest_ubo_bytes(vs0.addr, g0, sizeof g0);
            uint32_t g0_col0 = 0, g0_col1 = 0;
            int32_t g0_layer = 0;
            std::memcpy(&g0_col0, &g0[8], 4);
            std::memcpy(&g0_col1, &g0[9], 4);
            std::memcpy(&g0_layer, &g0[10], 4);
            const uint64_t th = bound_textures_[NVN_SHADER_STAGE_FRAGMENT][8];
            const uint32_t tid = static_cast<uint32_t>(th & 0xfffffu);
            const uint32_t sid = static_cast<uint32_t>((th >> 20) & 0xfffu);
            uint32_t tw = 0, thh = 0, tlay = 0, tvt = 0;
            if (bound_tex_pool_) {
                if (auto pit = horizon_.texture_descriptors.find(bound_tex_pool_); pit != horizon_.texture_descriptors.end())
                    if (auto tit = pit->second.find(tid); tit != pit->second.end())
                        if (auto *ct = get_or_create_texture(tit->second.texture, false, nullptr)) {
                            tw = ct->width; thh = ct->height; tlay = ct->layers; tvt = uint32_t(ct->view_type);
                        }
            }
            std::cerr << "[TXT-DRAW] #" << txt_dbg << " vs=" << (prog.vs ? prog.vs->key : "none")
                      << " prim=" << primitive << " rt=" << active_rt_extent_.width << "x" << active_rt_extent_.height
                      << " rt0=0x" << std::hex << (active_color_[0] ? active_color_[0]->guest_address : 0)
                      << " fmt=" << std::dec << (active_color_[0] ? int(active_color_[0]->vk_format) : -1)
                      << " vp=(" << vp_x_ << "," << vp_y_ << "," << vp_w_ << "," << vp_h_ << ") orig=" << current_origin_
                      << " dt=" << int(key.depth_stencil.dt) << " cull=" << key.polygon.cull
                      << " bl=0x" << std::hex << key.color.blend_en
                      << " bl0=(" << std::dec << key.blend[0].src_rgb << "," << key.blend[0].dst_rgb << "," << key.blend[0].eq_rgb
                      << "|" << key.blend[0].src_a << "," << key.blend[0].dst_a << "," << key.blend[0].eq_a << ")"
                      << " tid=" << tid << "(" << tw << "x" << thh << "x" << tlay << ",vt=" << tvt << ") sid=" << sid
                      << " vs0=0x" << std::hex << vs0.addr << "(sz=" << std::dec << vs0.size
                      << ",pend=" << has_pending_ub_for_range(vs0.addr, vs0.size) << ")"
                      << " g0_xywh=(" << g0[0] << "," << g0[1] << "," << g0[2] << "," << g0[3] << ")"
                      << " g0_uv=(" << g0[4] << "," << g0[5] << "," << g0[6] << "," << g0[7] << ")"
                      << " g0_c=0x" << std::hex << g0_col0 << "/0x" << g0_col1 << std::dec
                      << " g0_lay=" << g0_layer << " g0_z=" << g0[15]
                      << " vc3=(" << vc3[0] << "," << vc3[5] << "," << vc3[10] << "," << vc3[12] << "," << vc3[13] << ")"
                      << " a0=(" << (ps ? ps->vertex.attributes[0].format : 0) << "," << (ps ? ps->vertex.attributes[0].offset : 0)
                      << "," << (ps ? ps->vertex.attributes[0].stream : 0) << "," << (ps ? ps->vertex.streams[0].stride : 0) << ")\n";
        }
    }
    ++stats_.draws;
    return nullptr;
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
                            uint32_t &out_w, uint32_t &out_h, VkFormat &out_fmt) -> VkImageView {
        const uint32_t level = (has_v && v.set_levels) ? std::min<uint32_t>(v.base_level, ct->levels - 1) : 0u;
        const uint32_t layer = (has_v && v.set_layers) ? std::min<uint32_t>(v.min_layer, ct->layers - 1) : 0u;
        out_w = std::max(1u, ct->width >> level);
        out_h = std::max(1u, ct->height >> level);
        VkFormat view_fmt = ct->vk_format;
        if (has_v && v.set_format && v.format != 0) {
            const auto &f = nvk::format(v.format);
            if (f.vk != VK_FORMAT_UNDEFINED) view_fmt = f.vk;
        }
        out_fmt = view_fmt;
        SubViewKey svk{};
        svk.base_level = level;
        svk.level_count = 1;
        svk.base_layer = layer;
        svk.layer_count = 1;
        svk.view_type = VK_IMAGE_VIEW_TYPE_2D;
        svk.format = view_fmt;
        svk.aspect = (ct->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? ct->aspect : VK_IMAGE_ASPECT_COLOR_BIT;
        svk.swizzle = kIdentitySwizzle;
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
    VkExtent2D new_extent = active_rt_extent_;

    bool extent_set = false;
    for (int32_t i = 0; i < rt->n && i < 8; ++i) {
        if (auto *ct = read_snap(rt->color[i])) {
            uint32_t w = ct->width, h = ct->height;
            VkFormat fmt = ct->vk_format;
            const VkImageView v = make_rt_view(ct, rt->has_cview[i] != 0, rt->cview[i], w, h, fmt);
            new_color[new_color_count] = ct;
            new_color_views[new_color_count] = v;
            new_color_formats[new_color_count] = fmt;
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
            uint32_t w = new_depth->width, h = new_depth->height;
            VkFormat dfmt = new_depth->vk_format;
            new_depth_view = make_rt_view(new_depth, rt->has_dview != 0, rt->dview, w, h, dfmt);
            new_depth_format = dfmt;
            new_depth->uploaded = true;
            if (!extent_set) {
                new_extent = {w, h};
                new_samples = std::max(1u, new_depth->samples);
            }
        }
    }

    // Skip ending/restarting the render pass when the game rebinds the exact same targets.
    if (in_render_pass_ &&
        new_color_count == active_color_count_ &&
        new_depth == active_depth_ &&
        new_depth_view == active_depth_view_ &&
        new_depth_format == active_depth_format_ &&
        new_samples == active_rt_samples_ &&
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
    active_color_ = new_color;
    active_color_views_ = new_color_views;
    active_color_formats_ = new_color_formats;
    active_color_count_ = new_color_count;
    active_depth_ = new_depth;
    active_depth_view_ = new_depth_view;
    active_depth_format_ = new_depth_format;
    active_depth_read_only_ = false;
    active_color_general_mask_ = 0;
    active_rt_samples_ = new_samples;
    active_rt_extent_ = new_extent;
    return nullptr;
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
    rect.layerCount = 1;
    if ((clear->mask & 0xf) == 0 || rect.rect.extent.width == 0 || rect.rect.extent.height == 0) return nullptr;
    vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_ds(VkCommandBuffer cmd, const p_clear_ds *clear) {
    if (!active_depth_) return nullptr;
    if (active_depth_read_only_) {
        end_render_pass(cmd);
        active_depth_read_only_ = false;
    }
    if (const char *err = ensure_render_pass(cmd)) return err;
    VkImageAspectFlags aspect = 0;
    if (clear->depth_mask && (active_depth_->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (clear->stencil_mask && (active_depth_->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!aspect) return nullptr;
    VkClearAttachment att{};
    att.aspectMask = aspect;
    att.clearValue.depthStencil = {clear->depth, static_cast<uint32_t>(clear->stencil)};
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
    rect.layerCount = 1;
    if (rect.rect.extent.width == 0 || rect.rect.extent.height == 0) return nullptr;
    vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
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
    for (uint64_t p = p0; p <= p1; ++p) ub_updates_by_page_[p].push_back(idx);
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
    region.imageSubresource = {ct->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT,
                               mip,
                               is_3d ? 0u : std::min<uint32_t>(base_layer + static_cast<uint32_t>(std::max(0, cp->r.zoffset)), ct->layers - 1),
                               is_3d ? 1u : std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->r.depth)), ct->layers)};
    region.imageOffset = {cp->r.xoffset, cp->r.yoffset, is_3d ? std::max(0, cp->r.zoffset) : 0};
    region.imageExtent = {static_cast<uint32_t>(std::max(1, cp->r.width)),
                          static_cast<uint32_t>(std::max(1, cp->r.height)),
                          is_3d ? static_cast<uint32_t>(std::max(1, cp->r.depth)) : 1u};
    vkCmdCopyBufferToImage(cmd, src.buffer, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    ct->uploaded = true;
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
    transition_image(cmd, *ct, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const bool is_3d = tex.state.description.target == NVN_TEXTURE_TARGET_3D;
    const uint32_t mip = (cp->has_view && cp->view.set_levels) ? std::min<uint32_t>(cp->view.base_level, ct->levels - 1) : 0u;
    const uint32_t base_layer = (cp->has_view && cp->view.set_layers) ? cp->view.min_layer : 0u;
    VkBufferImageCopy region{};
    region.bufferOffset = dst.offset;
    if (strides && strides->row > 0 && fmt.bytes)
        region.bufferRowLength = static_cast<uint32_t>((strides->row / fmt.bytes) * fmt.block_w);
    region.imageSubresource = {(ct->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                               mip,
                               is_3d ? 0u : std::min<uint32_t>(base_layer + static_cast<uint32_t>(std::max(0, cp->r.zoffset)), ct->layers - 1),
                               is_3d ? 1u : std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->r.depth)), ct->layers)};
    region.imageOffset = {cp->r.xoffset, cp->r.yoffset, is_3d ? std::max(0, cp->r.zoffset) : 0};
    region.imageExtent = {static_cast<uint32_t>(std::max(1, cp->r.width)),
                          static_cast<uint32_t>(std::max(1, cp->r.height)),
                          is_3d ? static_cast<uint32_t>(std::max(1, cp->r.depth)) : 1u};
    vkCmdCopyImageToBuffer(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.buffer, 1, &region);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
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
    const uint32_t sl_base = s3d ? 0u : std::min<uint32_t>((cp->has_sv && cp->sv.set_layers ? cp->sv.min_layer : 0u) + static_cast<uint32_t>(std::max(0, cp->sr.zoffset)), src->layers - 1);
    const uint32_t dl_base = d3d ? 0u : std::min<uint32_t>((cp->has_dv && cp->dv.set_layers ? cp->dv.min_layer : 0u) + static_cast<uint32_t>(std::max(0, cp->dr.zoffset)), dst->layers - 1);
    const uint32_t layer_cnt = (s3d || d3d) ? 1u : std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cp->sr.depth)),
                                                                       std::min(src->layers - sl_base, dst->layers - dl_base));
    const bool mirror_y = (cp->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) != 0;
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
        c.srcOffset = {cp->sr.xoffset, cp->sr.yoffset, s3d ? std::max(0, cp->sr.zoffset) : 0};
        c.dstSubresource = {dst->aspect, dmip, dl_base, layer_cnt};
        c.dstOffset = {cp->dr.xoffset, cp->dr.yoffset, d3d ? std::max(0, cp->dr.zoffset) : 0};
        c.extent = {static_cast<uint32_t>(std::max(1, cp->sr.width)),
                    static_cast<uint32_t>(std::max(1, cp->sr.height)),
                    (s3d && d3d) ? static_cast<uint32_t>(std::max(1, cp->sr.depth)) : 1u};
        vkCmdCopyImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    } else {
        const VkImageAspectFlags blit_aspect = (src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageBlit b{};
        b.srcSubresource = {blit_aspect, smip, sl_base, layer_cnt};
        b.srcOffsets[0] = {cp->sr.xoffset, cp->sr.yoffset, s3d ? std::max(0, cp->sr.zoffset) : 0};
        b.srcOffsets[1] = {cp->sr.xoffset + cp->sr.width, cp->sr.yoffset + cp->sr.height,
                           s3d ? std::max(0, cp->sr.zoffset) + std::max(1, cp->sr.depth) : 1};
        b.dstSubresource = {blit_aspect, dmip, dl_base, layer_cnt};
        const int32_t dy0 = mirror_y ? (cp->dr.yoffset + cp->dr.height) : cp->dr.yoffset;
        const int32_t dy1 = mirror_y ? cp->dr.yoffset : (cp->dr.yoffset + cp->dr.height);
        b.dstOffsets[0] = {cp->dr.xoffset, dy0, d3d ? std::max(0, cp->dr.zoffset) : 0};
        b.dstOffsets[1] = {cp->dr.xoffset + cp->dr.width, dy1,
                           d3d ? std::max(0, cp->dr.zoffset) + std::max(1, cp->dr.depth) : 1};
        const VkFilter flt = (blit_aspect == VK_IMAGE_ASPECT_COLOR_BIT && (cp->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT))
            ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        vkCmdBlitImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, flt);
    }
    dst->uploaded = true;
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_buf(VkCommandBuffer cmd, const p_clear_buf *cb) {
    if (!cb->size) return nullptr;
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    const uint64_t fill_sz = cb->size & ~uint64_t(3);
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
    vkCmdClearColorImage(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &val, 1, &range);
    ct->uploaded = true;
    return nullptr;
}

const char *VulkanNvnEngine::cb_dispatch(VkCommandBuffer cmd, const p_dispatch *dp) {
    flush_pending_ub_updates(cmd);
    end_render_pass(cmd);
    const auto it = programs_.find(bound_cs_program_);
    if (it == programs_.end() || !it->second.compute_pipeline || !it->second.cs_layout) return nullptr;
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
    prepare_textures_for_layout(cmd, *it->second.cs_layout, false);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, it->second.compute_pipeline);
    const char *berr = bind_descriptors_for_layout(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, *it->second.cs_layout, it->second);
    dispatch_ind_buf_ = VK_NULL_HANDLE;
    dispatch_ind_off_ = 0;
    if (berr) return berr;
    if (dp->ind) {
        if (ind_args.buffer && ind_args.available >= 12) vkCmdDispatchIndirect(cmd, ind_args.buffer, ind_args.offset);
    } else if (dp->x > 0 && dp->y > 0 && dp->z > 0) {
        vkCmdDispatch(cmd, static_cast<uint32_t>(dp->x), static_cast<uint32_t>(dp->y), static_cast<uint32_t>(dp->z));
    }
    VkMemoryBarrier csmb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    csmb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    csmb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                         VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         0, 1, &csmb, 0, nullptr, 0, nullptr);
    ++stats_.dispatches;
    return nullptr;
}

const char *VulkanNvnEngine::cb_barrier(VkCommandBuffer cmd, int32_t) {
    end_render_pass(cmd);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
    return nullptr;
}

const char *VulkanNvnEngine::cb_signal_event(VkCommandBuffer cmd, uint64_t addr, uint32_t mode, uint32_t val) {
    // Signal NVN events in GPU command order via vkCmdUpdateBuffer into the host-imported pool
    // so CPU threads waiting on ink-map T2B readbacks never observe the event before the copy finishes.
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
            return nullptr;
        }
    }
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, 4);
    if (!backing) return nullptr;
    auto bytes = horizon_.arena.writable(backing, 4);
    if (bytes.size() != 4) return nullptr;
    uint32_t cur = 0;
    std::memcpy(&cur, bytes.data(), 4);
    const uint32_t next = (mode == NVN_EVENT_SIGNAL_MODE_ADD) ? (cur + val) : val;
    std::memcpy(bytes.data(), &next, 4);
    return nullptr;
}

const char *VulkanNvnEngine::cb_reset_counter(VkCommandBuffer cmd, uint64_t type) {
    if (type == NVN_COUNTER_TYPE_SAMPLES_PASSED) {
        occ_enabled_ = true;
        if (occ_active_ && active_slot_ && active_slot_->occ_pool) {
            vkCmdEndQuery(cmd, active_slot_->occ_pool, occ_cur_query_);
            occ_active_ = false;
        }
        occ_pending_queries_.clear();
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_report_counter(VkCommandBuffer cmd, uint64_t type, uint64_t addr) {
    const uint64_t ts = host_cntvct();
    if (type == NVN_COUNTER_TYPE_SAMPLES_PASSED && cmd && active_slot_ && active_slot_->occ_pool) {
        ++acc_occ_reports_;
        occ_enabled_ = true;
        end_render_pass(cmd); // closes any active occlusion query and appends to occ_pending_queries_
        pc_nvn_buffer dst{};
        resolve_guest_buffer(addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
        if (dst.buffer && dst.available >= sizeof(NVNcounterData) && (dst.offset % 4 == 0)) {
            if (!occ_pending_queries_.empty()) {
                const uint32_t q = occ_pending_queries_.back();
                vkCmdCopyQueryPoolResults(cmd, active_slot_->occ_pool, q, 1, dst.buffer, dst.offset,
                                          sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                occ_pending_queries_.clear();
            } else {
                const uint64_t zero = 0;
                vkCmdUpdateBuffer(cmd, dst.buffer, dst.offset, sizeof(uint64_t), &zero);
            }
            vkCmdUpdateBuffer(cmd, dst.buffer, dst.offset + sizeof(uint64_t), sizeof(uint64_t), &ts);
            VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            post.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                                 0, 1, &post, 0, nullptr, 0, nullptr);
            return nullptr;
        }
    }
    // Timestamp reports (0 and 0x10) write counter=0; other counters write 1.
    const uint64_t counter = (type == 0 || type == 0x10) ? 0ull : 1ull;
    const NVNcounterData cd{counter, ts};
    if (cmd) {
        pc_nvn_buffer dst{};
        resolve_guest_buffer(addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
        if (dst.buffer && dst.available >= sizeof(cd) && (dst.offset % 4 == 0)) {
            end_render_pass(cmd);
            vkCmdUpdateBuffer(cmd, dst.buffer, dst.offset, sizeof(cd), &cd);
            VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            post.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &post, 0, nullptr, 0, nullptr);
            return nullptr;
        }
    }
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, sizeof(NVNcounterData));
    if (!backing) return nullptr;
    auto bytes = horizon_.arena.writable(backing, sizeof(NVNcounterData));
    if (bytes.size() != sizeof(NVNcounterData)) return nullptr;
    std::memcpy(bytes.data(), &cd, sizeof cd);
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
    ++stats_.draws;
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

uint64_t VulkanNvnEngine::submit_commands(uint64_t, uint32_t origin_mode, std::span<const uint8_t> stream) {
    std::lock_guard lock(mutex_);
    auto &slot = frames_[current_frame_];
    vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait frame slot fence", &device_lost_);
    if (slot.ts_written && slot.ts_pool && timestamp_period_ns_ > 0.0f) {
        uint64_t ts[2]{};
        if (vkGetQueryPoolResults(device_, slot.ts_pool, 0, 2, sizeof ts, ts, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] >= ts[0]) {
            acc_gpu_ms_ += double(ts[1] - ts[0]) * double(timestamp_period_ns_) * 1e-6;
        }
        slot.ts_written = false;
    }
    if (slot.fence_ticket > completed_ticket_) completed_ticket_ = slot.fence_ticket;
    vk_check(vkResetFences(device_, 1, &slot.fence), "reset frame slot fence", &device_lost_);
    vk_check(vkResetCommandBuffer(slot.cmd, 0), "reset frame command buffer", &device_lost_);
    vk_check(vkResetDescriptorPool(device_, slot.desc_pool, 0), "reset frame descriptor pool", &device_lost_);
    for (VkDescriptorPool p : slot.overflow_desc_pools) vkDestroyDescriptorPool(device_, p, nullptr);
    slot.overflow_desc_pools.clear();
    slot.descriptor_cache.clear();
    slot.support_buf = VK_NULL_HANDLE;
    slot.support_off = 0;
    slot.cached_c0 = {};
    slot.cached_c2 = {};
    slot.cached_cbsize = {};
    slot.staging_cursor = 0;
    pending_ub_updates_.clear();
    pending_ub_data_.clear();
    ub_updates_by_page_.clear();
    ub_snap_cache_.clear();
    pending_unflushed_ubs_ = 0;
    for (auto &ob : slot.overflow_staging) destroy_buffer(ob);
    slot.overflow_staging.clear();
    slot.overflow_staging_cursor = 0;
    ++submit_epoch_;

    active_slot_ = &slot;
    current_origin_ = origin_mode;
    in_render_pass_ = false;
    last_bound_pipe_ = VK_NULL_HANDLE;
    dyn_valid_ = false;
    dyn_vp_dirty_ = true;

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "vkBeginCommandBuffer", &device_lost_);
    slot.occ_next = 0;
    occ_active_ = false;
    occ_pending_queries_.clear();
    if (slot.occ_pool)
        vkCmdResetQueryPool(slot.cmd, slot.occ_pool, 0, OccQueriesPerSlot);
    if (slot.ts_pool) {
        vkCmdResetQueryPool(slot.cmd, slot.ts_pool, 0, 2);
        vkCmdWriteTimestamp(slot.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, slot.ts_pool, 0);
    }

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

    const auto t_rec0 = std::chrono::steady_clock::now();
    const char *replay_err = pc_nvn_replay(slot.cmd, stream.data(), stream.size(), active_rt_extent_, &rs);
    flush_pending_ub_updates(slot.cmd);
    end_render_pass(slot.cmd);
    acc_rec_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rec0).count();
    ++acc_submits_;
    if (slot.ts_pool) {
        vkCmdWriteTimestamp(slot.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slot.ts_pool, 1);
        slot.ts_written = true;
    }
    // Ensure all GPU writes (T2B readbacks, compute SSBOs, event/counter updates) are visible to CPU on fence signal.
    {
        VkMemoryBarrier host_vis{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host_vis.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        host_vis.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(slot.cmd,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &host_vis, 0, nullptr, 0, nullptr);
    }
    active_slot_ = nullptr;
    if (replay_err) {
        vkEndCommandBuffer(slot.cmd);
        throw std::runtime_error(std::string("[RED] Vulkan NVN replay error: ") + replay_err);
    }

    vk_check(vkEndCommandBuffer(slot.cmd), "vkEndCommandBuffer", &device_lost_);

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &slot.cmd;
    vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "vkQueueSubmit", &device_lost_);

    const uint64_t ticket = next_ticket_++;
    slot.fence_ticket = ticket;
    current_frame_ = (current_frame_ + 1) % FramesInFlight;
    ++stats_.submissions;
    return ticket;
}

void VulkanNvnEngine::flush_queue(uint64_t) {
    // Submissions are already flushed to VkQueue asynchronously on SubmitCommands.
}

void VulkanNvnEngine::finish_queue(uint64_t) {
    std::lock_guard lock(mutex_);
    if (!device_) return;
    vk_check(vkQueueWaitIdle(queue_), "vkQueueWaitIdle", &device_lost_);
    for (const auto &slot : frames_)
        if (slot.fence_ticket > completed_ticket_) completed_ticket_ = slot.fence_ticket;
}

uint32_t VulkanNvnEngine::wait_fence(uint64_t fence_ticket, uint64_t timeout_ns) {
    std::lock_guard lock(mutex_);
    if (!fence_ticket || fence_ticket <= completed_ticket_)
        return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
    for (const auto &slot : frames_) {
        if (slot.fence_ticket == fence_ticket) {
            const VkResult res = vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, timeout_ns);
            if (res == VK_SUCCESS) {
                if (fence_ticket > completed_ticket_) completed_ticket_ = fence_ticket;
                return NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED;
            }
            if (res == VK_TIMEOUT) return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
            if (res == VK_ERROR_DEVICE_LOST) device_lost_ = true;
            return NVN_SYNC_WAIT_RESULT_FAILED;
        }
    }
    return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
}

void VulkanNvnEngine::present_texture(uint64_t, uint64_t, const pc_aot::NvnTexture &texture,
                                      int32_t interval, const NVNrectangle &crop) {
    std::lock_guard lock(mutex_);
    auto *src = get_or_create_texture(texture, false, nullptr);
    const int32_t src_w = crop.width > 0 ? crop.width : static_cast<int32_t>(texture.state.description.width);
    const int32_t src_h = crop.height > 0 ? crop.height : static_cast<int32_t>(texture.state.description.height);

#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
    const bool has_win = mac_window_ != nullptr;
#else
    const bool has_win = glfw_window_ != nullptr;
#endif
    if (has_win && swapchain_ && src) {
        uint32_t fb_w = 0, fb_h = 0;
#ifdef INKYPAINT_PC_MAC_WINDOW
        pc_aot::NpadLiveState dummy_pad{};
        mac_window_->poll_input(dummy_pad);
        mac_window_->framebuffer_size(fb_w, fb_h);
#else
        glfwPollEvents();
        int iw = 0, ih = 0;
        glfwGetFramebufferSize(glfw_window_, &iw, &ih);
        fb_w = static_cast<uint32_t>(std::max(0, iw));
        fb_h = static_cast<uint32_t>(std::max(0, ih));
#endif
        if (fb_w > 0 && fb_h > 0 &&
            (fb_w != swapchain_extent_.width || fb_h != swapchain_extent_.height)) {
            recreate_swapchain(fb_w, fb_h);
        }
        uint32_t img_idx = 0;
        const VkResult acq = vkAcquireNextImageKHR(device_, swapchain_, 100'000'000, acquire_sem_, VK_NULL_HANDLE, &img_idx);
        if (acq == VK_SUCCESS || acq == VK_SUBOPTIMAL_KHR) {
            auto &slot = frames_[current_frame_];
            vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait present slot");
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
            blit.srcOffsets[0] = {crop.x, crop.y, 0};
            blit.srcOffsets[1] = {crop.x + src_w, crop.y + src_h, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {static_cast<int32_t>(swapchain_extent_.width),
                                  static_cast<int32_t>(swapchain_extent_.height), 1};
            vkCmdBlitImage(slot.cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           swapchain_images_[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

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
            si.pWaitSemaphores = &acquire_sem_;
            si.pWaitDstStageMask = &wait_stage;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &slot.cmd;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &present_sem_;
            vk_check(vkQueueSubmit(queue_, 1, &si, slot.fence), "submit present");

            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &present_sem_;
            pi.swapchainCount = 1;
            pi.pSwapchains = &swapchain_;
            pi.pImageIndices = &img_idx;
            const VkResult pr = vkQueuePresentKHR(queue_, &pi);
            if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR)
                recreate_swapchain(swapchain_extent_.width, swapchain_extent_.height);
            current_frame_ = (current_frame_ + 1) % FramesInFlight;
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

    // Lock-step 60 fps pacer (disabled when interval <= 0 or target_fps == 0).
    const auto now = std::chrono::steady_clock::now();
    if (last_present_.time_since_epoch().count() != 0) {
        if (config_.target_fps > 0 && interval > 0) {
            const auto period = std::chrono::nanoseconds(
                (1'000'000'000LL * static_cast<int64_t>(interval)) / config_.target_fps);
            const auto target = last_present_ + period;
            if (target > now) std::this_thread::sleep_until(target);
        }
        const auto after = std::chrono::steady_clock::now();
        stats_.last_frame_ms = std::chrono::duration<double, std::milli>(after - last_present_).count();
        last_present_ = after;
    } else {
        last_present_ = now;
    }
    ++stats_.presents;
    const bool want_dump = !dump_frame_path_.empty() && src && src_w > 0 && src_h > 0 &&
        (stats_.presents == 2000 || stats_.presents == 2300 || stats_.presents == 2600 ||
         stats_.presents == 2900);
    if (want_dump) {
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(src_w) * static_cast<VkDeviceSize>(src_h) * 4;
        if (readback_.size < bytes) {
            destroy_buffer(readback_);
            readback_ = create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
        }
        auto &slot = frames_[current_frame_];
        vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait dump slot");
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
                  << ", frame_ms=" << stats_.last_frame_ms
                  << ", gpu_ms=" << avg_gpu
                  << ", rec_ms=" << avg_rec
                  << ", passes=" << avg_pass
                  << ", ubs=" << avg_ub
                  << ", occ=" << acc_occ_reports_
                  << ")\n";
        acc_gpu_ms_ = 0.0;
        acc_rec_ms_ = 0.0;
        acc_submits_ = 0;
        acc_passes_ = 0;
        acc_ub_updates_ = 0;
        acc_occ_reports_ = 0;
    }
}

bool VulkanNvnEngine::poll_input(pc_aot::NpadLiveState &out) {
#ifdef INKYPAINT_PC_WINDOW
#ifdef INKYPAINT_PC_MAC_WINDOW
    if (!mac_window_) return false;
    mac_window_->poll_input(out);
    return true;
#else
    if (!glfw_window_) return false;
    glfwPollEvents();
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
    if (key(GLFW_KEY_ENTER)) b |= (1ull << 10);                          // Plus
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
    out = {b, lx, ly, rx, ry};
    return true;
#endif
#else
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
    std::lock_guard lock(mutex_);
    if (last_frame_rgba_.empty()) return false;
    rgba_out = last_frame_rgba_;
    w_out = last_frame_w_;
    h_out = last_frame_h_;
    return true;
}

#ifdef INKYPAINT_PC_WINDOW
void VulkanNvnEngine::init_window_swapchain() {
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vk_check(vkCreateSemaphore(device_, &si, nullptr, &acquire_sem_), "create acquire sem");
    vk_check(vkCreateSemaphore(device_, &si, nullptr, &present_sem_), "create present sem");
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
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = replacement;

    uint32_t icount = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &icount, nullptr);
    swapchain_images_.resize(icount);
    vkGetSwapchainImagesKHR(device_, swapchain_, &icount, swapchain_images_.data());
}

void VulkanNvnEngine::destroy_swapchain() {
    if (swapchain_ && device_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    swapchain_images_.clear();
}
#endif

} // namespace nvk
