// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"
#include "ui_icons.h"

#include <array>
#include <limits>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr uint16_t IdentitySwizzle = 2 | (3 << 3) | (4 << 6) | (5 << 9);

// These hold guest addresses. Layout math is shared with the native nxnative
// NVN driver, including its packaged layouts and Tegra X1 block-linear tiling.
struct Builder {
    uint64_t device;
    NvnTextureState state;
    uint64_t packaged_data;
    std::array<uint8_t, 8> packaged_layout;
};
static_assert(sizeof(Builder) <= sizeof(NVNtextureBuilder));

void defaults(Ctx *context) {
    Builder builder{};
    builder.device = read_guest<uint64_t>(context, context->x[0]);
    builder.state.description.target = NVN_TEXTURE_TARGET_2D;
    builder.state.description.levels = 1;
    builder.state.swizzle = IdentitySwizzle;
    write_guest(context, context->x[0], builder);
}

void set_device(Ctx *context) { write_guest(context, context->x[0], context->x[1]); }

template<auto Member> void set_description(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    auto &value = builder.state.description.*Member;
    value = static_cast<std::remove_reference_t<decltype(value)>>(context->x[1]);
    write_guest(context, context->x[0], builder);
}

template<unsigned Dimensions> void set_dimensions(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    auto &description = builder.state.description;
    description.width = static_cast<uint32_t>(context->x[1]);
    description.height = Dimensions >= 2 ? static_cast<uint32_t>(context->x[2]) : 1;
    description.depth = Dimensions == 3 ? static_cast<uint32_t>(context->x[3]) : 1;
    write_guest(context, context->x[0], builder);
}

void set_storage(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    builder.state.pool = context->x[1];
    builder.state.offset = context->x[2];
    write_guest(context, context->x[0], builder);
}

void set_packaged_data(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    builder.packaged_data = context->x[1];
    write_guest(context, context->x[0], builder);
}

void get_packaged_data(Ctx *context) {
    context->x[0] = read_guest<Builder>(context, context->x[0]).packaged_data;
}

void get_packaged_layout(Ctx *context) {
    const auto builder = read_guest<Builder>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], builder.packaged_layout);
}

void get_zero_u32(Ctx *context) { context->x[0] = 0; }

template<typename Object> void get_sparse_tile_layout(Ctx *context) {
    const auto obj = read_guest<Object>(context, context->x[0]);
    NVNtextureSparseTileLayout out{};
    uint32_t tw = 0, th = 0, td = 0;
    out.numTiledLevels = static_cast<int>(nvn_tex_sparse_tiles(&obj.state.description, &tw, &th, &td));
    out.tileWidth = static_cast<int>(tw);
    out.tileHeight = static_cast<int>(th);
    out.tileDepth = static_cast<int>(td);
    write_guest(context, context->x[1], out);
}

void compare_textures(Ctx *context) {
    const auto a = read_guest<NvnTexture>(context, context->x[0]);
    const auto b = read_guest<NvnTexture>(context, context->x[1]);
    const bool eq = std::memcmp(&a.state.description, &b.state.description, sizeof a.state.description) == 0 &&
                    a.address == b.address && a.state.swizzle == b.state.swizzle;
    context->x[0] = eq ? 1u : 0u;
}

void compare_views(Ctx *context) {
    const auto a = read_guest<view_t>(context, context->x[0]);
    const auto b = read_guest<view_t>(context, context->x[1]);
    const bool eq = a.set_levels == b.set_levels && a.set_layers == b.set_layers &&
                    a.set_format == b.set_format && a.set_target == b.set_target &&
                    a.set_swizzle == b.set_swizzle && a.set_dsmode == b.set_dsmode &&
                    (!a.set_levels || (a.base_level == b.base_level && a.nlevels == b.nlevels)) &&
                    (!a.set_layers || (a.min_layer == b.min_layer && a.nlayers == b.nlayers)) &&
                    (!a.set_format || a.format == b.format) &&
                    (!a.set_target || a.target == b.target) &&
                    (!a.set_swizzle || std::memcmp(a.swz, b.swz, sizeof a.swz) == 0) &&
                    (!a.set_dsmode || a.dsmode == b.dsmode);
    context->x[0] = eq ? 1u : 0u;
}

void set_packaged_layout(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    builder.packaged_layout = context->x[1] ?
        read_guest<decltype(builder.packaged_layout)>(context, context->x[1]) : decltype(builder.packaged_layout){};
    const auto &bytes = builder.packaged_layout;
    builder.state.description.pkg_layout = context->x[1] ? 1 + (bytes[0] | ((bytes[1] & 15) << 8)) : 0;
    write_guest(context, context->x[0], builder);
}

