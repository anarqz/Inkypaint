// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_overlay.h"

#include "kbm_input.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nvk {
namespace {

using namespace inky_overlay;

// Fullscreen triangle and a textured fragment shader, compiled with
// `glslangValidator -V --vn <name>`:
//
//   #version 450
//   layout(location = 0) out vec2 v_uv;
//   void main() {
//       v_uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
//       gl_Position = vec4(v_uv * 2.0 - 1.0, 0.0, 1.0);
//   }
//
//   #version 450
//   layout(set = 0, binding = 0) uniform sampler2D u_frame;
//   layout(location = 0) in vec2 v_uv;
//   layout(location = 0) out vec4 o_color;
//   void main() { o_color = texture(u_frame, v_uv); }
constexpr uint32_t kOverlayVs[] = {
    0x07230203,0x00010000,0x0008000b,0x0000002b,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0008000f,0x00000000,0x00000004,0x6e69616d,0x00000000,0x00000009,0x0000000c,0x0000001d,
    0x00030003,0x00000002,0x000001c2,0x00040005,0x00000004,0x6e69616d,0x00000000,0x00040005,
    0x00000009,0x76755f76,0x00000000,0x00060005,0x0000000c,0x565f6c67,0x65747265,0x646e4978,
    0x00007865,0x00060005,0x0000001b,0x505f6c67,0x65567265,0x78657472,0x00000000,0x00060006,
    0x0000001b,0x00000000,0x505f6c67,0x7469736f,0x006e6f69,0x00070006,0x0000001b,0x00000001,
    0x505f6c67,0x746e696f,0x657a6953,0x00000000,0x00070006,0x0000001b,0x00000002,0x435f6c67,
    0x4470696c,0x61747369,0x0065636e,0x00070006,0x0000001b,0x00000003,0x435f6c67,0x446c6c75,
    0x61747369,0x0065636e,0x00030005,0x0000001d,0x00000000,0x00040047,0x00000009,0x0000001e,
    0x00000000,0x00040047,0x0000000c,0x0000000b,0x0000002a,0x00030047,0x0000001b,0x00000002,
    0x00050048,0x0000001b,0x00000000,0x0000000b,0x00000000,0x00050048,0x0000001b,0x00000001,
    0x0000000b,0x00000001,0x00050048,0x0000001b,0x00000002,0x0000000b,0x00000003,0x00050048,
    0x0000001b,0x00000003,0x0000000b,0x00000004,0x00020013,0x00000002,0x00030021,0x00000003,
    0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,0x00000002,
    0x00040020,0x00000008,0x00000003,0x00000007,0x0004003b,0x00000008,0x00000009,0x00000003,
    0x00040015,0x0000000a,0x00000020,0x00000001,0x00040020,0x0000000b,0x00000001,0x0000000a,
    0x0004003b,0x0000000b,0x0000000c,0x00000001,0x0004002b,0x0000000a,0x0000000e,0x00000001,
    0x0004002b,0x0000000a,0x00000010,0x00000002,0x00040017,0x00000017,0x00000006,0x00000004,
    0x00040015,0x00000018,0x00000020,0x00000000,0x0004002b,0x00000018,0x00000019,0x00000001,
    0x0004001c,0x0000001a,0x00000006,0x00000019,0x0006001e,0x0000001b,0x00000017,0x00000006,
    0x0000001a,0x0000001a,0x00040020,0x0000001c,0x00000003,0x0000001b,0x0004003b,0x0000001c,
    0x0000001d,0x00000003,0x0004002b,0x0000000a,0x0000001e,0x00000000,0x0004002b,0x00000006,
    0x00000020,0x40000000,0x0004002b,0x00000006,0x00000022,0x3f800000,0x0004002b,0x00000006,
    0x00000025,0x00000000,0x00040020,0x00000029,0x00000003,0x00000017,0x00050036,0x00000002,
    0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003d,0x0000000a,0x0000000d,
    0x0000000c,0x000500c4,0x0000000a,0x0000000f,0x0000000d,0x0000000e,0x000500c7,0x0000000a,
    0x00000011,0x0000000f,0x00000010,0x0004006f,0x00000006,0x00000012,0x00000011,0x0004003d,
    0x0000000a,0x00000013,0x0000000c,0x000500c7,0x0000000a,0x00000014,0x00000013,0x00000010,
    0x0004006f,0x00000006,0x00000015,0x00000014,0x00050050,0x00000007,0x00000016,0x00000012,
    0x00000015,0x0003003e,0x00000009,0x00000016,0x0004003d,0x00000007,0x0000001f,0x00000009,
    0x0005008e,0x00000007,0x00000021,0x0000001f,0x00000020,0x00050050,0x00000007,0x00000023,
    0x00000022,0x00000022,0x00050083,0x00000007,0x00000024,0x00000021,0x00000023,0x00050051,
    0x00000006,0x00000026,0x00000024,0x00000000,0x00050051,0x00000006,0x00000027,0x00000024,
    0x00000001,0x00070050,0x00000017,0x00000028,0x00000026,0x00000027,0x00000025,0x00000022,
    0x00050041,0x00000029,0x0000002a,0x0000001d,0x0000001e,0x0003003e,0x0000002a,0x00000028,
    0x000100fd,0x00010038
};
constexpr uint32_t kOverlayFs[] = {
    0x07230203,0x00010000,0x0008000b,0x00000014,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0007000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00000009,0x00000011,0x00030010,
    0x00000004,0x00000007,0x00030003,0x00000002,0x000001c2,0x00040005,0x00000004,0x6e69616d,
    0x00000000,0x00040005,0x00000009,0x6f635f6f,0x00726f6c,0x00040005,0x0000000d,0x72665f75,
    0x00656d61,0x00040005,0x00000011,0x76755f76,0x00000000,0x00040047,0x00000009,0x0000001e,
    0x00000000,0x00040047,0x0000000d,0x00000021,0x00000000,0x00040047,0x0000000d,0x00000022,
    0x00000000,0x00040047,0x00000011,0x0000001e,0x00000000,0x00020013,0x00000002,0x00030021,
    0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,
    0x00000004,0x00040020,0x00000008,0x00000003,0x00000007,0x0004003b,0x00000008,0x00000009,
    0x00000003,0x00090019,0x0000000a,0x00000006,0x00000001,0x00000000,0x00000000,0x00000000,
    0x00000001,0x00000000,0x0003001b,0x0000000b,0x0000000a,0x00040020,0x0000000c,0x00000000,
    0x0000000b,0x0004003b,0x0000000c,0x0000000d,0x00000000,0x00040017,0x0000000f,0x00000006,
    0x00000002,0x00040020,0x00000010,0x00000001,0x0000000f,0x0004003b,0x00000010,0x00000011,
    0x00000001,0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,
    0x0004003d,0x0000000b,0x0000000e,0x0000000d,0x0004003d,0x0000000f,0x00000012,0x00000011,
    0x00050057,0x00000007,0x00000013,0x0000000e,0x00000012,0x0003003e,0x00000009,0x00000013,
    0x000100fd,0x00010038
};

// Controller navigation repeats like a held key: first after 400 ms, then every 150 ms.
constexpr auto kRepeatDelay = std::chrono::milliseconds(400);
constexpr auto kRepeatEvery = std::chrono::milliseconds(150);
// Half of the stick's range counts as a direction press.
constexpr int32_t kStickPress = 0x4000;
// The launcher refreshes its heartbeat several times a second; older than this, it is gone.
constexpr uint64_t kLauncherTimeoutMs = 3000;

uint64_t now_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint32_t find_memory(VkPhysicalDevice gpu, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(gpu, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

} // namespace

GameOverlay::~GameOverlay() { unmap(); }

void GameOverlay::init() {
    if (hdr_) return;
    const char *path = std::getenv(kEnvPath);
    if (!path || !*path) return;
    void *base = nullptr;
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    std::wstring wpath(wlen > 0 ? size_t(wlen) : 0, L'\0');
    if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath.data(), wlen);
    HANDLE file = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::cerr << "[overlay] cannot open " << path << ", overlay disabled\n";
        return;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || uint64_t(size.QuadPart) < kFileSize) {
        CloseHandle(file);
        std::cerr << "[overlay] " << path << " is smaller than the protocol's size, overlay disabled\n";
        return;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) {
        std::cerr << "[overlay] cannot map " << path << ", overlay disabled\n";
        return;
    }
    base = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size_t(kFileSize));
    if (!base) {
        CloseHandle(mapping);
        std::cerr << "[overlay] cannot map " << path << ", overlay disabled\n";
        return;
    }
    map_handle_ = mapping;
