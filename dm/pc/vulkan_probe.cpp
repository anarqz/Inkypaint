// SPDX-License-Identifier: MIT
#include <vulkan/vulkan.h>
#include "nvn.h"
#include "vulkan/format.h"
#include "vulkan/replay.h"
#include "vulkan/topology.h"
#ifdef INKYPAINT_PC_WINDOW
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <charconv>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

namespace {
constexpr uint32_t width = 320, height = 240;
constexpr uint32_t primitive = NVN_DRAW_PRIMITIVE_TRIANGLES;
constexpr VkDeviceSize frame_size = width * height * 4;
constexpr VkDeviceSize support_size = 4096;
constexpr uint64_t vertex_address = 0x1000, index_address = 0x2000, indirect_address = 0x3000;
enum class DrawMode { Direct, Indexed, Indirect, IndexedIndirect };
constexpr VkDrawIndirectCommand indirect_draw{3, 1, 0, 0};
constexpr VkDrawIndexedIndirectCommand indexed_indirect_draw{3, 1, 0, 0, 0};
struct Vertex {
    float position[2];
    float color[4];
};
constexpr Vertex vertices[]{
    {{-0.78f, 0.72f}, {1.0f, 0.25f, 0.36f, 1.0f}},
    {{0.78f, 0.72f}, {0.27f, 0.84f, 0.99f, 1.0f}},
    {{0.0f, -0.8f}, {0.97f, 0.89f, 0.27f, 1.0f}},
};
constexpr uint16_t indices[]{0, 1, 2};

void check(VkResult result, const char *operation) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " returned " + std::to_string(result));
}

#ifdef INKYPAINT_PC_WINDOW
struct DesktopWindow {
    GLFWwindow *handle{};
    DesktopWindow() {
        glfwSetErrorCallback([](int, const char *error) { std::cerr << error << '\n'; });
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
        glfwInitVulkanLoader(vkGetInstanceProcAddr);
#endif
        if (!glfwInit()) throw std::runtime_error("Could not initialize GLFW");
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        handle = glfwCreateWindow(640, 480, "Inkypaint Vulkan", nullptr, nullptr);
        if (!handle) {
            glfwTerminate();
            throw std::runtime_error("Could not create the Vulkan window");
        }
        glfwSetKeyCallback(handle, [](GLFWwindow *window, int key, int, int action, int) {
            if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS) glfwSetWindowShouldClose(window, GLFW_TRUE);
        });
    }
    ~DesktopWindow() {
        glfwDestroyWindow(handle);
        glfwTerminate();
    }
};
#endif

struct Buffer {
    VkBuffer handle{};
    VkDeviceMemory memory{};
};

