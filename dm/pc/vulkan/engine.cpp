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
            max_vertex_bindings_ = std::min<uint32_t>(props.limits.maxVertexInputBindings, 16);
            enabled_dev_exts.clear();
#ifdef INKYPAINT_PC_WINDOW
            if (surface_) enabled_dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
#endif
            if (has_ext("VK_KHR_portability_subset")) enabled_dev_exts.push_back("VK_KHR_portability_subset");
            if (has_ext(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME))
                enabled_dev_exts.push_back(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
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
    vk_check(vkCreateDevice(gpu_, &dci, nullptr, &device_), "vkCreateDevice");
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    shader_lib_.init(gpu_, device_, config_.shader_dir, config_.pipeline_cache_path);
    sampler_cache_.init(device_, max_anisotropy_, supports_anisotropy_);

    dummy_ubo_ = create_buffer(4096, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);
    std::memset(dummy_ubo_.mapped, 0, 4096);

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

        slot.desc_pool = create_descriptor_pool();

        slot.staging = create_buffer(StagingRingBytes,
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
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
            if (tex.view) vkDestroyImageView(device_, tex.view, nullptr);
            if (tex.image) vkDestroyImage(device_, tex.image, nullptr);
            if (tex.memory) vkFreeMemory(device_, tex.memory, nullptr);
        }
        for (auto &[addr, pool] : pools_by_storage_) destroy_buffer(pool.gpu);
        for (auto &slot : frames_) {
            destroy_buffer(slot.staging);
            for (VkDescriptorPool p : slot.overflow_desc_pools) vkDestroyDescriptorPool(device_, p, nullptr);
            slot.overflow_desc_pools.clear();
            if (slot.desc_pool) vkDestroyDescriptorPool(device_, slot.desc_pool, nullptr);
            if (slot.fence) vkDestroyFence(device_, slot.fence, nullptr);
            if (slot.cmd_pool) vkDestroyCommandPool(device_, slot.cmd_pool, nullptr);
        }
        if (dummy_texture_.view) vkDestroyImageView(device_, dummy_texture_.view, nullptr);
        if (dummy_texture_.image) vkDestroyImage(device_, dummy_texture_.image, nullptr);
        if (dummy_texture_.memory) vkFreeMemory(device_, dummy_texture_.memory, nullptr);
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
    if (buf.mapped && buf.memory) vkUnmapMemory(device_, buf.memory);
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
    const VkDeviceSize aligned = (slot.staging_cursor + align - 1) & ~(align - 1);
    if (aligned + bytes > slot.staging.size) return false;
    out_buf = slot.staging.buffer;
    out_off = aligned;
    out_ptr = static_cast<uint8_t *>(slot.staging.mapped) + aligned;
    slot.staging_cursor = aligned + bytes;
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
    entry.gpu = create_buffer(size, usage,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true);

    const auto src = horizon_.arena.readable_prefix(storage_addr, size);
    if (src.size() == size) std::memcpy(entry.gpu.mapped, src.data(), size);

    pools_by_storage_.emplace(storage_addr, entry);
    pool_guest_to_storage_.emplace(pool_guest_addr, storage_addr);
}

void VulkanNvnEngine::on_memory_pool_finalize(uint64_t pool_guest_addr) {
    std::lock_guard lock(mutex_);
    const auto map_it = pool_guest_to_storage_.find(pool_guest_addr);
    if (map_it == pool_guest_to_storage_.end()) return;
    if (const auto it = pools_by_storage_.find(map_it->second); it != pools_by_storage_.end()) {
        vkDeviceWaitIdle(device_);
        destroy_buffer(it->second.gpu);
        pools_by_storage_.erase(it);
    }
    pool_guest_to_storage_.erase(map_it);
}