#else
    const int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        std::cerr << "[overlay] cannot open " << path << ", overlay disabled\n";
        return;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || uint64_t(st.st_size) < kFileSize) {
        close(fd);
        std::cerr << "[overlay] " << path << " is smaller than the protocol's size, overlay disabled\n";
        return;
    }
    base = mmap(nullptr, size_t(kFileSize), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (base == MAP_FAILED) {
        std::cerr << "[overlay] cannot map " << path << ", overlay disabled\n";
        return;
    }
#endif
    map_base_ = base;
    auto *h = static_cast<Header *>(base);
    // The launcher writes magic last, so a matching magic means the rest is ready.
    // (A volatile read and a fence rather than std::atomic_ref, which older libc++ lacks.)
    const uint32_t magic = *static_cast<volatile const uint32_t *>(&h->magic);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (magic != kMagic || h->version != kVersion || h->buffer_offset != kBufferOffset ||
        h->buffer_stride != kBufferStride) {
        std::cerr << "[overlay] " << path << " does not match the overlay protocol (magic 0x" << std::hex << magic
                  << std::dec << ", version " << h->version << "), overlay disabled\n";
        unmap();
        return;
    }
    hdr_ = h;
    hdr_->visible.store(0, std::memory_order_relaxed);
#ifdef _WIN32
    hdr_->game_pid.store(static_cast<uint32_t>(GetCurrentProcessId()), std::memory_order_relaxed);
#else
    hdr_->game_pid.store(static_cast<uint32_t>(getpid()), std::memory_order_relaxed);
#endif
    std::cerr << "[overlay] mapped " << path << "\n";
}

