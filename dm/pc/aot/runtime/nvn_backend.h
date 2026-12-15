// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "nvn_texture.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace pc_aot {

struct NvnShaderStageInfo {
    uint32_t stage = 0;         // NVNshaderStage (0=VS,1=FS,2=GS,3=TCS,4=TES,5=CS)
    uint64_t control_address = 0; // Guest CPU address of the control section
    uint64_t code_address = 0;  // Guest GPU address of shader code area
    uint32_t code_size = 0;
    std::array<uint8_t, 8> key{};
    bool has_key = false;

    std::string hex_key() const {
        static constexpr char hex[] = "0123456789abcdef";
        std::string out(16, '0');
        for (size_t i = 0; i < 8; ++i) {
            out[i * 2] = hex[key[i] >> 4];
            out[i * 2 + 1] = hex[key[i] & 0xf];
        }
        return out;
    }
};

struct NvnProgramInfo {
    uint64_t serial = 0;
    uint32_t stage_count = 0;
    uint32_t sample_shading = 0;
    std::array<NvnShaderStageInfo, 6> stages{};
};

struct NpadLiveState {
    uint64_t buttons = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
};

// Abstract GPU backend interface bridged from the AOT Horizon/NVN guest runtime
// to the cross-platform Vulkan renderer (or a headless test implementation).
class NvnGpuBackend {
public:
    virtual ~NvnGpuBackend() = default;

    virtual void on_memory_pool_init(uint64_t pool_guest_addr, uint64_t storage_addr,
                                     uint64_t size, uint32_t flags) {
        (void)pool_guest_addr; (void)storage_addr; (void)size; (void)flags;
    }
    virtual void on_memory_pool_finalize(uint64_t pool_guest_addr) { (void)pool_guest_addr; }
    virtual void on_memory_pool_flush(uint64_t storage_addr, uint64_t size) {
        (void)storage_addr; (void)size;
    }
    virtual void on_memory_pool_invalidate(uint64_t storage_addr, uint64_t size) {
        (void)storage_addr; (void)size;
    }

    // Notify the GPU backend when guest CPU writes texels directly into a texture's memory
    // (e.g. font glyph atlases via nvnTextureWriteTexels / nvnTextureFlushTexels).
    virtual void on_texture_write_texels(uint64_t texture_address) { (void)texture_address; }
    // Ensure GPU-rendered texture contents are copied back to guest memory before CPU ReadTexels.
    virtual void on_texture_read_texels(const NvnTexture &, uint32_t, uint32_t, uint32_t) {}

    virtual void on_program_set_shaders(const NvnProgramInfo &program) { (void)program; }
    virtual void on_program_finalize(uint64_t serial) { (void)serial; }

    // Submit a linearized canonical NVN command stream (ending in OP_END).
    // Returns a monotonic fence ticket that becomes signaled once the GPU finishes.
    virtual uint64_t submit_commands(uint64_t queue_addr, uint32_t origin_mode,
                                     std::span<const uint8_t> stream) = 0;
    virtual void flush_queue(uint64_t queue_addr) { (void)queue_addr; }
    virtual void finish_queue(uint64_t queue_addr) { (void)queue_addr; }
    virtual void poll_host_events() {}
    // Drain pending OS window/mouse input events on the window thread right before camera sampling.
    virtual void pump_window_events() {}

    // Wait for a previously issued submission fence ticket.
    // Returns an NVNsyncWaitResult value.
    virtual uint32_t wait_fence(uint64_t fence_ticket, uint64_t timeout_ns) {
        (void)fence_ticket; (void)timeout_ns;
        return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
    }

    // Present a swapchain texture and pace to the target refresh interval (60 Hz).
    virtual void present_texture(uint64_t queue_addr, uint64_t window_addr,
                                 const NvnTexture &texture, int32_t interval,
                                 const NVNrectangle &crop) {
        (void)queue_addr; (void)window_addr; (void)texture; (void)interval; (void)crop;
    }

    // Optional live physical input polling from the window/gamepad backend.
    virtual bool poll_input(NpadLiveState &out) {
        (void)out;
        return false;
    }

    // An asynchronous backend may take this stream and return a recycled buffer
    // in its place. The caller keeps ownership of the resulting scratch buffer.
    virtual uint64_t submit_owned_commands(uint64_t queue_addr, uint32_t origin_mode,
                                           std::vector<uint8_t> &stream) {
        return submit_commands(queue_addr, origin_mode, stream);
    }
};

} // namespace pc_aot
