// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "nvn_backend.h"

#include <cstdint>
#include <string>
#include <vulkan/vulkan.h>

namespace nvk {

// Native macOS Cocoa + CAMetalLayer window backed by VK_EXT_metal_surface.
// Zero third-party dependencies; works on both arm64 and x86_64 macOS.
class MacWindow {
public:
    MacWindow(uint32_t width, uint32_t height, const std::string &title);
    ~MacWindow();

    MacWindow(const MacWindow &) = delete;
    MacWindow &operator=(const MacWindow &) = delete;

    static const char *const *required_extensions(uint32_t &count);
    VkResult create_surface(VkInstance instance, VkSurfaceKHR *out_surface) const;
    void framebuffer_size(uint32_t &w, uint32_t &h) const;
    bool should_close() const;
    void poll_input(pc_aot::NpadLiveState &out);

private:
    struct Impl;
    Impl *impl_ = nullptr;
};

} // namespace nvk
