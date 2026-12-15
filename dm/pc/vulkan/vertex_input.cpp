// SPDX-License-Identifier: GPL-3.0-or-later
// Vertex format mapping adapted from kart-recomp v0.2.1.
#include "vertex_input.h"
#include "nvn.h"

#include <array>

namespace {
VkFormat vertex_format(uint32_t f, bool* exact) {
    bool ex = true;
    VkFormat r = VK_FORMAT_UNDEFINED;
    switch (f) {
    // 8-bit
    case NVN_FORMAT_R8: r = VK_FORMAT_R8_UNORM; break;
    case NVN_FORMAT_R8SN: r = VK_FORMAT_R8_SNORM; break;
    case NVN_FORMAT_R8UI: r = VK_FORMAT_R8_UINT; break;
    case NVN_FORMAT_R8I: r = VK_FORMAT_R8_SINT; break;
    case NVN_FORMAT_R8_UI2F: r = VK_FORMAT_R8_USCALED; break;
    case NVN_FORMAT_R8_I2F: r = VK_FORMAT_R8_SSCALED; break;
    case NVN_FORMAT_RG8: r = VK_FORMAT_R8G8_UNORM; break;
    case NVN_FORMAT_RG8SN: r = VK_FORMAT_R8G8_SNORM; break;
    case NVN_FORMAT_RG8UI: r = VK_FORMAT_R8G8_UINT; break;
    case NVN_FORMAT_RG8I: r = VK_FORMAT_R8G8_SINT; break;
    case NVN_FORMAT_RG8_UI2F: r = VK_FORMAT_R8G8_USCALED; break;
    case NVN_FORMAT_RG8_I2F: r = VK_FORMAT_R8G8_SSCALED; break;
    case NVN_FORMAT_RGB8: r = VK_FORMAT_R8G8B8_UNORM; break;
    case NVN_FORMAT_RGB8SN: r = VK_FORMAT_R8G8B8_SNORM; break;
    case NVN_FORMAT_RGB8UI: r = VK_FORMAT_R8G8B8_UINT; break;
    case NVN_FORMAT_RGB8I: r = VK_FORMAT_R8G8B8_SINT; break;
    case NVN_FORMAT_RGB8_UI2F: r = VK_FORMAT_R8G8B8_USCALED; break;
    case NVN_FORMAT_RGB8_I2F: r = VK_FORMAT_R8G8B8_SSCALED; break;
    case NVN_FORMAT_RGBX8: case NVN_FORMAT_RGBA8: r = VK_FORMAT_R8G8B8A8_UNORM; ex = f == NVN_FORMAT_RGBA8; break;
    case NVN_FORMAT_RGBX8SN: case NVN_FORMAT_RGBA8SN: r = VK_FORMAT_R8G8B8A8_SNORM; ex = f == NVN_FORMAT_RGBA8SN; break;
    case NVN_FORMAT_RGBX8UI: case NVN_FORMAT_RGBA8UI: r = VK_FORMAT_R8G8B8A8_UINT; ex = f == NVN_FORMAT_RGBA8UI; break;
    case NVN_FORMAT_RGBX8I: case NVN_FORMAT_RGBA8I: r = VK_FORMAT_R8G8B8A8_SINT; ex = f == NVN_FORMAT_RGBA8I; break;
    case NVN_FORMAT_RGBA8_UI2F: r = VK_FORMAT_R8G8B8A8_USCALED; break;
    case NVN_FORMAT_RGBA8_I2F: r = VK_FORMAT_R8G8B8A8_SSCALED; break;
    case NVN_FORMAT_BGRA8: case NVN_FORMAT_BGRX8: r = VK_FORMAT_B8G8R8A8_UNORM; ex = f == NVN_FORMAT_BGRA8; break;
    case NVN_FORMAT_RGBA8_SRGB: case NVN_FORMAT_RGBX8_SRGB: r = VK_FORMAT_R8G8B8A8_SRGB; ex = f == NVN_FORMAT_RGBA8_SRGB; break;
    case NVN_FORMAT_BGRA8_SRGB: case NVN_FORMAT_BGRX8_SRGB: r = VK_FORMAT_B8G8R8A8_SRGB; ex = f == NVN_FORMAT_BGRA8_SRGB; break;
    // 16-bit
    case NVN_FORMAT_R16F: r = VK_FORMAT_R16_SFLOAT; break;
    case NVN_FORMAT_R16: r = VK_FORMAT_R16_UNORM; break;
    case NVN_FORMAT_R16SN: r = VK_FORMAT_R16_SNORM; break;
    case NVN_FORMAT_R16UI: r = VK_FORMAT_R16_UINT; break;
    case NVN_FORMAT_R16I: r = VK_FORMAT_R16_SINT; break;
    case NVN_FORMAT_R16_UI2F: r = VK_FORMAT_R16_USCALED; break;
    case NVN_FORMAT_R16_I2F: r = VK_FORMAT_R16_SSCALED; break;
    case NVN_FORMAT_RG16F: r = VK_FORMAT_R16G16_SFLOAT; break;
    case NVN_FORMAT_RG16: r = VK_FORMAT_R16G16_UNORM; break;
    case NVN_FORMAT_RG16SN: r = VK_FORMAT_R16G16_SNORM; break;
    case NVN_FORMAT_RG16UI: r = VK_FORMAT_R16G16_UINT; break;
    case NVN_FORMAT_RG16I: r = VK_FORMAT_R16G16_SINT; break;
    case NVN_FORMAT_RG16_UI2F: r = VK_FORMAT_R16G16_USCALED; break;
    case NVN_FORMAT_RG16_I2F: r = VK_FORMAT_R16G16_SSCALED; break;
    case NVN_FORMAT_RGB16F: r = VK_FORMAT_R16G16B16_SFLOAT; break;
    case NVN_FORMAT_RGB16: r = VK_FORMAT_R16G16B16_UNORM; break;
    case NVN_FORMAT_RGB16SN: r = VK_FORMAT_R16G16B16_SNORM; break;
    case NVN_FORMAT_RGB16UI: r = VK_FORMAT_R16G16B16_UINT; break;
    case NVN_FORMAT_RGB16I: r = VK_FORMAT_R16G16B16_SINT; break;
    case NVN_FORMAT_RGB16_UI2F: r = VK_FORMAT_R16G16B16_USCALED; break;
    case NVN_FORMAT_RGB16_I2F: r = VK_FORMAT_R16G16B16_SSCALED; break;
    case NVN_FORMAT_RGBA16F: case NVN_FORMAT_RGBX16F: r = VK_FORMAT_R16G16B16A16_SFLOAT; ex = f == NVN_FORMAT_RGBA16F; break;
    case NVN_FORMAT_RGBA16: case NVN_FORMAT_RGBX16: r = VK_FORMAT_R16G16B16A16_UNORM; ex = f == NVN_FORMAT_RGBA16; break;
    case NVN_FORMAT_RGBA16SN: case NVN_FORMAT_RGBX16SN: r = VK_FORMAT_R16G16B16A16_SNORM; ex = f == NVN_FORMAT_RGBA16SN; break;
    case NVN_FORMAT_RGBA16UI: case NVN_FORMAT_RGBX16UI: r = VK_FORMAT_R16G16B16A16_UINT; ex = f == NVN_FORMAT_RGBA16UI; break;
    case NVN_FORMAT_RGBA16I: case NVN_FORMAT_RGBX16I: r = VK_FORMAT_R16G16B16A16_SINT; ex = f == NVN_FORMAT_RGBA16I; break;
    case NVN_FORMAT_RGBA16_UI2F: r = VK_FORMAT_R16G16B16A16_USCALED; break;
    case NVN_FORMAT_RGBA16_I2F: r = VK_FORMAT_R16G16B16A16_SSCALED; break;
    // 32-bit (Vulkan has no 32-bit scaled formats: UI2F / I2F map to UINT / SINT and the shader must convert)
    case NVN_FORMAT_R32F: r = VK_FORMAT_R32_SFLOAT; break;
    case NVN_FORMAT_R32UI: r = VK_FORMAT_R32_UINT; break;
    case NVN_FORMAT_R32I: r = VK_FORMAT_R32_SINT; break;
    case NVN_FORMAT_R32_UI2F: r = VK_FORMAT_R32_UINT; ex = false; break;
    case NVN_FORMAT_R32_I2F: r = VK_FORMAT_R32_SINT; ex = false; break;
    case NVN_FORMAT_RG32F: r = VK_FORMAT_R32G32_SFLOAT; break;
    case NVN_FORMAT_RG32UI: r = VK_FORMAT_R32G32_UINT; break;
    case NVN_FORMAT_RG32I: r = VK_FORMAT_R32G32_SINT; break;
    case NVN_FORMAT_RG32_UI2F: r = VK_FORMAT_R32G32_UINT; ex = false; break;
    case NVN_FORMAT_RG32_I2F: r = VK_FORMAT_R32G32_SINT; ex = false; break;
    case NVN_FORMAT_RGB32F: r = VK_FORMAT_R32G32B32_SFLOAT; break;
    case NVN_FORMAT_RGB32UI: r = VK_FORMAT_R32G32B32_UINT; break;
    case NVN_FORMAT_RGB32I: r = VK_FORMAT_R32G32B32_SINT; break;
    case NVN_FORMAT_RGB32_UI2F: r = VK_FORMAT_R32G32B32_UINT; ex = false; break;
    case NVN_FORMAT_RGB32_I2F: r = VK_FORMAT_R32G32B32_SINT; ex = false; break;
    case NVN_FORMAT_RGBA32F: case NVN_FORMAT_RGBX32F: r = VK_FORMAT_R32G32B32A32_SFLOAT; ex = f == NVN_FORMAT_RGBA32F; break;
    case NVN_FORMAT_RGBA32UI: case NVN_FORMAT_RGBX32UI: r = VK_FORMAT_R32G32B32A32_UINT; ex = f == NVN_FORMAT_RGBA32UI; break;
    case NVN_FORMAT_RGBA32I: case NVN_FORMAT_RGBX32I: r = VK_FORMAT_R32G32B32A32_SINT; ex = f == NVN_FORMAT_RGBA32I; break;
    case NVN_FORMAT_RGBA32_UI2F: r = VK_FORMAT_R32G32B32A32_UINT; ex = false; break;
    case NVN_FORMAT_RGBA32_I2F: r = VK_FORMAT_R32G32B32A32_SINT; ex = false; break;
    // packed 32-bit (NVN RGB10A2: R in the low 10 bits = A2B10G10R10 in Vulkan)
    case NVN_FORMAT_RGB10A2: r = VK_FORMAT_A2B10G10R10_UNORM_PACK32; break;
    case NVN_FORMAT_RGB10A2SN: r = VK_FORMAT_A2B10G10R10_SNORM_PACK32; break;
    case NVN_FORMAT_RGB10A2UI: r = VK_FORMAT_A2B10G10R10_UINT_PACK32; break;
    case NVN_FORMAT_RGB10A2I: r = VK_FORMAT_A2B10G10R10_SINT_PACK32; break;
    case NVN_FORMAT_RGB10A2_UI2F: r = VK_FORMAT_A2B10G10R10_USCALED_PACK32; break;
    case NVN_FORMAT_RGB10A2_I2F: r = VK_FORMAT_A2B10G10R10_SSCALED_PACK32; break;
    case NVN_FORMAT_R11G11B10F: r = VK_FORMAT_B10G11R11_UFLOAT_PACK32; break;
    // packed 16-bit: not vertex formats in practice, logical image-format equivalents
    case NVN_FORMAT_RGBA4: r = VK_FORMAT_R4G4B4A4_UNORM_PACK16; ex = false; break;
    case NVN_FORMAT_RGB565: r = VK_FORMAT_R5G6B5_UNORM_PACK16; ex = false; break;
    case NVN_FORMAT_RGB5A1: r = VK_FORMAT_R5G5B5A1_UNORM_PACK16; ex = false; break;
    case NVN_FORMAT_BGR565: r = VK_FORMAT_B5G6R5_UNORM_PACK16; ex = false; break;
    case NVN_FORMAT_BGR5A1: r = VK_FORMAT_B5G5R5A1_UNORM_PACK16; ex = false; break;
    case NVN_FORMAT_A1BGR5: r = VK_FORMAT_A1B5G5R5_UNORM_PACK16; ex = false; break;
    default: ex = false; break;
    }
    if (exact) *exact = ex;
    return r;
}

const std::array<VkFormat, 256> &vertex_format_lut() {
    static const std::array<VkFormat, 256> lut = [] {
        std::array<VkFormat, 256> table{};
        for (uint32_t f = 0; f < 256; ++f) {
            bool ex = false;
            const VkFormat vk = vertex_format(f, &ex);
            table[f] = ex ? vk : VK_FORMAT_UNDEFINED;
        }
        return table;
    }();
    return lut;
}
}