void GameOverlay::unmap() {
    hdr_ = nullptr;
    if (!map_base_) return;
#ifdef _WIN32
    UnmapViewOfFile(map_base_);
    if (map_handle_) CloseHandle(static_cast<HANDLE>(map_handle_));
    map_handle_ = nullptr;
#else
    munmap(map_base_, size_t(kFileSize));
#endif
    map_base_ = nullptr;
}

bool GameOverlay::launcher_alive() const {
    if (!hdr_) return false;
    const uint64_t beat = hdr_->launcher_heartbeat_ms.load(std::memory_order_relaxed);
    const uint64_t now = now_ms();
    return beat != 0 && (now < beat || now - beat < kLauncherTimeoutMs);
}

void GameOverlay::set_visible(bool v) {
    if (!hdr_) return;
    hdr_->visible.store(v ? 1u : 0u, std::memory_order_release);
    // The gyro reaches the game from another thread (hid_boot.cpp); it reads this.
    pc_aot::global_kbm_input().set_overlay_open(v);
    if (!v) {
        // Directions held when it closed must not repeat into the next opening.
        for (auto &d : dirs_) d = {};
    }
}

bool GameOverlay::take_close_request() {
    return hdr_ && hdr_->request_close.exchange(0, std::memory_order_acq_rel) != 0;
}