void set_swizzle(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    builder.state.swizzle = 0;
    for (unsigned index = 0; index < 4; ++index)
        builder.state.swizzle |= (context->x[index + 1] & 7) << (3 * index);
    write_guest(context, context->x[0], builder);
}

void set_stencil(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    builder.state.stencil = context->x[1] == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL;
    write_guest(context, context->x[0], builder);
}

nvn_texlayout storage_layout(const nvn_texdesc &description) {
    // NVN1 exposes 16K 2D dimensions, 2048 layers and at most 15 mip levels.
    // Buffer textures use a different width limit, and linear stride is an
    // explicit byte count. Bound the layout math before shifting mip sizes.
    if (description.levels > 32 || description.height > 16384 || description.depth > 16384 ||
        (description.target != NVN_TEXTURE_TARGET_BUFFER && description.width > 16384))
        return {};
    nvn_texlayout layout{};
    nvn_tex_layout(&description, &layout);
    return layout;
}

template<auto Member> void get_builder_layout(Ctx *context) {
    const auto builder = read_guest<Builder>(context, context->x[0]);
    context->x[0] = storage_layout(builder.state.description).*Member;
}

template<typename Object, auto Member> void get_description(Ctx *context) {
    context->x[0] = read_guest<Object>(context, context->x[0]).state.description.*Member;
}

template<typename Object, auto Member> void get_state(Ctx *context) {
    context->x[0] = read_guest<Object>(context, context->x[0]).state.*Member;
}

template<typename Object> void get_swizzle(Ctx *context) {
    const auto state = read_guest<Object>(context, context->x[0]).state;
    for (unsigned index = 0; index < 4; ++index)
        if (context->x[index + 1])
            write_guest(context, context->x[index + 1], uint32_t(state.swizzle >> (3 * index)) & 7);
}

template<typename Object> void get_stencil(Ctx *context) {
    const auto state = read_guest<Object>(context, context->x[0]).state;
    context->x[0] = state.stencil ? NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL : NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH;
}

void initialize(Ctx *context) {
    const auto builder = read_guest<Builder>(context, context->x[1]);
    const auto &state = builder.state;
    NvnTexture texture{};
    texture.magic = TextureMagic;
    texture.state = state;
    texture.layout = storage_layout(state.description);
    if (!texture.layout.size || texture.layout.size > std::numeric_limits<size_t>::max()) {
        context->x[0] = 0;
        return;
    }
    const auto size = static_cast<size_t>(texture.layout.size);
    auto &host = horizon(context);
    auto &arena = host.arena;
    if (state.pool) {
        const auto pool = read_guest<Pool>(context, state.pool);
        if (pool.magic != PoolMagic || state.offset > pool.size || size > pool.size - state.offset) {
            context->x[0] = 0;
            return;
        }
        texture.address = pool.storage + state.offset;
    }
    const uint8_t *packaged_ptr = nullptr;
    if (builder.packaged_data) {
        const auto source = arena.readable_prefix(builder.packaged_data, size);
        if (source.size() != size || !texture.address ||
            !host.virtual_memory.upload(arena, texture.address, source)) {
            context->x[0] = 0;
            return;
        }
        packaged_ptr = source.data();
        texture.state.has_packaged_data = true;
        if (auto *backend = host.gpu_backend)
            backend->on_texture_write_texels(texture.address);
    }
    texture.serial = host.next_texture_serial.fetch_add(1, std::memory_order_relaxed);
    write_guest(context, context->x[0], texture);
    ui_icons_on_texture_init(host, context->x[0], texture, packaged_ptr, size);
    context->x[0] = 1;
}

void finalize(Ctx *context) {
    ui_icons_on_texture_finalize(context->x[0]);
    write_guest(context, context->x[0], NvnTexture{});
}

void get_address(Ctx *context) {
    context->x[0] = read_guest<NvnTexture>(context, context->x[0]).address;
}

void get_storage_size(Ctx *context) {
    context->x[0] = static_cast<uint32_t>(read_guest<NvnTexture>(context, context->x[0]).layout.size);
}

void get_device(Ctx *context) { context->x[0] = read_guest<uint64_t>(context, context->x[0]); }

template<uint32_t Value> void get_storage_class(Ctx *context) {
    // These classes select guest hardware page kinds. The portable backing
    // uses the same class values as nxnative's host.
    context->x[0] = Value;
}

