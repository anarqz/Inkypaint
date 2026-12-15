// SPDX-License-Identifier: GPL-3.0-or-later
#include "sampler.h"

#include "nvn.h"
#include "pipeline_state.h"

#include <algorithm>
#include <stdexcept>

namespace nvk {
namespace {

VkSamplerAddressMode wrap_mode(uint8_t w) {
    switch (w) {
    case NVN_WRAP_MODE_CLAMP:
    case NVN_WRAP_MODE_CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case NVN_WRAP_MODE_REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case NVN_WRAP_MODE_MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case NVN_WRAP_MODE_MIRROR_CLAMP:
    case NVN_WRAP_MODE_MIRROR_CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case NVN_WRAP_MODE_CLAMP_TO_BORDER:
    case NVN_WRAP_MODE_MIRROR_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkFilter min_filter(uint8_t f) {
    switch (f) {
    case NVN_MIN_FILTER_NEAREST:
    case NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST:
    case NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR: return VK_FILTER_NEAREST;
    default: return VK_FILTER_LINEAR;
    }
}

VkSamplerMipmapMode mip_mode(uint8_t f) {
    switch (f) {
    case NVN_MIN_FILTER_NEAREST:
    case NVN_MIN_FILTER_LINEAR:
    case NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST:
    case NVN_MIN_FILTER_LINEAR_MIPMAP_NEAREST: return VK_SAMPLER_MIPMAP_MODE_NEAREST;
    default: return VK_SAMPLER_MIPMAP_MODE_LINEAR;
    }
}

VkBorderColor border_color(const std::array<float, 4> &b) {
    const bool white = b[0] > 0.5f && b[1] > 0.5f && b[2] > 0.5f;
    if (white) return VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    return b[3] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
}

} // namespace

SamplerCache::~SamplerCache() { destroy(); }

void SamplerCache::init(VkDevice device, float max_anisotropy, bool enable_anisotropy,
                        float anisotropy_override, float lod_bias_offset, float max_lod_bias) {
    destroy();
    device_ = device;
    max_anisotropy_ = std::max(1.0f, max_anisotropy);
    enable_anisotropy_ = enable_anisotropy;
    anisotropy_override_ = anisotropy_override;
    lod_bias_offset_ = lod_bias_offset;
    max_lod_bias_ = std::max(1.0f, max_lod_bias);
}

void SamplerCache::destroy() {
    if (device_) {
        for (const auto &[k, sampler] : cache_)
            if (sampler) vkDestroySampler(device_, sampler, nullptr);
    }
    cache_.clear();
    default_sampler_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
}

VkSampler SamplerCache::get(const pc_aot::SamplerState &state, bool allow_3d_overrides) {
    const bool is_compare = state.compare_mode == NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE;
    const bool trilinear = state.mag_filter == NVN_MAG_FILTER_LINEAR &&
                           state.min_filter == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR;
    const bool apply_3d = allow_3d_overrides && trilinear && !is_compare &&
                          (anisotropy_override_ > 0.0f || lod_bias_offset_ != 0.0f);
    const Key key{state, apply_3d ? uint8_t(1) : uint8_t(0)};
    if (const auto it = cache_.find(key); it != cache_.end()) return it->second;

    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = state.mag_filter == NVN_MAG_FILTER_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    info.minFilter = min_filter(state.min_filter);
    info.mipmapMode = mip_mode(state.min_filter);
    info.addressModeU = wrap_mode(state.wrap_s);
    info.addressModeV = wrap_mode(state.wrap_t);
    info.addressModeW = wrap_mode(state.wrap_r);
    const bool no_mips = (state.min_filter == NVN_MIN_FILTER_NEAREST || state.min_filter == NVN_MIN_FILTER_LINEAR);
    const float raw_bias = apply_3d ? (state.lod_bias + lod_bias_offset_) : state.lod_bias;
    info.mipLodBias = std::clamp(raw_bias, -max_lod_bias_, max_lod_bias_);
    const float wanted_aniso = (apply_3d && anisotropy_override_ > 0.0f)
        ? (anisotropy_override_ <= 1.0f ? 1.0f : std::max(state.anisotropy, anisotropy_override_))
        : state.anisotropy;
    const float aniso = std::clamp(wanted_aniso, 1.0f, max_anisotropy_);
    info.anisotropyEnable = (enable_anisotropy_ && aniso > 1.0f && !no_mips && !is_compare) ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = info.anisotropyEnable ? aniso : 1.0f;
    info.compareEnable = is_compare ? VK_TRUE : VK_FALSE;
    info.compareOp = compare_op(state.compare_func);
    info.minLod = no_mips ? 0.0f : state.min_lod;
    info.maxLod = no_mips ? 0.0f : std::max(state.min_lod, state.max_lod);
    info.borderColor = border_color(state.border);

    VkSampler sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(device_, &info, nullptr, &sampler) != VK_SUCCESS)
        throw std::runtime_error("vkCreateSampler failed");
    cache_.emplace(key, sampler);
    return sampler;
}

VkSampler SamplerCache::default_sampler() {
    if (default_sampler_ != VK_NULL_HANDLE) return default_sampler_;
    constexpr pc_aot::SamplerState def{
        NVN_MIN_FILTER_LINEAR, NVN_MAG_FILTER_LINEAR,
        NVN_WRAP_MODE_REPEAT, NVN_WRAP_MODE_REPEAT, NVN_WRAP_MODE_REPEAT,
        NVN_COMPARE_MODE_NONE, NVN_COMPARE_FUNC_LESS, 0,
        0.0f, 1000.0f, 0.0f, 1.0f, {}
    };
    default_sampler_ = get(def);
    return default_sampler_;
}

} // namespace nvk