uint32_t GameOverlay::take_perf_request() {
    return hdr_ ? hdr_->request_perf_hud.exchange(0, std::memory_order_acq_rel) : 0;
}

void GameOverlay::frame_size(float &w, float &h) const {
    w = h = 0.0f;
    if (!hdr_) return;
    const uint32_t pub = hdr_->published.load(std::memory_order_acquire);
    if (pub < kBuffers && hdr_->frame_width[pub] && hdr_->frame_height[pub]) {
        w = float(hdr_->frame_width[pub]);
        h = float(hdr_->frame_height[pub]);
    } else {
        w = float(hdr_->view_width.load(std::memory_order_relaxed));
        h = float(hdr_->view_height.load(std::memory_order_relaxed));
    }
}

void GameOverlay::push(const InputEvent &e) {
    if (!hdr_) return;
    std::lock_guard lock(ring_mutex_);
    const uint32_t w = hdr_->in_write.load(std::memory_order_relaxed);
    const uint32_t r = hdr_->in_read.load(std::memory_order_acquire);
    if (w - r >= kInputRing) return; // full: drop, as the protocol says
    hdr_->ring[w % kInputRing] = e;
    hdr_->in_write.store(w + 1, std::memory_order_release);
}

void GameOverlay::push_key(int glfw_key, bool down, int mods) {
    push({uint32_t(InputType::Key), uint32_t(glfw_key), down ? 1u : 0u, uint32_t(mods), 0, 0, 0, 0});
}

void GameOverlay::push_char(uint32_t codepoint) {
    push({uint32_t(InputType::Text), codepoint, 1, 0, 0, 0, 0, 0});
}

void GameOverlay::push_mouse_move(float x, float y) {
    push({uint32_t(InputType::MouseMove), 0, 0, 0, x, y, 0, 0});
}

void GameOverlay::push_mouse_button(int button, bool down, float x, float y) {
    if (button < 0 || button > 2) return;
    push({uint32_t(InputType::MouseButton), uint32_t(button), down ? 1u : 0u, 0, x, y, 0, 0});
}

void GameOverlay::push_wheel(float notches, float x, float y) {
    push({uint32_t(InputType::Wheel), 0, 0, 0, 0, notches, x, y});
}

void GameOverlay::push_nav(uint32_t code, bool down) {
    push({uint32_t(InputType::Nav), code, down ? 1u : 0u, 0, 0, 0, 0, 0});
}

void GameOverlay::update_pad(uint64_t buttons, int32_t lx, int32_t ly, Clock::time_point now) {
    if (!hdr_) return;
    const uint64_t pressed = buttons & ~prev_buttons_;
    const uint64_t released = prev_buttons_ & ~buttons;
    prev_buttons_ = buttons;
    struct Map { uint64_t bit; uint32_t code; };
    static constexpr Map kButtons[] = {
        {1ull << 0, NavAccept}, {1ull << 1, NavBack}, {1ull << 2, NavAction},
        {1ull << 6, NavPrevTab}, {1ull << 7, NavNextTab},
    };
    for (const auto &m : kButtons) {
        if (pressed & m.bit) push_nav(m.code, true);
        if (released & m.bit) push_nav(m.code, false);
    }
    // Directions: the d-pad or the left stick (ly is positive up, as Npad).
    const bool held[4] = {
        (buttons & (1ull << 13)) || ly > kStickPress,  // up
        (buttons & (1ull << 15)) || ly < -kStickPress, // down
        (buttons & (1ull << 12)) || lx < -kStickPress, // left
        (buttons & (1ull << 14)) || lx > kStickPress,  // right
    };
    static constexpr uint32_t kDirCodes[4] = {NavUp, NavDown, NavLeft, NavRight};
    for (int i = 0; i < 4; ++i) {
        auto &d = dirs_[i];
        if (held[i] && !d.held) {
            push_nav(kDirCodes[i], true);
            d.next = now + kRepeatDelay;
        } else if (held[i] && now >= d.next) {
            push_nav(kDirCodes[i], true);
            d.next = now + kRepeatEvery;
        } else if (!held[i] && d.held) {
            push_nav(kDirCodes[i], false);
        }
        d.held = held[i];
    }
}