template<typename Object> void get_zcull_size(Ctx *context) {
    const auto d = read_guest<Object>(context, context->x[0]).state.description;
    const uint64_t tiles = ((uint64_t(d.width) + 31) / 32) * ((uint64_t(d.height) + 31) / 32) *
        std::max(d.depth, 1u);
    context->x[0] = tiles ? ((tiles * 8 + 255) & ~uint64_t(255)) : 256;
}

template<typename Object> void get_view_offset(Ctx *context) {
    const auto object = read_guest<Object>(context, context->x[0]);
    const auto view = context->x[1] ? read_guest<view_t>(context, context->x[1]) : view_t{};
    const auto &description = object.state.description;
    uint64_t offset = 0;
    if (view.set_levels && view.base_level < description.levels && view.base_level < 32)
        offset = nvn_tex_level_offset(&description, view.base_level);
    if (view.set_layers) {
        if constexpr (std::is_same_v<Object, NvnTexture>)
            offset += uint64_t(view.min_layer) * object.layout.layer_size;
        else
            offset += uint64_t(view.min_layer) * storage_layout(description).layer_size;
    }
    context->x[0] = offset;
}

void view_defaults(Ctx *context) { write_guest(context, context->x[0], view_t{}); }

void view_levels(Ctx *context) {
    auto view = read_guest<view_t>(context, context->x[0]);
    view.set_levels = 1;
    view.base_level = static_cast<uint8_t>(context->x[1]);
    view.nlevels = static_cast<uint8_t>(context->x[2]);
    write_guest(context, context->x[0], view);
}

void view_layers(Ctx *context) {
    auto view = read_guest<view_t>(context, context->x[0]);
    view.set_layers = 1;
    view.min_layer = static_cast<uint16_t>(context->x[1]);
    view.nlayers = static_cast<uint16_t>(context->x[2]);
    write_guest(context, context->x[0], view);
}

void view_format(Ctx *context) {
    auto view = read_guest<view_t>(context, context->x[0]);
    view.set_format = 1;
    view.format = static_cast<uint16_t>(context->x[1]);
    write_guest(context, context->x[0], view);
}

void view_target(Ctx *context) {
    auto view = read_guest<view_t>(context, context->x[0]);
    view.set_target = 1;
    view.target = static_cast<uint8_t>(context->x[1]);
    write_guest(context, context->x[0], view);
}

void view_stencil(Ctx *context) {
    auto view = read_guest<view_t>(context, context->x[0]);
    view.set_dsmode = 1;
    view.dsmode = static_cast<uint8_t>(context->x[1]);
    write_guest(context, context->x[0], view);
}

void view_swizzle(Ctx *context) {
    auto view = read_guest<view_t>(context, context->x[0]);
    view.set_swizzle = 1;
    for (unsigned channel = 0; channel < 4; ++channel)
        view.swz[channel] = context->x[channel + 1] & 7;
    write_guest(context, context->x[0], view);
}

template<auto Base, auto Count, bool Levels> void get_view_range(Ctx *context) {
    const auto view = read_guest<view_t>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], int32_t(view.*Base));
    if (context->x[2]) write_guest(context, context->x[2], int32_t(view.*Count));
    context->x[0] = Levels ? uint32_t(view.set_levels) : uint32_t(view.set_layers);
}

void get_view_format(Ctx *context) {
    const auto view = read_guest<view_t>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], uint32_t(view.format));
    context->x[0] = view.set_format;
}

void get_view_target(Ctx *context) {
    const auto view = read_guest<view_t>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], uint32_t(view.target));
    context->x[0] = view.set_target;
}

void get_view_stencil(Ctx *context) {
    const auto view = read_guest<view_t>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], uint32_t(view.dsmode));
    context->x[0] = view.set_dsmode;
}

void get_view_swizzle(Ctx *context) {
    const auto view = read_guest<view_t>(context, context->x[0]);
    for (unsigned channel = 0; channel < 4; ++channel)
        if (context->x[channel + 1])
            write_guest(context, context->x[channel + 1],
                        view.set_swizzle ? uint32_t(view.swz[channel]) : NVN_TEXTURE_SWIZZLE_R + channel);
    context->x[0] = view.set_swizzle;
}