struct Probe {
    VkInstance instance{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t family{};
    VkImage image{};
    VkDeviceMemory image_memory{};
    VkImageView view{};
    VkRenderPass pass{};
    VkFramebuffer framebuffer{};
    VkShaderModule vertex{}, fragment{};
    VkDescriptorSetLayout bindings{};
    VkDescriptorPool descriptors{};
    VkDescriptorSet descriptor{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkCommandPool command_pool{};
    VkCommandBuffer commands{};
    Buffer readback, support, vertex_buffer, index_buffer, indirect_buffer;
    VkDeviceSize indirect_size{};
    VkSurfaceKHR surface{};
    VkSwapchainKHR swapchain{};
    VkExtent2D extent{width, height};
    VkSurfaceFormatKHR surface_format{};
    struct BackBuffer {
        VkImageView view{};
        VkFramebuffer framebuffer{};
        VkSemaphore ready{};
    };
    std::vector<BackBuffer> back_buffers;
    struct RetiredSwapchain {
        VkSwapchainKHR handle;
        std::vector<BackBuffer> buffers;
    };
    std::vector<RetiredSwapchain> retired;
    uint32_t first_presented_image = UINT32_MAX;
    bool retirement_submitted = false;
    VkSemaphore acquired{};
    VkFence submitted{};

    ~Probe() {
        if (device) {
            vkDeviceWaitIdle(device);
            destroy_swapchain();
            vkDestroyFence(device, submitted, nullptr);
            vkDestroySemaphore(device, acquired, nullptr);
            vkDestroyCommandPool(device, command_pool, nullptr);
            vkDestroyPipeline(device, pipeline, nullptr);
            vkDestroyPipelineLayout(device, layout, nullptr);
            vkDestroyDescriptorPool(device, descriptors, nullptr);
            vkDestroyDescriptorSetLayout(device, bindings, nullptr);
            vkDestroyShaderModule(device, fragment, nullptr);
            vkDestroyShaderModule(device, vertex, nullptr);
            vkDestroyFramebuffer(device, framebuffer, nullptr);
            vkDestroyRenderPass(device, pass, nullptr);
            vkDestroyImageView(device, view, nullptr);
            vkDestroyImage(device, image, nullptr);
            vkFreeMemory(device, image_memory, nullptr);
            for (auto buffer : {readback, support, vertex_buffer, index_buffer, indirect_buffer}) {
                vkDestroyBuffer(device, buffer.handle, nullptr);
                vkFreeMemory(device, buffer.memory, nullptr);
            }
            vkDestroyDevice(device, nullptr);
        }
        if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
        vkDestroyInstance(instance, nullptr);
    }

    void open() {
        open_instance({});
        open_device();
    }

    void open_instance(std::vector<const char *> required) {
        uint32_t count = 0;
        check(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr), "list instance extensions");
        std::vector<VkExtensionProperties> extensions(count);
        check(vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()), "read instance extensions");
        const char *portability = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
        const auto portability_available = std::any_of(extensions.begin(), extensions.end(), [=](const auto &ext) {
            return std::strcmp(ext.extensionName, portability) == 0;
        });

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Inkypaint Vulkan probe";
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        create.pApplicationInfo = &app;
        if (portability_available) {
            create.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
            if (std::none_of(required.begin(), required.end(), [=](const char *name) {
                return std::strcmp(name, portability) == 0;
            })) required.push_back(portability);
        }
        create.enabledExtensionCount = static_cast<uint32_t>(required.size());
        create.ppEnabledExtensionNames = required.data();
        check(vkCreateInstance(&create, nullptr, &instance), "create Vulkan instance");

    }