VkFormat pc_nvn_vertex_format(uint32_t nvn_format) {
    if (nvn_format < 256) return vertex_format_lut()[nvn_format];
    bool ex = false;
    const VkFormat vk = vertex_format(nvn_format, &ex);
    return ex ? vk : VK_FORMAT_UNDEFINED;
}

const char *pc_nvn_vertex_input(VkPhysicalDevice gpu, const pc_nvn_vertex_state *state,
                                uint32_t max_divisor, pc_vk_vertex_input *output) {
    if (!gpu || !state || !output) return "Missing NVN vertex input state";
    *output = {};
    auto &info = output->info;
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    info.pVertexBindingDescriptions = output->bindings;
    info.pVertexAttributeDescriptions = output->attributes;

    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(gpu, &properties);
    const auto &limits = properties.limits;
    std::array<bool, PC_NVN_STREAMS> used{};
    for (uint32_t location = 0; location < PC_NVN_ATTRIBUTES; ++location) {
        const auto &attribute = state->attributes[location];
        if (!attribute.format) continue;
        if (location >= limits.maxVertexInputAttributes || attribute.stream >= PC_NVN_STREAMS ||
            attribute.stream >= limits.maxVertexInputBindings ||
            attribute.offset > limits.maxVertexInputAttributeOffset)
            return "NVN vertex attribute exceeds Vulkan device limits";
        bool exact;
        const auto format = vertex_format(attribute.format, &exact);
        if (!exact || format == VK_FORMAT_UNDEFINED)
            return "NVN vertex attribute requires format conversion";
        VkFormatProperties format_properties;
        vkGetPhysicalDeviceFormatProperties(gpu, format, &format_properties);
        if (!(format_properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT))
            return "NVN vertex format is unsupported by the Vulkan device";
        output->attributes[info.vertexAttributeDescriptionCount++] =
            {location, attribute.stream, format, attribute.offset};
        used[attribute.stream] = true;
    }

    auto &divisor_info = output->divisor_info;
    divisor_info.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT;
    divisor_info.pVertexBindingDivisors = output->divisors;
    for (uint32_t slot = 0; slot < PC_NVN_STREAMS; ++slot) {
        if (!used[slot]) continue;
        const auto &stream = state->streams[slot];
        if (stream.stride > limits.maxVertexInputBindingStride)
            return "NVN vertex stride exceeds Vulkan device limits";
        if (stream.divisor > 1) {
            if (stream.divisor > max_divisor) return "NVN instance divisor is unsupported by the Vulkan device";
            output->divisors[divisor_info.vertexBindingDivisorCount++] = {slot, stream.divisor};
        }
        output->bindings[info.vertexBindingDescriptionCount++] =
            {slot, stream.stride, stream.divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    }
    if (divisor_info.vertexBindingDivisorCount) info.pNext = &divisor_info;
    return nullptr;
}