template<bool Image> void register_texture(Ctx *context) {
    const auto pool_address = context->x[0];
    const auto pool = read_guest<DescriptorPool>(context, pool_address);
    const auto index = static_cast<uint32_t>(context->x[1]);
    auto &host = horizon(context);
    std::lock_guard lock(host.mutex);
    const auto pool_entry = host.texture_descriptors.find(pool_address);
    if (pool_entry == host.texture_descriptors.end() || index >= pool.count)
        throw std::runtime_error("NVN texture descriptor index is outside its initialized pool");
    auto &descriptors = pool_entry->second;
    auto mark_dirty = [&] {
        if (host.dirty_texture_slots.size() < 2048) {
            host.dirty_texture_slots.push_back({pool_address, index});
        } else {
            host.dirty_texture_slots.clear();
            ++host.texture_pool_reset_gen;
        }
        host.texture_pool_dirty_gen = host.texture_pool_gen.fetch_add(1, std::memory_order_release) + 1;
    };
    if (!context->x[2]) {
        if (descriptors.erase(index)) mark_dirty();
        return;
    }

    // Descriptor slots retain the texture and view snapshot. The guest can
    // change a view object immediately after registering it.
    auto texture = read_guest<NvnTexture>(context, context->x[2]);
    if (texture.magic != TextureMagic) throw std::runtime_error("Invalid NVN texture descriptor");
    if constexpr (Image) texture.state.description.flags |= NVN_TEXTURE_FLAGS_IMAGE;
    else ui_icons_on_texture_registered(context->x[2], texture, index);
    const auto view = context->x[3] ? read_guest<view_t>(context, context->x[3]) : view_t{};
    const TextureDescriptor td{texture, view};
    if (const auto existing = descriptors.find(index);
        existing != descriptors.end() &&
        std::memcmp(&existing->second, &td, sizeof td) == 0) {
        return;
    }
    descriptors.insert_or_assign(index, td);
    mark_dirty();
}

void debug_label(Ctx *) {
    // Like nxnative on macOS, a label does not change texture state.
}

