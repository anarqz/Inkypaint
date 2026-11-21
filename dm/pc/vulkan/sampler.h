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

    void init(VkDevice device, float max_anisotropy, bool enable_anisotropy);
    void destroy();

    VkSampler get(const pc_aot::SamplerState &state);
    VkSampler default_sampler();
    size_t size() const { return cache_.size(); }

private:
    struct Key {
        pc_aot::SamplerState state;
        bool operator==(const Key &other) const noexcept {
            return std::memcmp(&state, &other.state, sizeof state) == 0;
        }
    };
    struct KeyHash {
        size_t operator()(const Key &key) const noexcept {
            const auto *b = reinterpret_cast<const uint8_t *>(&key.state);
            uint64_t h = 14695981039346656037ull;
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
    std::unordered_map<Key, VkSampler, KeyHash> cache_;
};

} // namespace nvk