void GameOverlay::publish_state(uint32_t view_w, uint32_t view_h, bool perf_hud) {
    if (!hdr_) return;
    hdr_->view_width.store(view_w, std::memory_order_relaxed);
    hdr_->view_height.store(view_h, std::memory_order_relaxed);
    hdr_->perf_hud.store(perf_hud ? 1u : 0u, std::memory_order_relaxed);
    hdr_->game_heartbeat_ms.store(now_ms(), std::memory_order_release);
}

bool GameOverlay::ensure_pipeline(VkDevice device, VkFormat format) {
    if (pipeline_ && pipe_format_ == format) return true;
    if (pipeline_failed_) return false;
    if (pipeline_) {
        // The swapchain format changed; the caller made sure nothing uses the old pipeline.
        vkDestroyPipeline(device, pipeline_, nullptr);
        vkDestroyRenderPass(device, render_pass_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
        render_pass_ = VK_NULL_HANDLE;
    }
    auto fail = [&](const char *what) {
        std::cerr << "[overlay] " << what << " failed, overlay drawing disabled\n";
        pipeline_failed_ = true;
        return false;
    };
    if (!sampler_) {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = VK_FILTER_LINEAR;
        si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 0.0f;
        if (vkCreateSampler(device, &si, nullptr, &sampler_) != VK_SUCCESS) return fail("vkCreateSampler");
    }
    if (!set_layout_) {
        VkDescriptorSetLayoutBinding b{};
        b.binding = 0;
        b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b.descriptorCount = 1;
        b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        b.pImmutableSamplers = &sampler_;
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 1;
        li.pBindings = &b;
        if (vkCreateDescriptorSetLayout(device, &li, nullptr, &set_layout_) != VK_SUCCESS)
            return fail("vkCreateDescriptorSetLayout");
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &set_layout_;
        if (vkCreatePipelineLayout(device, &pl, nullptr, &pipe_layout_) != VK_SUCCESS)
            return fail("vkCreatePipelineLayout");
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = 1;
        dp.poolSizeCount = 1;
        dp.pPoolSizes = &ps;
        if (vkCreateDescriptorPool(device, &dp, nullptr, &desc_pool_) != VK_SUCCESS)
            return fail("vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorPool = desc_pool_;
        da.descriptorSetCount = 1;
        da.pSetLayouts = &set_layout_;
        if (vkAllocateDescriptorSets(device, &da, &desc_set_) != VK_SUCCESS)
            return fail("vkAllocateDescriptorSets");
    }

    // The present path leaves the swapchain image in TRANSFER_DST_OPTIMAL after
    // the game's blit and the perf HUD, and its closing barrier expects that
    // layout, so the pass starts and ends there and loads what is already drawn.
    VkAttachmentDescription att{};
    att.format = format;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    // In: the blits' writes before the blend reads them. Out: the blend's writes
    // before the transfer stage, where the present path's barrier to PRESENT_SRC starts.
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 1;
    rp.pAttachments = &att;
    rp.subpassCount = 1;
    rp.pSubpasses = &sub;
    rp.dependencyCount = 2;
    rp.pDependencies = deps;
    if (vkCreateRenderPass(device, &rp, nullptr, &render_pass_) != VK_SUCCESS) return fail("vkCreateRenderPass");

    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(kOverlayVs);
    mi.pCode = kOverlayVs;
    if (vkCreateShaderModule(device, &mi, nullptr, &vs) != VK_SUCCESS) return fail("vkCreateShaderModule");
    mi.codeSize = sizeof(kOverlayFs);
    mi.pCode = kOverlayFs;
    if (vkCreateShaderModule(device, &mi, nullptr, &fs) != VK_SUCCESS) {
        vkDestroyShaderModule(device, vs, nullptr);
        return fail("vkCreateShaderModule");
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    // The launcher's frames are premultiplied.
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    const VkDynamicState dyn_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dyn;
    gp.layout = pipe_layout_;
    gp.renderPass = render_pass_;
    const VkResult r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline_);
    vkDestroyShaderModule(device, vs, nullptr);
    vkDestroyShaderModule(device, fs, nullptr);
    if (r != VK_SUCCESS) {
        pipeline_ = VK_NULL_HANDLE;
        return fail("vkCreateGraphicsPipelines");
    }
    pipe_format_ = format;
    return true;
}

void GameOverlay::destroy_frame_resources(VkDevice device) {
    for (auto &st : staging_) {
        if (st.ptr) vkUnmapMemory(device, st.mem);
        if (st.buf) vkDestroyBuffer(device, st.buf, nullptr);
        if (st.mem) vkFreeMemory(device, st.mem, nullptr);
    }
    staging_.clear();
    if (tex_view_) vkDestroyImageView(device, tex_view_, nullptr);
    if (tex_) vkDestroyImage(device, tex_, nullptr);
    if (tex_mem_) vkFreeMemory(device, tex_mem_, nullptr);
    tex_view_ = VK_NULL_HANDLE;
    tex_ = VK_NULL_HANDLE;
    tex_mem_ = VK_NULL_HANDLE;
    tex_w_ = tex_h_ = 0;
    tex_valid_ = false;
}

bool GameOverlay::ensure_staging(VkPhysicalDevice gpu, VkDevice device, uint32_t slot, VkDeviceSize bytes) {
    if (slot >= staging_.size()) staging_.resize(slot + 1);
    Staging &st = staging_[slot];
    if (st.buf && st.size >= bytes) return true;
    // This slot's previous submission has completed (the caller waited for its
    // fence), so its old buffer can go. It grows with the frame, never per frame.
    if (st.ptr) vkUnmapMemory(device, st.mem);
    if (st.buf) vkDestroyBuffer(device, st.buf, nullptr);
    if (st.mem) vkFreeMemory(device, st.mem, nullptr);
    st = {};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device, &bi, nullptr, &st.buf) != VK_SUCCESS) {
        st.buf = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device, st.buf, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = find_memory(gpu, req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void *ptr = nullptr;
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device, &ai, nullptr, &st.mem) != VK_SUCCESS ||
        vkBindBufferMemory(device, st.buf, st.mem, 0) != VK_SUCCESS ||
        vkMapMemory(device, st.mem, 0, VK_WHOLE_SIZE, 0, &ptr) != VK_SUCCESS) {
        if (st.mem) vkFreeMemory(device, st.mem, nullptr);
        vkDestroyBuffer(device, st.buf, nullptr);
        st = {};
        return false;
    }
    st.ptr = static_cast<uint8_t *>(ptr);
    st.size = bytes;
    return true;
}