struct Entry { std::string_view name; GuestFn function; };
using D = nvn_texdesc;
constexpr Entry Entries[] = {
    {"nvnTextureBuilderSetDevice", set_device},
    {"nvnTextureBuilderSetDefaults", defaults},
    {"nvnTextureBuilderSetFlags", set_description<&D::flags>},
    {"nvnTextureBuilderSetTarget", set_description<&D::target>},
    {"nvnTextureBuilderSetWidth", set_description<&D::width>},
    {"nvnTextureBuilderSetHeight", set_description<&D::height>},
    {"nvnTextureBuilderSetDepth", set_description<&D::depth>},
    {"nvnTextureBuilderSetSize1D", set_dimensions<1>},
    {"nvnTextureBuilderSetSize2D", set_dimensions<2>},
    {"nvnTextureBuilderSetSize3D", set_dimensions<3>},
    {"nvnTextureBuilderSetLevels", set_description<&D::levels>},
    {"nvnTextureBuilderSetFormat", set_description<&D::format>},
    {"nvnTextureBuilderSetSamples", set_description<&D::samples>},
    {"nvnTextureBuilderSetStride", set_description<&D::stride>},
    {"nvnTextureBuilderSetStorage", set_storage},
    {"nvnTextureBuilderSetPackagedTextureData", set_packaged_data},
    {"nvnTextureBuilderSetPackagedTextureLayout", set_packaged_layout},
    {"nvnTextureBuilderGetPackagedTextureData", get_packaged_data},
    {"nvnTextureBuilderGetPackagedTextureLayout", get_packaged_layout},
    {"nvnTextureBuilderSetGLTextureName", debug_label},
    {"nvnTextureBuilderGetGLTextureName", get_zero_u32},
    {"nvnTextureBuilderGetSparseTileLayout", get_sparse_tile_layout<Builder>},
    {"nvnTextureBuilderSetSwizzle", set_swizzle},
    {"nvnTextureBuilderSetDepthStencilMode", set_stencil},
    {"nvnTextureBuilderGetStorageSize", get_builder_layout<&nvn_texlayout::size>},
    {"nvnTextureBuilderGetStorageAlignment", get_builder_layout<&nvn_texlayout::align>},
    {"nvnTextureBuilderGetStorageClass", get_storage_class<0>},
    {"nvnTextureBuilderGetRawStorageClass", get_storage_class<1>},
    {"nvnTextureBuilderGetZCullStorageSize", get_zcull_size<Builder>},
    {"nvnTextureBuilderGetViewOffset", get_view_offset<Builder>},
    {"nvnTextureBuilderGetDevice", get_device},
    {"nvnTextureBuilderGetFlags", get_description<Builder, &D::flags>},
    {"nvnTextureBuilderGetTarget", get_description<Builder, &D::target>},
    {"nvnTextureBuilderGetWidth", get_description<Builder, &D::width>},
    {"nvnTextureBuilderGetHeight", get_description<Builder, &D::height>},
    {"nvnTextureBuilderGetDepth", get_description<Builder, &D::depth>},
    {"nvnTextureBuilderGetLevels", get_description<Builder, &D::levels>},
    {"nvnTextureBuilderGetFormat", get_description<Builder, &D::format>},
    {"nvnTextureBuilderGetSamples", get_description<Builder, &D::samples>},
    {"nvnTextureBuilderGetStride", get_description<Builder, &D::stride>},
    {"nvnTextureBuilderGetMemoryPool", get_state<Builder, &NvnTextureState::pool>},
    {"nvnTextureBuilderGetMemoryOffset", get_state<Builder, &NvnTextureState::offset>},
    {"nvnTextureBuilderGetSwizzle", get_swizzle<Builder>},
    {"nvnTextureBuilderGetDepthStencilMode", get_stencil<Builder>},
    {"nvnTextureInitialize", initialize},
    {"nvnTextureFinalize", finalize},
    {"nvnTextureSetDebugLabel", debug_label},
    {"nvnTextureGetFlags", get_description<NvnTexture, &D::flags>},
    {"nvnTextureGetTarget", get_description<NvnTexture, &D::target>},
    {"nvnTextureGetWidth", get_description<NvnTexture, &D::width>},
    {"nvnTextureGetHeight", get_description<NvnTexture, &D::height>},
    {"nvnTextureGetDepth", get_description<NvnTexture, &D::depth>},
    {"nvnTextureGetLevels", get_description<NvnTexture, &D::levels>},
    {"nvnTextureGetFormat", get_description<NvnTexture, &D::format>},
    {"nvnTextureGetSamples", get_description<NvnTexture, &D::samples>},
    {"nvnTextureGetStride", get_description<NvnTexture, &D::stride>},
    {"nvnTextureGetMemoryPool", get_state<NvnTexture, &NvnTextureState::pool>},
    {"nvnTextureGetMemoryOffset", get_state<NvnTexture, &NvnTextureState::offset>},
    {"nvnTextureGetStorageSize", get_storage_size},
    {"nvnTextureGetStorageClass", get_storage_class<0>},
    {"nvnTextureGetRawStorageClass", get_storage_class<1>},
    {"nvnTextureGetZCullStorageSize", get_zcull_size<NvnTexture>},
    {"nvnTextureGetViewOffset", get_view_offset<NvnTexture>},
    {"nvnTextureGetTextureAddress", get_address},
    {"nvnTextureGetSwizzle", get_swizzle<NvnTexture>},
    {"nvnTextureGetDepthStencilMode", get_stencil<NvnTexture>},
    {"nvnTextureGetSparseTileLayout", get_sparse_tile_layout<NvnTexture>},
    {"nvnTextureCompare", compare_textures},
    {"nvnTextureViewCompare", compare_views},
    {"nvnTexturePoolRegisterTexture", register_texture<false>},
    {"nvnTexturePoolRegisterImage", register_texture<true>},
    {"nvnTextureViewSetDefaults", view_defaults},
    {"nvnTextureViewSetLevels", view_levels},
    {"nvnTextureViewSetLayers", view_layers},
    {"nvnTextureViewSetFormat", view_format},
    {"nvnTextureViewSetTarget", view_target},
    {"nvnTextureViewSetDepthStencilMode", view_stencil},
    {"nvnTextureViewSetSwizzle", view_swizzle},
    {"nvnTextureViewGetLevels", get_view_range<&view_t::base_level, &view_t::nlevels, true>},
    {"nvnTextureViewGetLayers", get_view_range<&view_t::min_layer, &view_t::nlayers, false>},
    {"nvnTextureViewGetFormat", get_view_format},
    {"nvnTextureViewGetTarget", get_view_target},
    {"nvnTextureViewGetDepthStencilMode", get_view_stencil},
    {"nvnTextureViewGetSwizzle", get_view_swizzle},
};
} // namespace

std::pair<uint32_t, uint32_t> nvn_texture_extent(const Ctx *context, uint64_t address) {
    const auto texture = read_guest<NvnTexture>(context, address);
    if (texture.magic != TextureMagic) throw std::runtime_error("Invalid NVN window texture");
    return {texture.state.description.width, texture.state.description.height};
}

GuestFn nvn_texture_override(std::string_view name) {
    if (!name.starts_with("nvnTexture")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nvn_texels_override(name);
}
} // namespace pc_aot
