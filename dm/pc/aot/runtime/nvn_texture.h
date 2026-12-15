// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "guest_runtime.h"

#include <string_view>
#include <unordered_map>

extern "C" {
#include "nvn_tex.h"
}
#include "nvn_obj.h"

namespace pc_aot {
inline constexpr uint32_t TextureMagic = 0x00584554;

struct NvnTextureState {
    nvn_texdesc description;
    uint64_t pool, offset;
    uint16_t swizzle;
    uint8_t stencil;
    uint8_t has_packaged_data;
};

struct NvnTexture {
    uint32_t magic;
    NvnTextureState state;
    nvn_texlayout layout;
    uint64_t address, serial;
};
static_assert(sizeof(NvnTexture) <= 0x80 && sizeof(NvnTexture) <= sizeof(NVNtexture));

struct TextureDescriptor {
    NvnTexture texture;
    view_t view;
};
using TextureDescriptors = std::unordered_map<uint64_t, std::unordered_map<uint32_t, TextureDescriptor>>;
GuestFn nvn_texels_override(std::string_view name);
} // namespace pc_aot