bool GameOverlay::wants_realloc() const {
    if (!hdr_) return false;
    if (!hdr_->visible.load(std::memory_order_relaxed) && !hdr_->toast_active.load(std::memory_order_relaxed))
        return false;
    if (hdr_->frame_seq.load(std::memory_order_acquire) == uploaded_seq_) return false;
    const uint32_t pub = hdr_->published.load(std::memory_order_acquire);
    if (pub >= kBuffers) return false;
    const uint32_t w = std::min(hdr_->frame_width[pub], kMaxWidth);
    const uint32_t h = std::min(hdr_->frame_height[pub], kMaxHeight);
    return w && h && (w != tex_w_ || h != tex_h_);
}

bool GameOverlay::ensure_image(VkPhysicalDevice gpu, VkDevice device, uint32_t w, uint32_t h) {
    if (tex_ && tex_w_ == w && tex_h_ == h) return true;
    // The caller drained the device (may_realloc), so nothing reads the old image.
    if (tex_view_) vkDestroyImageView(device, tex_view_, nullptr);
    if (tex_) vkDestroyImage(device, tex_, nullptr);
    if (tex_mem_) vkFreeMemory(device, tex_mem_, nullptr);
    tex_view_ = VK_NULL_HANDLE;
    tex_ = VK_NULL_HANDLE;
    tex_mem_ = VK_NULL_HANDLE;
    tex_w_ = tex_h_ = 0;
    tex_valid_ = false;
    auto fail = [&] {
        if (tex_view_) vkDestroyImageView(device, tex_view_, nullptr);
        if (tex_) vkDestroyImage(device, tex_, nullptr);
        if (tex_mem_) vkFreeMemory(device, tex_mem_, nullptr);
        tex_view_ = VK_NULL_HANDLE;
        tex_ = VK_NULL_HANDLE;
        tex_mem_ = VK_NULL_HANDLE;
        return false;
    };

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {w, h, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &ii, nullptr, &tex_) != VK_SUCCESS) {
        tex_ = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device, tex_, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = find_memory(gpu, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device, &ai, nullptr, &tex_mem_) != VK_SUCCESS) {
        tex_mem_ = VK_NULL_HANDLE;
        return fail();
    }
    if (vkBindImageMemory(device, tex_, tex_mem_, 0) != VK_SUCCESS) return fail();
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = tex_;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &vi, nullptr, &tex_view_) != VK_SUCCESS) {
        tex_view_ = VK_NULL_HANDLE;
        return fail();
    }
    VkDescriptorImageInfo di{VK_NULL_HANDLE, tex_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = desc_set_;
    wr.dstBinding = 0;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &di;
    vkUpdateDescriptorSets(device, 1, &wr, 0, nullptr);
    tex_w_ = w;
    tex_h_ = h;
    return true;
}