    void open_device() {
        uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "count Vulkan devices");
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "enumerate Vulkan devices");
        std::vector<const char *> enabled_extensions;
        for (auto candidate : devices) {
            VkPhysicalDeviceProperties properties;
            vkGetPhysicalDeviceProperties(candidate, &properties);
            if (properties.apiVersion < VK_API_VERSION_1_1) continue;
            uint32_t extension_count = 0;
            check(vkEnumerateDeviceExtensionProperties(candidate, nullptr, &extension_count, nullptr),
                  "count device extensions");
            std::vector<VkExtensionProperties> extensions(extension_count);
            if (extension_count)
                check(vkEnumerateDeviceExtensionProperties(candidate, nullptr, &extension_count, extensions.data()),
                      "read device extensions");
            const auto has_extension = [&](const char *name) {
                return std::any_of(extensions.begin(), extensions.end(), [=](const auto &ext) {
                    return std::strcmp(ext.extensionName, name) == 0;
                });
            };
            if (surface && !has_extension(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;

            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, nullptr);
            std::vector<VkQueueFamilyProperties> queues(count);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, queues.data());
            for (uint32_t i = 0; i < count; ++i) {
                if (!(queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
                if (surface) {
                    VkBool32 supported = VK_FALSE;
                    check(vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &supported),
                          "check queue presentation support");
                    if (!supported) continue;
                    enabled_extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
                }
                const char *subset = "VK_KHR_portability_subset";
                if (has_extension(subset)) enabled_extensions.push_back(subset);
                gpu = candidate;
                family = i;
                std::cout << properties.deviceName << '\n';
                break;
            }
            if (gpu) break;
        }
        if (!gpu) throw std::runtime_error("No Vulkan 1.1 graphics device");

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue_info.queueFamilyIndex = family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue_info;
        device_info.enabledExtensionCount = static_cast<uint32_t>(enabled_extensions.size());
        device_info.ppEnabledExtensionNames = enabled_extensions.data();
        check(vkCreateDevice(gpu, &device_info, nullptr, &device), "create Vulkan device");
        vkGetDeviceQueue(device, family, 0, &queue);
    }

    void allocate(VkMemoryRequirements requirements, VkMemoryPropertyFlags flags, VkDeviceMemory &memory) {
        VkPhysicalDeviceMemoryProperties properties;
        vkGetPhysicalDeviceMemoryProperties(gpu, &properties);
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
            if (!(requirements.memoryTypeBits & (1u << i))) continue;
            if ((properties.memoryTypes[i].propertyFlags & flags) != flags) continue;
            VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            info.allocationSize = requirements.size;
            info.memoryTypeIndex = i;
            check(vkAllocateMemory(device, &info, nullptr, &memory), "allocate Vulkan memory");
            return;
        }
        throw std::runtime_error("No compatible Vulkan memory type");
    }

    void make_buffer(Buffer &buffer, VkDeviceSize size, VkBufferUsageFlags usage) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = usage;
        check(vkCreateBuffer(device, &info, nullptr, &buffer.handle), "create buffer");
        VkMemoryRequirements requirements;
        vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
        allocate(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                 buffer.memory);
        check(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0), "bind buffer");
    }

    void upload(Buffer &buffer, const void *data, size_t size, VkBufferUsageFlags usage) {
        make_buffer(buffer, size, usage);
        void *bytes = nullptr;
        check(vkMapMemory(device, buffer.memory, 0, size, 0, &bytes), "map upload buffer");
        std::memcpy(bytes, data, size);
        vkUnmapMemory(device, buffer.memory);
    }

    void make_target() {
        const auto &format = nvk::format(NVN_FORMAT_RGBA8);
        if (format.kind != nvk::FmtKind::Exact || format.bytes != 4)
            throw std::runtime_error("Unsupported NVN probe color format");
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format.vk;
        info.extent = {width, height, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        check(vkCreateImage(device, &info, nullptr, &image), "create color target");
        VkMemoryRequirements requirements;
        vkGetImageMemoryRequirements(device, image, &requirements);
        allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image_memory);
        check(vkBindImageMemory(device, image, image_memory, 0), "bind color target");

        make_view(image, format.vk, view);
        make_render_pass(format.vk, false);
        make_framebuffer(view, framebuffer);
        make_buffer(readback, frame_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }

    void make_view(VkImage target, VkFormat format, VkImageView &result) {
        VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        info.image = target;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = format;
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device, &info, nullptr, &result), "create color view");
    }

    void make_render_pass(VkFormat format, bool present) {
        VkAttachmentDescription attachment{};
        attachment.format = format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = present ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color;
        VkSubpassDependency acquire_ready{VK_SUBPASS_EXTERNAL, 0,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
        VkSubpassDependency copy_ready{0, VK_SUBPASS_EXTERNAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
        VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        pass_info.attachmentCount = 1;
        pass_info.pAttachments = &attachment;
        pass_info.subpassCount = 1;
        pass_info.pSubpasses = &subpass;
        pass_info.dependencyCount = 1;
        pass_info.pDependencies = present ? &acquire_ready : &copy_ready;
        check(vkCreateRenderPass(device, &pass_info, nullptr, &pass), "create render pass");

    }

    void make_framebuffer(VkImageView target, VkFramebuffer &result) {
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass = pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &target;
        fb.width = extent.width;
        fb.height = extent.height;
        fb.layers = 1;
        check(vkCreateFramebuffer(device, &fb, nullptr, &result), "create framebuffer");
    }

    void load_shader(const char *path, VkShaderModule &shader) {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        const auto length = stream.tellg();
        if (length < 20 || length % 4 != 0)
            throw std::runtime_error(std::string("Invalid SPIR-V file: ") + path);
        std::vector<uint32_t> words(static_cast<size_t>(length) / 4);
        stream.seekg(0);
        if (!stream.read(reinterpret_cast<char *>(words.data()), length) || words[0] != 0x07230203)
            throw std::runtime_error(std::string("Could not read SPIR-V: ") + path);
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = words.size() * sizeof(uint32_t);
        info.pCode = words.data();
        check(vkCreateShaderModule(device, &info, nullptr, &shader), "create shader module");
    }

    void make_layout() {
        // dmsh_xlate declares this uniform block even in the passthrough shader.
        make_buffer(support, support_size, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        void *bytes = nullptr;
        check(vkMapMemory(device, support.memory, 0, support_size, 0, &bytes), "map support buffer");
        std::memset(bytes, 0, support_size);
        vkUnmapMemory(device, support.memory);

        VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
            VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo binding_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        binding_info.bindingCount = 1;
        binding_info.pBindings = &binding;
        check(vkCreateDescriptorSetLayout(device, &binding_info, nullptr, &bindings), "create bindings");

        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
        VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool.maxSets = 1;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &pool_size;
        check(vkCreateDescriptorPool(device, &pool, nullptr, &descriptors), "create descriptor pool");
        VkDescriptorSetAllocateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        set_info.descriptorPool = descriptors;
        set_info.descriptorSetCount = 1;
        set_info.pSetLayouts = &bindings;
        check(vkAllocateDescriptorSets(device, &set_info, &descriptor), "allocate descriptors");

        VkDescriptorBufferInfo buffer{support.handle, 0, support_size};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = descriptor;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &buffer;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        info.setLayoutCount = 1;
        info.pSetLayouts = &bindings;
        check(vkCreatePipelineLayout(device, &info, nullptr, &layout), "create pipeline layout");
    }

    void make_pipeline(const char *vertex_path, const char *fragment_path) {
        load_shader(vertex_path, vertex);
        load_shader(fragment_path, fragment);
        make_layout();
        upload(vertex_buffer, vertices, sizeof vertices, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        upload(index_buffer, indices, sizeof indices, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

        VkPipelineShaderStageCreateInfo stages[2]{};
        for (auto &stage : stages) {
            stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stage.pName = "main";
        }
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment;

        pc_nvn_vertex_state vertex_state{};
        vertex_state.streams[0] = {sizeof(Vertex), 0};
        vertex_state.attributes[0] = {NVN_FORMAT_RG32F, 0, offsetof(Vertex, position)};
        vertex_state.attributes[1] = {NVN_FORMAT_RGBA32F, 0, offsetof(Vertex, color)};
        pc_vk_vertex_input inputs{};
        if (const auto *error = pc_nvn_vertex_input(gpu, &vertex_state, 1, &inputs))
            throw std::runtime_error(error);
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = nvk::topology(primitive).topo;
        VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        views.viewportCount = 1;
        views.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState color{};
        color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &color;

        const VkDynamicState dynamic_states[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamic_states;

        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &inputs.info;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &views;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &samples;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = layout;
        info.renderPass = pass;
        check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline),
              "create graphics pipeline");
    }

    void make_commands() {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.queueFamilyIndex = family;
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        check(vkCreateCommandPool(device, &pool, nullptr, &command_pool), "create command pool");
        VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate_info.commandPool = command_pool;
        allocate_info.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device, &allocate_info, &commands), "allocate command buffer");
    }

    static void resolve(void *context, uint64_t address, VkBufferUsageFlags usage, pc_nvn_buffer *result) {
        auto &probe = *static_cast<Probe *>(context);
        if (usage == VK_BUFFER_USAGE_VERTEX_BUFFER_BIT && address == vertex_address)
            *result = {probe.vertex_buffer.handle, 0, sizeof vertices};
        if (usage == VK_BUFFER_USAGE_INDEX_BUFFER_BIT && address == index_address)
            *result = {probe.index_buffer.handle, 0, sizeof indices};
        if (usage == VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT && address == indirect_address)
            *result = {probe.indirect_buffer.handle, 0, probe.indirect_size};
    }

    static const char *bind_program(void *context, VkCommandBuffer cmd, const void *program, int32_t stages) {
        auto &probe = *static_cast<Probe *>(context);
        if (program != &probe.pipeline || stages != (NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT))
            return "Unregistered probe shader program";
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, probe.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, probe.layout, 0, 1, &probe.descriptor, 0, nullptr);
        return nullptr;
    }

    void record_frame(VkFramebuffer target, DrawMode mode) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(commands, &begin), "begin command buffer");

        const bool indexed = mode == DrawMode::Indexed || mode == DrawMode::IndexedIndirect;
        const bool indirect = mode == DrawMode::Indirect || mode == DrawMode::IndexedIndirect;
        uint8_t records[192];
        const size_t size = pc_nvn_probe_stream(records, sizeof records, primitive, &pipeline, vertex_address,
                                              sizeof vertices, indexed ? index_address : 0,
                                              indirect ? indirect_address : 0);
        if (!size) throw std::runtime_error("Could not create NVN probe records");
        VkRenderPassBeginInfo render_info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        render_info.renderPass = pass;
        render_info.framebuffer = target;
        render_info.renderArea.extent = extent;
        vkCmdBeginRenderPass(commands, &render_info, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport viewport{0, 0, static_cast<float>(extent.width), static_cast<float>(extent.height), 0, 1};
        VkRect2D scissor{{0, 0}, extent};
        vkCmdSetViewport(commands, 0, 1, &viewport);
        vkCmdSetScissor(commands, 0, 1, &scissor);
        const pc_nvn_replay_state replay{this, resolve, bind_program, primitive, 1, nullptr, nullptr};
        if (const char *error = pc_nvn_replay(commands, records, size, extent, &replay))
            throw std::runtime_error(error);
        vkCmdEndRenderPass(commands);

    }

    void render(DrawMode mode) {
        make_commands();
        if (mode == DrawMode::Indirect) {
            indirect_size = sizeof indirect_draw;
            upload(indirect_buffer, &indirect_draw, indirect_size, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        } else if (mode == DrawMode::IndexedIndirect) {
            indirect_size = sizeof indexed_indirect_draw;
            upload(indirect_buffer, &indexed_indirect_draw, indirect_size, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        }
        record_frame(framebuffer, mode);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {width, height, 1};
        vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.handle, 1, &copy);
        VkMemoryBarrier readable{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        readable.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        readable.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &readable, 0, nullptr, 0, nullptr);
        check(vkEndCommandBuffer(commands), "end command buffer");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit frame");
        check(vkQueueWaitIdle(queue), "wait for frame");
    }

    void destroy_back_buffers(const std::vector<BackBuffer> &buffers) {
        for (const auto &buffer : buffers) {
            vkDestroyFramebuffer(device, buffer.framebuffer, nullptr);
            vkDestroyImageView(device, buffer.view, nullptr);
            vkDestroySemaphore(device, buffer.ready, nullptr);
        }
    }

    void destroy_retired_swapchains() {
        for (const auto &old : retired) {
            destroy_back_buffers(old.buffers);
            vkDestroySwapchainKHR(device, old.handle, nullptr);
        }
        retired.clear();
        retirement_submitted = false;
    }

    void destroy_swapchain() {
        destroy_back_buffers(back_buffers);
        destroy_retired_swapchains();
        if (swapchain) vkDestroySwapchainKHR(device, swapchain, nullptr);
    }

#ifdef INKYPAINT_PC_WINDOW
    void open_window(GLFWwindow *window) {
        uint32_t count = 0;
        const char **required = glfwGetRequiredInstanceExtensions(&count);
        if (!required || !count) throw std::runtime_error("GLFW could not find Vulkan surface extensions");
        open_instance({required, required + count});
        check(glfwCreateWindowSurface(instance, window, nullptr, &surface), "create window surface");
        open_device();
        make_commands();
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        check(vkCreateSemaphore(device, &semaphore, nullptr, &acquired), "create acquire semaphore");
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        check(vkCreateFence(device, &fence, nullptr, &submitted), "create submit fence");
    }

    void make_swapchain(uint32_t requested_width, uint32_t requested_height) {
        VkSurfaceCapabilitiesKHR caps{};
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps), "query surface capabilities");
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            throw std::runtime_error("Window surface cannot be a color attachment");
        extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent.width = std::clamp(requested_width, caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(requested_height, caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (!extent.width || !extent.height) return;

        uint32_t count = 0;
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr), "count surface formats");
        if (!count) throw std::runtime_error("No Vulkan surface formats");
        std::vector<VkSurfaceFormatKHR> formats(count);
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data()), "query surface formats");
        const auto matches = [&](const auto &format) {
            return format.format == surface_format.format && format.colorSpace == surface_format.colorSpace;
        };
        const bool any_format = count == 1 && formats.front().format == VK_FORMAT_UNDEFINED;
        if (!pass) {
            const auto srgb = std::find_if(formats.begin(), formats.end(), [](const auto &format) {
                return format.format == VK_FORMAT_B8G8R8A8_SRGB &&
                       format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
            surface_format = srgb == formats.end() ? formats.front() : *srgb;
            if (any_format) surface_format.format = VK_FORMAT_B8G8R8A8_SRGB;
            make_render_pass(surface_format.format, true);
        } else if (!any_format && std::none_of(formats.begin(), formats.end(), matches)) {
            throw std::runtime_error("Window surface changed its presentation format");
        }

        VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        for (auto option : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
            if (caps.supportedCompositeAlpha & option) {
                alpha = option;
                break;
            }
        }
        uint32_t images = caps.minImageCount;
        if (images < 3 && (!caps.maxImageCount || caps.maxImageCount > images)) ++images;

        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.surface = surface;
        info.minImageCount = images;
        info.imageFormat = surface_format.format;
        info.imageColorSpace = surface_format.colorSpace;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = alpha;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        info.clipped = VK_TRUE;
        info.oldSwapchain = swapchain;

        if (swapchain) {
            retired.reserve(retired.size() + 1);
        }
        VkSwapchainKHR replacement{};
        check(vkCreateSwapchainKHR(device, &info, nullptr, &replacement), "create Vulkan swapchain");
        if (swapchain) {
            // Rendering has finished, but the presentation engine may still wait
            // on a semaphore from this swapchain.
            for (auto &buffer : back_buffers) {
                vkDestroyFramebuffer(device, buffer.framebuffer, nullptr);
                vkDestroyImageView(device, buffer.view, nullptr);
                buffer.framebuffer = VK_NULL_HANDLE;
                buffer.view = VK_NULL_HANDLE;
            }
            retired.push_back({swapchain, std::move(back_buffers)});
            back_buffers.clear();
        }
        first_presented_image = UINT32_MAX;
        swapchain = replacement;
        check(vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr), "count swapchain images");
        std::vector<VkImage> swap_images(count);
        check(vkGetSwapchainImagesKHR(device, swapchain, &count, swap_images.data()), "read swapchain images");
        back_buffers.resize(count);
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t i = 0; i < count; ++i) {
            auto &buffer = back_buffers[i];
            make_view(swap_images[i], surface_format.format, buffer.view);
            make_framebuffer(buffer.view, buffer.framebuffer);
            check(vkCreateSemaphore(device, &semaphore, nullptr, &buffer.ready), "create present semaphore");
        }
    }

    VkResult present_frame() {
        check(vkWaitForFences(device, 1, &submitted, VK_TRUE, UINT64_MAX), "wait for submitted frame");
        if (retirement_submitted) destroy_retired_swapchains();
        uint32_t index = 0;
        const auto acquire = vkAcquireNextImageKHR(device, swapchain, 100000000, acquired, VK_NULL_HANDLE, &index);
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR || acquire == VK_TIMEOUT || acquire == VK_NOT_READY) return acquire;
        if (acquire != VK_SUBOPTIMAL_KHR) check(acquire, "acquire window image");

        const auto &buffer = back_buffers.at(index);
        check(vkResetCommandBuffer(commands, 0), "reset window commands");
        record_frame(buffer.framebuffer, DrawMode::Indexed);
        check(vkEndCommandBuffer(commands), "end window commands");
        check(vkResetFences(device, 1, &submitted), "reset submit fence");
        const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired;
        submit.pWaitDstStageMask = &wait_stage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &buffer.ready;
        check(vkQueueSubmit(queue, 1, &submit, submitted), "submit window frame");
        // Once the replacement's first presented image has been acquired
        // again and this submission's fence signals, the old presents are done.
        retirement_submitted = !retired.empty() && index == first_presented_image;

        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &buffer.ready;
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain;
        present.pImageIndices = &index;
        const auto result = vkQueuePresentKHR(queue, &present);
        if (result != VK_SUBOPTIMAL_KHR && result != VK_ERROR_OUT_OF_DATE_KHR)
            check(result, "present window frame");
        if (first_presented_image == UINT32_MAX && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
            first_presented_image = index;
        return result == VK_SUCCESS ? acquire : result;
    }

    void run_window(GLFWwindow *window, const char *vertex_path, const char *fragment_path, unsigned limit) {
        int last_width = 0, last_height = 0;
        bool rebuild = true;
        unsigned presented = 0, created = 0;
        const double deadline = glfwGetTime() + 10;
        while (!glfwWindowShouldClose(window) && (!limit || presented < limit)) {
            if (limit && glfwGetTime() > deadline) throw std::runtime_error("Timed out presenting window frames");
            glfwPollEvents();
            int w = 0, h = 0;
            glfwGetFramebufferSize(window, &w, &h);
            if (w <= 0 || h <= 0) {
                glfwWaitEventsTimeout(0.1);
                continue;
            }
            if (rebuild || w != last_width || h != last_height) {
                check(vkDeviceWaitIdle(device), "wait to resize the swapchain");
                if (retirement_submitted) destroy_retired_swapchains();
                make_swapchain(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
                if (!extent.width || !extent.height) {
                    glfwWaitEventsTimeout(0.1);
                    continue;
                }
                if (!pipeline) make_pipeline(vertex_path, fragment_path);
                last_width = w;
                last_height = h;
                rebuild = false;
                ++created;
            }
            const auto result = present_frame();
            rebuild = result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR;
            if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
                ++presented;
                if (limit >= 4 && presented == 2) glfwSetWindowSize(window, 800, 540);
            }
        }
        if (limit && (presented < limit || (limit >= 4 && created < 2)))
            throw std::runtime_error("Window test did not finish presentation and resize");
        std::cout << "Presented " << presented << " frames across " << created << " swapchains\n";
    }