void VulkanNvnEngine::on_memory_pool_flush(uint64_t storage_addr, uint64_t size) {
    if (!size) return;
    std::lock_guard lock(mutex_);
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(storage_addr, size);
    const uint64_t addr = backing ? backing : storage_addr;
    const auto next = pools_by_storage_.upper_bound(addr);
    if (next == pools_by_storage_.begin()) return;
    auto &pool = std::prev(next)->second;
    if (addr < pool.storage_addr || addr - pool.storage_addr > pool.size) return;
    const uint64_t off = addr - pool.storage_addr;
    const uint64_t len = std::min(size, pool.size - off);
    const auto src = horizon_.arena.readable_prefix(addr, len);
    if (src.size() == len)
        std::memcpy(static_cast<uint8_t *>(pool.gpu.mapped) + off, src.data(), len);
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
    if (addr < pool.storage_addr || addr - pool.storage_addr > pool.size) return;
    const uint64_t off = addr - pool.storage_addr;
    const uint64_t len = std::min(size, pool.size - off);
    auto dst = horizon_.arena.writable(addr, len);
    if (dst.size() == len)
        std::memcpy(dst.data(), static_cast<const uint8_t *>(pool.gpu.mapped) + off, len);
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

void VulkanNvnEngine::resolve_guest_buffer(uint64_t addr, VkBufferUsageFlags, pc_nvn_buffer *out) {
    *out = {};
    if (!addr) return;
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, 1);
    const uint64_t phys = backing ? backing : addr;
    const auto next = pools_by_storage_.upper_bound(phys);
    if (next == pools_by_storage_.begin()) return;
    auto &pool = std::prev(next)->second;
    if (phys < pool.storage_addr || phys >= pool.storage_addr + pool.size) return;
    const uint64_t off = phys - pool.storage_addr;
    const uint64_t avail = pool.size - off;
    // Sync CPU-accessible pools at most once per submission unless the guest manages coherence via FlushMappedRange.
    if (!(pool.flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) &&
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
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = tex.layout;
    b.newLayout = new_layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = tex.image;
    b.subresourceRange = {tex.aspect, 0, tex.levels, 0, tex.layers};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &b);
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
        ct.aspect = (fmt.depth || fmt.stencil)
            ? ((fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (fmt.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u))
            : VK_IMAGE_ASPECT_COLOR_BIT;
        ct.width = d.width;
        ct.height = d.height;
        ct.depth = d.target == NVN_TEXTURE_TARGET_3D ? std::max(d.depth, 1u) : 1u;
        ct.levels = std::max(d.levels, 1u);
        ct.layers = std::max<uint32_t>(tex.layout.layers, 1u);
        ct.nvn_format = d.format;
        ct.guest_address = tex.address;
        ct.serial = tex.serial;

        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = nvn_target_to_image_type(d.target);
        ii.format = ct.vk_format;
        ii.extent = {ct.width, ct.height, ct.depth};
        ii.mipLevels = ct.levels;
        ii.arrayLayers = ct.layers;
        ii.samples = sample_count(d.samples);
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (fmt.depth || fmt.stencil) ii.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        else if (!is_astc && fmt.block_w == 1 && fmt.block_h == 1) ii.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (d.target == NVN_TEXTURE_TARGET_CUBEMAP || d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY)
            ii.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;

        vk_check(vkCreateImage(device_, &ii, nullptr, &ct.image), "vkCreateImage", &device_lost_);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device_, ct.image, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vk_check(vkAllocateMemory(device_, &ai, nullptr, &ct.memory), "vkAllocateMemory image", &device_lost_);
        vk_check(vkBindImageMemory(device_, ct.image, ct.memory, 0), "vkBindImageMemory", &device_lost_);

        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = ct.image;
        vi.viewType = nvn_target_to_view_type(d.target);
        vi.format = ct.vk_format;
        vi.subresourceRange = {fmt.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : ct.aspect, 0, ct.levels, 0, ct.layers};
        vk_check(vkCreateImageView(device_, &vi, nullptr, &ct.view), "vkCreateImageView", &device_lost_);

        it = textures_.emplace(key, ct).first;
    }

    auto &ct = it->second;
    if (upload_from_guest && !ct.uploaded && tex.address && active_slot_ && cmd &&
        (fmt.kind == FmtKind::Exact || is_astc) && !fmt.depth && !fmt.stencil) {
        const size_t row_bytes = size_t((ct.width + fmt.block_w - 1) / fmt.block_w) * fmt.bytes;
        const size_t rows = (ct.height + fmt.block_h - 1) / fmt.block_h;
        const size_t raw_img_bytes = row_bytes * rows;
        const size_t upload_bytes = astc_sw_decode ? size_t(ct.width) * ct.height * 4 : raw_img_bytes;
        std::vector<uint8_t> guest_raw(tex.layout.size);
        if (tex.layout.size && horizon_.virtual_memory.download(horizon_.arena, tex.address, guest_raw)) {
            VkBuffer stg_buf = VK_NULL_HANDLE;
            VkDeviceSize stg_off = 0;
            uint8_t *stg_ptr = nullptr;
            if (allocate_staging(*active_slot_, upload_bytes, 16, stg_buf, stg_off, stg_ptr)) {
                const bool linear = (d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
                std::vector<uint8_t> astc_linear;
                uint8_t *deswz_dst = astc_sw_decode ? (astc_linear.resize(raw_img_bytes), astc_linear.data()) : stg_ptr;
                bool ok = false;
                if (linear) {
                    const size_t pitch = tex.layout.layer_size / std::max(ct.height, 1u);
                    if (pitch >= row_bytes && pitch * rows <= guest_raw.size()) {
                        for (size_t y = 0; y < rows; ++y)
                            std::memcpy(deswz_dst + y * row_bytes, guest_raw.data() + y * pitch, row_bytes);
                        ok = true;
                    }
                } else {
                    ok = (nvn_deswizzle(&d, 0, 0, guest_raw.data(), deswz_dst, row_bytes) == 0);
                }
                if (ok && astc_sw_decode) {
                    ok = decode_astc_image_2d(astc_linear, ct.width, ct.height,
                                              fmt.block_w, fmt.block_h, astc_srgb,
                                              {stg_ptr, upload_bytes});
                }
                if (ok) {
                    end_render_pass(cmd);
                    transition_image(cmd, ct, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                    VkBufferImageCopy region{};
                    region.bufferOffset = stg_off;
                    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    region.imageExtent = {ct.width, ct.height, 1};
                    vkCmdCopyBufferToImage(cmd, stg_buf, ct.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                    transition_image(cmd, ct, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    ct.uploaded = true;
                }
            }
        }
    }
    return &ct;
}

VkRenderPass VulkanNvnEngine::get_or_create_render_pass(const RenderPassKey &key) {
    if (const auto it = render_passes_.find(key); it != render_passes_.end()) return it->second;
    std::array<VkAttachmentDescription, 9> descs{};
    std::array<VkAttachmentReference, 8> color_refs{};
    uint32_t total = 0;
    for (uint32_t i = 0; i < key.color_count; ++i) {
        auto &a = descs[total];
        a.format = key.color_formats[i];
        a.samples = sample_count(key.samples);
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color_refs[i] = {total, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        ++total;
    }
    VkAttachmentReference depth_ref{};
    const bool has_depth = key.depth_format != VK_FORMAT_UNDEFINED;
    if (has_depth) {
        auto &a = descs[total];
        a.format = key.depth_format;
        a.samples = sample_count(key.samples);
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        a.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_ref = {total, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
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
    rp_key.samples = 1;
    for (uint32_t i = 0; i < active_color_count_; ++i) {
        auto *ct = active_color_[i];
        transition_image(cmd, *ct, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        rp_key.color_formats[i] = ct->vk_format;
        fb_key.views[fb_key.count++] = ct->view;
    }
    if (active_depth_) {
        transition_image(cmd, *active_depth_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        rp_key.depth_format = active_depth_->vk_format;
        fb_key.views[fb_key.count++] = active_depth_->view;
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
    in_render_pass_ = true;
    apply_viewport_and_scissor(cmd);
    return nullptr;
}

void VulkanNvnEngine::end_render_pass(VkCommandBuffer cmd) {
    if (!in_render_pass_) return;
    vkCmdEndRenderPass(cmd);
    in_render_pass_ = false;
}

void VulkanNvnEngine::apply_viewport_and_scissor(VkCommandBuffer cmd) {
    const float w = vp_custom_ ? vp_w_ : static_cast<float>(active_rt_extent_.width);
    const float h = vp_custom_ ? vp_h_ : static_cast<float>(active_rt_extent_.height);
    const float x = vp_custom_ ? vp_x_ : 0.0f;
    const float y = vp_custom_ ? vp_y_ : 0.0f;
    VkViewport vp{};
    if (current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        // Vulkan 1.1 negative viewport height matches NVN lower-left origin natively.
        vp = {x, static_cast<float>(active_rt_extent_.height) - y, w, -h, depth_near_, depth_far_};
    } else {
        vp = {x, y, w, h, depth_near_, depth_far_};
    }
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D sc = scissor_custom_ ? scissor_ : VkRect2D{{0, 0}, active_rt_extent_};
    if (scissor_custom_ && current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT) {
        const int32_t flipped_y = static_cast<int32_t>(active_rt_extent_.height) - sc.offset.y - static_cast<int32_t>(sc.extent.height);
        sc.offset.y = std::max(0, flipped_y);
    }
    vkCmdSetScissor(cmd, 0, 1, &sc);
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
    std::vector<ResolvedWrite> writes;
    writes.reserve(layout.bindings.size());

    auto read_guest_ubo_u32 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint32_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        const auto &ub = bound_ubos_[stage][ubo_slot];
        if (!ub.addr || byte_off + 4 > ub.size) return 0;
        uint32_t val = 0;
        std::array<uint8_t, 4> bytes{};
        if (horizon_.virtual_memory.download(horizon_.arena, ub.addr + byte_off, bytes))
            std::memcpy(&val, bytes.data(), 4);
        return val;
    };

    auto read_guest_ubo_u64 = [&](uint32_t stage, int32_t ubo_slot, uint32_t byte_off) -> uint64_t {
        if (ubo_slot < 0 || ubo_slot >= 16) return 0;
        const auto &ub = bound_ubos_[stage][ubo_slot];
        if (!ub.addr || byte_off + 8 > ub.size) return 0;
        uint64_t val = 0;
        std::array<uint8_t, 8> bytes{};
        if (horizon_.virtual_memory.download(horizon_.arena, ub.addr + byte_off, bytes))
            std::memcpy(&val, bytes.data(), 8);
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
                // Build NVN driver c[0] segment in staging ring (SSBO tables + point size).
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
                    const float max_pt = 64.0f;
                    std::memcpy(ptr + DMSH_C0_POINT_SIZE, &max_pt, 4);
                    rw.buf = {sb, so, DMSH_DRV_SIZE};
                    sig = fnv1a(ptr, DMSH_DRV_SIZE, sig);
                } else {
                    rw.buf = {dummy_ubo_.buffer, 0, DMSH_DRV_SIZE};
                }
            } else if (b.kind == BindingKind::CbufDriver1) {
                const auto *sh = stage_shader(stage);
                if (sh && sh->c1_buffer) {
                    rw.buf = {sh->c1_buffer, 0, std::max<VkDeviceSize>(sh->c1_bytes.size(), 256)};
                } else {
                    rw.buf = {dummy_ubo_.buffer, 0, 4096};
                }
                sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
            } else if (b.kind == BindingKind::CbufDriver2) {
                // Build NVN driver c[2] handle tables (combined, images, separate textures & samplers).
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
                    rw.buf = {sb, so, DMSH_DRV_SIZE};
                    sig = fnv1a(ptr, DMSH_DRV_SIZE, sig);
                } else {
                    rw.buf = {dummy_ubo_.buffer, 0, DMSH_DRV_SIZE};
                }
            } else if (b.kind == BindingKind::CbufSupport) {
                rw.buf = {dummy_ubo_.buffer, 0, 4096};
                sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
            } else if (b.kind == BindingKind::SbufBindlessUbo) {
                const uint64_t addr = read_guest_ubo_u64(stage, b.slot, b.byte_offset);
                pc_nvn_buffer resolved{};
                if (addr) resolve_guest_buffer(addr, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &resolved);
                if (resolved.buffer) rw.buf = {resolved.buffer, resolved.offset, resolved.available};
                else rw.buf = {dummy_ubo_.buffer, 0, 4096};
                sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
            } else {
                const bool use_ubo_table = is_ubo || b.kind == BindingKind::SbufCsUbo;
                const auto &table = use_ubo_table ? bound_ubos_[stage] : bound_ssbos_[stage];
                const int32_t idx = (b.kind == BindingKind::CbufGame || b.kind == BindingKind::SbufSlot ||
                                     b.kind == BindingKind::SbufCsUbo)
                    ? b.slot : static_cast<int32_t>(b.binding);
                const auto slot_binding = (idx >= 0 && idx < static_cast<int32_t>(table.size()))
                    ? table[idx] : BufferBinding{};
                pc_nvn_buffer resolved{};
                if (slot_binding.addr && slot_binding.size)
                    resolve_guest_buffer(slot_binding.addr,
                                         is_ubo ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                         &resolved);
                if (resolved.buffer) {
                    rw.buf = {resolved.buffer, resolved.offset, std::min<VkDeviceSize>(slot_binding.size, resolved.available)};
                } else {
                    rw.buf = {dummy_ubo_.buffer, 0, 4096};
                }
                sig = fnv1a(&rw.buf, sizeof rw.buf, sig);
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
                        if (auto *ct = get_or_create_texture(tit->second.texture, true, cmd)) {
                            view = ct->view;
                            img_layout = ct->layout == VK_IMAGE_LAYOUT_UNDEFINED
                                ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : ct->layout;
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
        writes.push_back(rw);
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
        std::vector<VkWriteDescriptorSet> vk_writes;
        vk_writes.reserve(writes.size());
        for (const auto &rw : writes) {
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = dset;
            w.dstBinding = rw.b->binding;
            w.descriptorCount = 1;
            w.descriptorType = rw.b->type;
            if (rw.b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || rw.b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                w.pBufferInfo = &rw.buf;
            else
                w.pImageInfo = &rw.img;
            vk_writes.push_back(w);
        }
        vkUpdateDescriptorSets(device_, static_cast<uint32_t>(vk_writes.size()), vk_writes.data(), 0, nullptr);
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

    PipelineKey key{};
    std::memset(&key, 0, sizeof key);
    key.program_id = prog.serial;
    key.render_pass_hash = active_render_pass_hash_;
    key.primitive = primitive;
    key.color_attachments = active_color_count_;
    key.has_depth = active_depth_ ? 1u : 0u;
    key.y_flip = current_origin_ == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT ? 1u : 0u;
    key.prim_restart = ps->prim_restart_enable;
    key.depth_clamp = ps->depth_clamp_enable;
    key.rasterizer_discard = ps->rasterizer_discard;
    key.patch_size = static_cast<uint32_t>(ps->patch_size);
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
            supports_fill_non_solid_, &pipe);
        if (err) return err;
        graphics_pipelines_.emplace(key, pipe);
        ++stats_.pipelines_compiled;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    apply_viewport_and_scissor(cmd);
    vkCmdSetBlendConstants(cmd, ps->blend_color);
    vkCmdSetDepthBias(cmd, ps->depth_bias_units, ps->depth_bias_clamp, ps->depth_bias_factor);
    vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_BIT, ps->stencil_compare_mask[0]);
    vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_BACK_BIT, ps->stencil_compare_mask[1]);
    vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_BIT, ps->stencil_write_mask[0]);
    vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_BACK_BIT, ps->stencil_write_mask[1]);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_BIT, ps->stencil_ref[0]);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_BACK_BIT, ps->stencil_ref[1]);
    vkCmdSetLineWidth(cmd, ps->line_width > 0.0f ? ps->line_width : 1.0f);

    if (const char *err = bind_descriptors_for_layout(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, *prog.gfx_layout, prog))
        return err;
    ++stats_.draws;
    return nullptr;
}

const char *VulkanNvnEngine::cb_set_rt(VkCommandBuffer cmd, const p_set_rt *rt,
                                       const uint8_t *snaps, size_t snap_bytes) {
    end_render_pass(cmd);
    active_color_ = {};
    active_color_count_ = 0;
    active_depth_ = nullptr;

    auto read_snap = [&](const tex_t *tag) -> CachedTexture * {
        const size_t idx = reinterpret_cast<uintptr_t>(tag);
        if (!idx || idx * 0x80 > snap_bytes) return nullptr;
        pc_aot::NvnTexture tex{};
        std::memcpy(&tex, snaps + (idx - 1) * 0x80, sizeof tex);
        return get_or_create_texture(tex, false, cmd);
    };

    for (int32_t i = 0; i < rt->n && i < 8; ++i) {
        if (auto *ct = read_snap(rt->color[i])) {
            active_color_[active_color_count_++] = ct;
            active_rt_extent_ = {ct->width, ct->height};
        }
    }
    if (rt->depth) {
        active_depth_ = read_snap(rt->depth);
        if (!active_color_count_ && active_depth_)
            active_rt_extent_ = {active_depth_->width, active_depth_->height};
    }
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
    rect.layerCount = 1;
    vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_ds(VkCommandBuffer cmd, const p_clear_ds *clear) {
    if (!active_depth_) return nullptr;
    if (const char *err = ensure_render_pass(cmd)) return err;
    VkImageAspectFlags aspect = 0;
    if (clear->depth_mask && (active_depth_->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (clear->stencil_mask && (active_depth_->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!aspect) return nullptr;
    VkClearAttachment att{};
    att.aspectMask = aspect;
    att.clearValue.depthStencil = {clear->depth, static_cast<uint32_t>(clear->stencil)};
    VkClearRect rect{};
    rect.rect = {{0, 0}, active_rt_extent_};
    rect.layerCount = 1;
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
        if (in_render_pass_) apply_viewport_and_scissor(cmd);
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_set_scissor(VkCommandBuffer cmd, const p_scissor *sc) {
    if (sc->w >= 0 && sc->h >= 0) {
        scissor_ = {{std::max(0, sc->x), std::max(0, sc->y)}, {static_cast<uint32_t>(sc->w), static_cast<uint32_t>(sc->h)}};
        scissor_custom_ = true;
        if (in_render_pass_) apply_viewport_and_scissor(cmd);
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_set_depth_range(VkCommandBuffer cmd, const p_depth_range *dr) {
    depth_near_ = dr->n;
    depth_far_ = dr->f;
    if (in_render_pass_) apply_viewport_and_scissor(cmd);
    return nullptr;
}

const char *VulkanNvnEngine::cb_update_ub(VkCommandBuffer cmd, uint64_t dst_addr, const void *data, uint64_t size) {
    if (!size) return nullptr;
    end_render_pass(cmd);
    pc_nvn_buffer dst{};
    resolve_guest_buffer(dst_addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!dst.buffer || size > dst.available) return nullptr;
    // Mirror into guest arena so CPU reads remain coherent.
    if (auto w = horizon_.arena.writable(dst_addr, size); w.size() == size)
        std::memcpy(w.data(), data, size);
    if (size <= 65536 && (dst.offset % 4 == 0) && (size % 4 == 0)) {
        vkCmdUpdateBuffer(cmd, dst.buffer, dst.offset, size, data);
    } else if (active_slot_) {
        VkBuffer stg_buf = VK_NULL_HANDLE;
        VkDeviceSize stg_off = 0;
        uint8_t *stg_ptr = nullptr;
        if (allocate_staging(*active_slot_, size, 16, stg_buf, stg_off, stg_ptr)) {
            std::memcpy(stg_ptr, data, size);
            VkBufferCopy copy{stg_off, dst.offset, size};
            vkCmdCopyBuffer(cmd, stg_buf, dst.buffer, 1, &copy);
        }
    }
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_b2b(VkCommandBuffer cmd, uint64_t src_addr, uint64_t dst_addr, uint64_t size) {
    if (!size) return nullptr;
    end_render_pass(cmd);
    pc_nvn_buffer src{}, dst{};
    resolve_guest_buffer(src_addr, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src);
    resolve_guest_buffer(dst_addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!src.buffer || !dst.buffer || size > src.available || size > dst.available) return nullptr;
    VkBufferCopy copy{src.offset, dst.offset, size};
    vkCmdCopyBuffer(cmd, src.buffer, dst.buffer, 1, &copy);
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
    VkBufferImageCopy region{};
    region.bufferOffset = src.offset;
    if (strides && strides->row > 0)
        region.bufferRowLength = static_cast<uint32_t>((strides->row / fmt.bytes) * fmt.block_w);
    region.imageSubresource = {ct->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT,
                               cp->has_view && cp->view.set_levels ? cp->view.base_level : 0u,
                               cp->has_view && cp->view.set_layers ? cp->view.min_layer : static_cast<uint32_t>(std::max(0, cp->r.zoffset)),
                               static_cast<uint32_t>(std::max(1, cp->r.depth))};
    region.imageOffset = {cp->r.xoffset, cp->r.yoffset, 0};
    region.imageExtent = {static_cast<uint32_t>(std::max(1, cp->r.width)),
                          static_cast<uint32_t>(std::max(1, cp->r.height)), 1};
    vkCmdCopyBufferToImage(cmd, src.buffer, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    ct->uploaded = true;
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_t2b(VkCommandBuffer cmd, const p_copy_b2t *cp,
                                         const void *tex_snap, const p_copy_strides *) {
    end_render_pass(cmd);
    pc_aot::NvnTexture tex{};
    std::memcpy(&tex, tex_snap, sizeof tex);
    auto *ct = get_or_create_texture(tex, false, cmd);
    if (!ct) return nullptr;
    pc_nvn_buffer dst{};
    resolve_guest_buffer(cp->src, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!dst.buffer) return nullptr;
    transition_image(cmd, *ct, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.bufferOffset = dst.offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,
                               cp->has_view && cp->view.set_levels ? cp->view.base_level : 0u,
                               cp->has_view && cp->view.set_layers ? cp->view.min_layer : 0u, 1};
    region.imageOffset = {cp->r.xoffset, cp->r.yoffset, 0};
    region.imageExtent = {static_cast<uint32_t>(std::max(1, cp->r.width)),
                          static_cast<uint32_t>(std::max(1, cp->r.height)), 1};
    vkCmdCopyImageToBuffer(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.buffer, 1, &region);
    return nullptr;
}

const char *VulkanNvnEngine::cb_copy_t2t(VkCommandBuffer cmd, const p_copy_t2t *cp,
                                         const void *src_snap, const void *dst_snap) {
    end_render_pass(cmd);
    pc_aot::NvnTexture st{}, dt{};
    std::memcpy(&st, src_snap, sizeof st);
    std::memcpy(&dt, dst_snap, sizeof dt);
    auto *src = get_or_create_texture(st, false, cmd);
    auto *dst = get_or_create_texture(dt, false, cmd);
    if (!src || !dst) return nullptr;
    transition_image(cmd, *src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition_image(cmd, *dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (cp->flags & DM_COPY_RESOLVE) {
        VkImageResolve r{};
        r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.extent = {std::min(src->width, dst->width), std::min(src->height, dst->height), 1};
        vkCmdResolveImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    } else if (cp->sr.width == cp->dr.width && cp->sr.height == cp->dr.height && src->vk_format == dst->vk_format) {
        VkImageCopy c{};
        c.srcSubresource = {src->aspect, cp->has_sv && cp->sv.set_levels ? cp->sv.base_level : 0u, 0, 1};
        c.srcOffset = {cp->sr.xoffset, cp->sr.yoffset, 0};
        c.dstSubresource = {dst->aspect, cp->has_dv && cp->dv.set_levels ? cp->dv.base_level : 0u, 0, 1};
        c.dstOffset = {cp->dr.xoffset, cp->dr.yoffset, 0};
        c.extent = {static_cast<uint32_t>(std::max(1, cp->sr.width)),
                    static_cast<uint32_t>(std::max(1, cp->sr.height)), 1};
        vkCmdCopyImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    } else {
        VkImageBlit b{};
        b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[0] = {cp->sr.xoffset, cp->sr.yoffset, 0};
        b.srcOffsets[1] = {cp->sr.xoffset + cp->sr.width, cp->sr.yoffset + cp->sr.height, 1};
        b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.dstOffsets[0] = {cp->dr.xoffset, cp->dr.yoffset, 0};
        b.dstOffsets[1] = {cp->dr.xoffset + cp->dr.width, cp->dr.yoffset + cp->dr.height, 1};
        vkCmdBlitImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                       (cp->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    }
    dst->uploaded = true;
    return nullptr;
}

const char *VulkanNvnEngine::cb_clear_buf(VkCommandBuffer cmd, const p_clear_buf *cb) {
    if (!cb->size) return nullptr;
    end_render_pass(cmd);
    pc_nvn_buffer dst{};
    resolve_guest_buffer(cb->addr, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst);
    if (!dst.buffer || cb->size > dst.available) return nullptr;
    vkCmdFillBuffer(cmd, dst.buffer, dst.offset, cb->size & ~uint64_t(3), cb->value);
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
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,
                                  ct_rec->has_view && ct_rec->view.set_levels ? ct_rec->view.base_level : 0u,
                                  1, 0, 1};
    vkCmdClearColorImage(cmd, ct->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &val, 1, &range);
    ct->uploaded = true;
    return nullptr;
}

const char *VulkanNvnEngine::cb_dispatch(VkCommandBuffer cmd, const p_dispatch *dp) {
    end_render_pass(cmd);
    const auto it = programs_.find(bound_cs_program_);
    if (it == programs_.end() || !it->second.compute_pipeline || !it->second.cs_layout) return nullptr;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, it->second.compute_pipeline);
    if (const char *err = bind_descriptors_for_layout(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, *it->second.cs_layout, it->second))
        return err;
    if (dp->ind) {
        pc_nvn_buffer args{};
        resolve_guest_buffer(dp->ind, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &args);
        if (args.buffer && args.available >= 12) vkCmdDispatchIndirect(cmd, args.buffer, args.offset);
    } else if (dp->x > 0 && dp->y > 0 && dp->z > 0) {
        vkCmdDispatch(cmd, static_cast<uint32_t>(dp->x), static_cast<uint32_t>(dp->y), static_cast<uint32_t>(dp->z));
    }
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

const char *VulkanNvnEngine::cb_signal_event(uint64_t addr, uint32_t mode, uint32_t val) {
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

const char *VulkanNvnEngine::cb_report_counter(uint64_t type, uint64_t addr) {
    const uint64_t backing = horizon_.virtual_memory.contiguous_backing(addr, sizeof(NVNcounterData));
    if (!backing) return nullptr;
    auto bytes = horizon_.arena.writable(backing, sizeof(NVNcounterData));
    if (bytes.size() != sizeof(NVNcounterData)) return nullptr;
    const NVNcounterData cd{(type & 0x80000000ull) ? (type & 0xffffffffu) : 1ull, host_cntvct()};
    std::memcpy(bytes.data(), &cd, sizeof cd);
    return nullptr;
}

uint64_t VulkanNvnEngine::submit_commands(uint64_t, uint32_t origin_mode, std::span<const uint8_t> stream) {
    std::lock_guard lock(mutex_);
    auto &slot = frames_[current_frame_];
    vk_check(vkWaitForFences(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX), "wait frame slot fence", &device_lost_);
    if (slot.fence_ticket > completed_ticket_) completed_ticket_ = slot.fence_ticket;
    vk_check(vkResetFences(device_, 1, &slot.fence), "reset frame slot fence", &device_lost_);
    vk_check(vkResetCommandBuffer(slot.cmd, 0), "reset frame command buffer", &device_lost_);
    vk_check(vkResetDescriptorPool(device_, slot.desc_pool, 0), "reset frame descriptor pool", &device_lost_);
    for (VkDescriptorPool p : slot.overflow_desc_pools) vkDestroyDescriptorPool(device_, p, nullptr);
    slot.overflow_desc_pools.clear();
    slot.descriptor_cache.clear();
    slot.staging_cursor = 0;
    ++submit_epoch_;

    active_slot_ = &slot;
    current_origin_ = origin_mode;
    in_render_pass_ = false;

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(slot.cmd, &bi), "vkBeginCommandBuffer", &device_lost_);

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
        if (st >= 0 && st < 6 && idx >= 0 && idx < 16) e.bound_ubos_[st][idx] = {a, sz};
        return nullptr;
    };
    rs.bind_ssbo = [](void *c, VkCommandBuffer, int32_t st, int32_t idx, uint64_t a, uint64_t sz) -> const char * {
        auto &e = *static_cast<VulkanNvnEngine *>(c);
        if (st >= 0 && st < 6 && idx >= 0 && idx < 16) e.bound_ssbos_[st][idx] = {a, sz};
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
        for (int32_t i = 0; i < count; ++i) {
            const int32_t slot_i = h->first + i;
            if (op == OP_BIND_TEX && slot_i >= 0 && slot_i < 256) e.bound_textures_[h->stage][slot_i] = vals[i];
            else if (op == OP_BIND_SAMP && slot_i >= 0 && slot_i < 128) e.bound_samplers_[h->stage][slot_i] = vals[i];
            else if (op == OP_BIND_IMG && slot_i >= 0 && slot_i < 16) e.bound_images_[h->stage][slot_i] = vals[i];
        }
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
    rs.signal_event = [](void *c, VkCommandBuffer, uint64_t a, uint32_t m, uint32_t v) {
        return static_cast<VulkanNvnEngine *>(c)->cb_signal_event(a, m, v);
    };
    rs.report_counter = [](void *c, VkCommandBuffer, uint64_t t, uint64_t a) {
        return static_cast<VulkanNvnEngine *>(c)->cb_report_counter(t, a);
    };

    const char *replay_err = pc_nvn_replay(slot.cmd, stream.data(), stream.size(), active_rt_extent_, &rs);
    end_render_pass(slot.cmd);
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
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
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
