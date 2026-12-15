// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "nvn_sampler.h"

#include <cstring>
#include <unordered_map>
#include <vulkan/vulkan.h>

namespace nvk {

// Persistent cross-submission VkSampler cache (mirrors kart-recomp's sampler caching
// to avoid per-frame object creation and descriptor churn).
class SamplerCache {
public:
    SamplerCache() = default;
    ~SamplerCache();

    SamplerCache(const SamplerCache &) = delete;
    SamplerCache &operator=(const SamplerCache &) = delete;

    void init(VkDevice device, float max_anisotropy, bool enable_anisotropy,
              float anisotropy_override = 0.0f, float lod_bias_offset = 0.0f,
              float max_lod_bias = 15.0f);
    void destroy();

    VkSampler get(const pc_aot::SamplerState &state, bool allow_3d_overrides = false);
    VkSampler default_sampler();
    size_t size() const { return cache_.size(); }

private:
    struct Key {
        pc_aot::SamplerState state;
        uint8_t allow_3d = 0;
        bool operator==(const Key &other) const noexcept {
            return allow_3d == other.allow_3d && std::memcmp(&state, &other.state, sizeof state) == 0;
        }
    };
    struct KeyHash {
        size_t operator()(const Key &key) const noexcept {
            const auto *b = reinterpret_cast<const uint8_t *>(&key.state);
            uint64_t h = 14695981039346656037ull ^ key.allow_3d;
            for (size_t i = 0; i < sizeof key.state; ++i) {
                h ^= b[i];
                h *= 1099511628211ull;
            }
            return static_cast<size_t>(h);
        }
    };

    VkDevice device_ = VK_NULL_HANDLE;
    float max_anisotropy_ = 1.0f;
    bool enable_anisotropy_ = false;
    float anisotropy_override_ = 0.0f;
    float lod_bias_offset_ = 0.0f;
    float max_lod_bias_ = 15.0f;
    VkSampler default_sampler_ = VK_NULL_HANDLE;
    std::unordered_map<Key, VkSampler, KeyHash> cache_;
};

} // namespace nvk