#endif

    void save(const char *path) {
        void *memory = nullptr;
        check(vkMapMemory(device, readback.memory, 0, frame_size, 0, &memory), "map frame");
        const auto *pixels = static_cast<const uint8_t *>(memory);
        const auto *center = pixels + (height / 2 * width + width / 2) * 4;
        const bool valid = pixels[0] < 16 && pixels[1] < 24 && pixels[2] < 32 &&
                           pixels[3] == 255 && center[0] > 80 && center[1] > 80 && center[3] == 255;
        if (valid) {
            std::ofstream image_file(path, std::ios::binary);
            image_file << "P6\n" << width << ' ' << height << "\n255\n";
            for (VkDeviceSize i = 0; i < frame_size; i += 4)
                image_file.write(reinterpret_cast<const char *>(pixels + i), 3);
            image_file.close();
            if (!image_file) {
                vkUnmapMemory(device, readback.memory);
                throw std::runtime_error("Could not write the frame");
            }
        }
        vkUnmapMemory(device, readback.memory);
        if (!valid) throw std::runtime_error("Frame pixels do not match the test draw");
    }
};
}

int main(int argc, char **argv) {
    try {
#ifdef INKYPAINT_PC_WINDOW
        if ((argc == 4 || argc == 5) && std::strcmp(argv[1], "--window") == 0) {
            unsigned frames = 0;
            if (argc == 5) {
                const auto end = argv[4] + std::strlen(argv[4]);
                const auto result = std::from_chars(argv[4], end, frames);
                if (result.ec != std::errc{} || result.ptr != end || !frames)
                    throw std::runtime_error("Expected a positive window frame count");
            }
            DesktopWindow window;
            Probe probe;
            probe.open_window(window.handle);
            probe.run_window(window.handle, argv[2], argv[3], frames);
            return 0;
        }
#endif
        DrawMode mode = DrawMode::Direct;
        if (argc == 5) {
            if (std::strcmp(argv[1], "--indexed") == 0) mode = DrawMode::Indexed;
            if (std::strcmp(argv[1], "--indirect") == 0) mode = DrawMode::Indirect;
            if (std::strcmp(argv[1], "--indexed-indirect") == 0) mode = DrawMode::IndexedIndirect;
        }
        if (mode == DrawMode::Direct && (argc != 4 || argv[1][0] == '-')) {
            std::cerr << "Usage: inkypaint-vulkan-probe [--indexed|--indirect|--indexed-indirect] <vertex.spv> <fragment.spv> <frame.ppm>\n";
#ifdef INKYPAINT_PC_WINDOW
            std::cerr << "       inkypaint-vulkan-probe --window <vertex.spv> <fragment.spv> [frames]\n";
#endif
            return 2;
        }
        if (mode != DrawMode::Direct) ++argv;
        Probe probe;
        probe.open();
        probe.make_target();
        probe.make_pipeline(argv[1], argv[2]);
        probe.render(mode);
        probe.save(argv[3]);
        std::cout << "Verified frame pixels and wrote " << argv[3] << '\n';
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