void GameOverlay::record(VkPhysicalDevice gpu, VkDevice device, VkCommandBuffer cmd, uint32_t slot,
                         bool may_realloc, VkImage dst_image, uint32_t image_index, uint32_t image_count,
                         VkFormat format, VkExtent2D extent) {
    if (!hdr_ || !extent.width || !extent.height) return;
    const bool draw = hdr_->visible.load(std::memory_order_acquire) != 0 ||
                      hdr_->toast_active.load(std::memory_order_acquire) != 0;
    if (!draw) return;
    // A format change comes with a new swapchain, created after the device went idle.
    if (!ensure_pipeline(device, format)) return;

    // A new frame: copy it out of shared memory into staging, following the
    // protocol's reading handshake so the launcher does not overwrite it meanwhile.
    const uint64_t seq = hdr_->frame_seq.load(std::memory_order_acquire);
    bool upload = false;
    VkBuffer staging = VK_NULL_HANDLE;
    if (seq != uploaded_seq_) {
        uint32_t pub = kNoBuffer;
        for (int tries = 0; tries < 4; ++tries) {
            pub = hdr_->published.load(std::memory_order_acquire);
            if (pub >= kBuffers) break;
            hdr_->reading.store(pub, std::memory_order_seq_cst);
            if (hdr_->published.load(std::memory_order_seq_cst) == pub) break;
            hdr_->reading.store(kNoBuffer, std::memory_order_release);
            pub = kNoBuffer;
        }
        if (pub < kBuffers) {
            const uint32_t w = std::min(hdr_->frame_width[pub], kMaxWidth);
            const uint32_t h = std::min(hdr_->frame_height[pub], kMaxHeight);
            // A new size waits for a frame where the engine drained the device;
            // until then the old image keeps showing and the copy is retried.
            const bool size_ok = (w == tex_w_ && h == tex_h_ && tex_) || may_realloc;
            if (w && h && size_ok && ensure_image(gpu, device, w, h) &&
                ensure_staging(gpu, device, slot, VkDeviceSize(w) * h * 4)) {
                std::memcpy(staging_[slot].ptr, buffer(hdr_, pub), size_t(w) * h * 4);
                staging = staging_[slot].buf;
                upload = true;
            }
            hdr_->reading.store(kNoBuffer, std::memory_order_release);
            if (upload || !w || !h) uploaded_seq_ = seq;
        } else {
            uploaded_seq_ = seq;
        }
    }
    if (!tex_ || (!tex_valid_ && !upload)) return;

    if (upload) {
        VkImageMemoryBarrier to_dst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; // the whole image is rewritten
        to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_dst.srcAccessMask = 0;
        to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_dst.srcQueueFamilyIndex = to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_dst.image = tex_;
        to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        // After the previous present's fragment reads (same queue, earlier submission).
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &to_dst);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {tex_w_, tex_h_, 1};
        vkCmdCopyBufferToImage(cmd, staging, tex_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        VkImageMemoryBarrier to_read = to_dst;
        to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &to_read);
        tex_valid_ = true;
    }

    if (targets_.size() != image_count) targets_.resize(image_count);
    if (image_index >= targets_.size()) return;
    Target &t = targets_[image_index];
    if (t.image != dst_image || t.extent.width != extent.width || t.extent.height != extent.height || !t.fb) {
        if (t.fb) vkDestroyFramebuffer(device, t.fb, nullptr);
        if (t.view) vkDestroyImageView(device, t.view, nullptr);
        t = {};
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = dst_image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(device, &vi, nullptr, &t.view) != VK_SUCCESS) {
            t.view = VK_NULL_HANDLE;
            return;
        }
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = render_pass_;
        fi.attachmentCount = 1;
        fi.pAttachments = &t.view;
        fi.width = extent.width;
        fi.height = extent.height;
        fi.layers = 1;
        if (vkCreateFramebuffer(device, &fi, nullptr, &t.fb) != VK_SUCCESS) {
            t.fb = VK_NULL_HANDLE;
            return;
        }
        t.image = dst_image;
        t.extent = extent;
    }

    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = render_pass_;
    rb.framebuffer = t.fb;
    rb.renderArea = {{0, 0}, extent};
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout_, 0, 1, &desc_set_, 0, nullptr);
    const VkViewport viewport{0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
}

void GameOverlay::on_swapchain_destroyed(VkDevice device) {
    for (auto &t : targets_) {
        if (t.fb) vkDestroyFramebuffer(device, t.fb, nullptr);
        if (t.view) vkDestroyImageView(device, t.view, nullptr);
    }
    targets_.clear();
}

void GameOverlay::destroy(VkDevice device) {
    if (device) {
        on_swapchain_destroyed(device);
        destroy_frame_resources(device);
        if (pipeline_) vkDestroyPipeline(device, pipeline_, nullptr);
        if (render_pass_) vkDestroyRenderPass(device, render_pass_, nullptr);
        if (pipe_layout_) vkDestroyPipelineLayout(device, pipe_layout_, nullptr);
        if (desc_pool_) vkDestroyDescriptorPool(device, desc_pool_, nullptr);
        if (set_layout_) vkDestroyDescriptorSetLayout(device, set_layout_, nullptr);
        if (sampler_) vkDestroySampler(device, sampler_, nullptr);
    }
    pipeline_ = VK_NULL_HANDLE;
    render_pass_ = VK_NULL_HANDLE;
    pipe_layout_ = VK_NULL_HANDLE;
    desc_pool_ = VK_NULL_HANDLE;
    desc_set_ = VK_NULL_HANDLE;
    set_layout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    pipe_format_ = VK_FORMAT_UNDEFINED;
    uploaded_seq_ = ~0ull;
    if (hdr_) hdr_->visible.store(0, std::memory_order_relaxed);
    unmap();
}

} // namespace nvk
