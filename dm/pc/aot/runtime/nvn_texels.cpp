// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"

extern "C" {
#include "nvn_deswizzle.h"
}

#include <algorithm>
#include <atomic>
#include <limits>

namespace pc_aot {
namespace {
constexpr uint32_t LinearFlags = NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET;

[[noreturn]] void invalid_region() {
    throw std::runtime_error("[RED] Invalid PC NVN texture transfer region");
}

size_t multiply(size_t a, size_t b) {
    if (b && a > std::numeric_limits<size_t>::max() / b) invalid_region();
    return a * b;
}

struct Subresource {
    uint64_t offset;
    uint32_t rows, row_bytes, slices;
    unsigned tile_h, tile_d;
};

Subresource subresource(const NvnTexture &texture, unsigned level, unsigned layer, int bpb) {
    const auto &d = texture.state.description;
    if (d.flags & LinearFlags) {
        if (d.target != NVN_TEXTURE_TARGET_2D || level || layer || !d.height)
            invalid_region();
        return {0, d.height, static_cast<uint32_t>(texture.layout.layer_size / d.height), 1, 0, 0};
    }
    Subresource sub{};
    uint32_t bytes_per_block;
    if (nvn_deswizzle_geom(&d, level, layer, &sub.row_bytes, &sub.rows, &sub.slices,
                           &sub.offset, &sub.tile_h, &sub.tile_d, &bytes_per_block) ||
        bytes_per_block != uint32_t(bpb))
        invalid_region();
    return sub;
}

template<bool Write, bool Strided> void transfer(Ctx *context) {
    const auto texture = read_guest<NvnTexture>(context, context->x[0]);
    const auto &d = texture.state.description;
    const auto view = context->x[1] ? read_guest<view_t>(context, context->x[1]) : view_t{};
    const auto region = read_guest<NVNcopyRegion>(context, context->x[2]);
    const auto cpu_address = context->x[3];
    const unsigned level = view.set_levels ? view.base_level : 0;
    const unsigned base_layer = view.set_layers ? view.min_layer : 0;
    const bool volume = d.target == NVN_TEXTURE_TARGET_3D;
    const bool linear = d.flags & LinearFlags;
    const unsigned images = region.depth ? region.depth : 1;
    if (texture.magic != TextureMagic || !texture.address || level >= d.levels || level >= 32 ||
        region.xoffset < 0 || region.yoffset < 0 || region.zoffset < 0 ||
        region.width < 0 || region.height < 0 || region.depth < 0)
        invalid_region();
    if (!region.width || !region.height) return;

    int block_width, block_height;
    const auto bpb = nvn_fmt_bpb(d.format, &block_width, &block_height);
    if (!bpb || region.xoffset % block_width || region.yoffset % block_height ||
        (linear && (block_width != 1 || block_height != 1 || images != 1)))
        invalid_region();
    const auto level_width = std::max(d.width >> level, 1u);
    const auto level_height = std::max(d.height >> level, 1u);
    if (uint64_t(region.xoffset) + region.width > level_width ||
        uint64_t(region.yoffset) + region.height > level_height)
        invalid_region();
    const unsigned x0 = (region.xoffset / block_width) * bpb;
    const unsigned y0 = region.yoffset / block_height;
    const unsigned bytes = ((region.width + block_width - 1) / block_width) * bpb;
    const unsigned rows = (region.height + block_height - 1) / block_height;

    const auto row_pitch = Strided && context->x[4] ? size_t(context->x[4]) : bytes;
    const auto image_pitch = Strided && context->x[5] ? size_t(context->x[5]) : multiply(row_pitch, rows);
    const auto last_row = multiply(rows - 1, row_pitch);
    const auto last_image = multiply(images - 1, image_pitch);
    if (row_pitch < bytes || last_row > SIZE_MAX - bytes || image_pitch < last_row + bytes ||
        last_image > SIZE_MAX - (last_row + bytes))
        invalid_region();

    auto &host = horizon(context);
    auto &memory = host.virtual_memory;
    auto &arena = host.arena;
    const auto cpu_size = last_image + last_row + bytes;
    const auto cpu = [&] {
        if constexpr (Write) return arena.readable_prefix(cpu_address, cpu_size);
        else return arena.writable(cpu_address, cpu_size);
    }();
    if (cpu.size() != cpu_size) invalid_region();

    const auto backing = memory.contiguous_backing(texture.address, texture.layout.size);
    const auto storage = [&] {
        if constexpr (Write) return backing ? arena.writable(backing, texture.layout.size) : std::span<uint8_t>{};
        else return backing ? arena.readable_prefix(backing, texture.layout.size) : std::span<const uint8_t>{};
    }();
    const bool contiguous = storage.size() == texture.layout.size;

    unsigned layer = volume ? 0 : base_layer + unsigned(region.zoffset);
    unsigned slice = volume ? unsigned(region.zoffset) : 0;
    const auto first = subresource(texture, level, layer, bpb);
    if ((volume && uint64_t(slice) + images > first.slices) ||
        (!volume && uint64_t(layer) + images > texture.layout.layers) ||
        (linear && (slice || layer)))
        invalid_region();
    if constexpr (!Write) {
        if (auto *backend = host.gpu_backend)
            backend->on_texture_read_texels(texture, level, layer, volume ? 1u : images);
    }

    if (contiguous && !linear && !x0 && !y0 && !slice && bytes == first.row_bytes && rows == first.rows &&
        (!volume || (images == first.slices && image_pitch == row_pitch * rows))) {
        // Reuse the native driver’s optimized whole-level path.
        const unsigned layers = volume ? 1 : images;
        for (unsigned image = 0; image < layers; ++image) {
            auto *linear_bytes = cpu.data() + size_t(image) * image_pitch;
            const auto result = [&] {
                if constexpr (Write) return nvn_swizzle(&d, level, layer + image, linear_bytes, row_pitch, storage.data());
                else return nvn_deswizzle(&d, level, layer + image, storage.data(), linear_bytes, row_pitch);
            }();
            if (result) invalid_region();
        }
        if constexpr (Write) {
            if (host.gpu_backend) host.gpu_backend->on_texture_write_texels(texture.address);
        }
        return;
    }

    const auto copy = [&](uint64_t offset, size_t position, size_t size) {
        if (offset > texture.layout.size || size > texture.layout.size - offset) invalid_region();
        const auto linear_bytes = cpu.subspan(position, size);
        if (contiguous) {
            if constexpr (Write) std::memmove(storage.data() + offset, linear_bytes.data(), size);
            else std::memmove(linear_bytes.data(), storage.data() + offset, size);
        } else {
            const auto address = texture.address + offset;
            if constexpr (Write) {
                if (!memory.upload(arena, address, linear_bytes)) invalid_region();
            } else {
                if (!memory.download(arena, address, linear_bytes)) invalid_region();
            }
        }
    };
    const auto gobs_bytes = linear ? 0 : nvn_tex_level_gobs(&d, level) * 64;
    for (unsigned image = 0; image < images; ++image) {
        const auto sub = image && !volume ? subresource(texture, level, layer + image, bpb) : first;
        const auto pitch = std::max(sub.row_bytes, gobs_bytes);
        if (uint64_t(x0) + bytes > sub.row_bytes || uint64_t(y0) + rows > sub.rows) invalid_region();
        for (unsigned y = 0; y < rows; ++y) {
            const auto position = size_t(image) * image_pitch + size_t(y) * row_pitch;
            if (linear) {
                copy(uint64_t(y0 + y) * pitch + x0, position, bytes);
                continue;
            }
            for (unsigned x = 0; x < bytes;) {
                // Each 16-byte segment is contiguous inside a Tegra GOB.
                const auto run = std::min(16 - (x0 + x) % 16, bytes - x);
                const auto offset = nvn_bl_offset(x0 + x, y0 + y, volume ? slice + image : 0,
                    pitch, sub.rows, sub.tile_h, sub.tile_d, nvn_gob_order(&d));
                copy(sub.offset + offset, position + x, run);
                x += run;
            }
        }
    }
    if constexpr (Write) {
        if (host.gpu_backend) host.gpu_backend->on_texture_write_texels(texture.address);
    }
}

template<std::memory_order Order> void cache_texels(Ctx *context) {
    const auto tex = read_guest<NvnTexture>(context, context->x[0]);
    if (tex.magic != TextureMagic)
        throw std::runtime_error("Invalid NVN texture for a cache operation");
    std::atomic_thread_fence(Order);
    if constexpr (Order == std::memory_order_release) {
        if (auto *b = horizon(context).gpu_backend; b && tex.address)
            b->on_texture_write_texels(tex.address);
    } else if constexpr (Order == std::memory_order_acquire) {
        if (auto *backend = horizon(context).gpu_backend; backend && tex.address) {
            const auto view = context->x[1] ? read_guest<view_t>(context, context->x[1]) : view_t{};
            const auto region = context->x[2] ? read_guest<NVNcopyRegion>(context, context->x[2]) : NVNcopyRegion{};
            if (region.zoffset < 0 || region.depth < 0) invalid_region();
            const uint32_t level = view.set_levels ? view.base_level : 0;
            const bool volume = tex.state.description.target == NVN_TEXTURE_TARGET_3D;
            const uint32_t layer = volume ? 0 : (view.set_layers ? view.min_layer : 0) + uint32_t(region.zoffset);
            backend->on_texture_read_texels(tex, level, layer, volume ? 1u : uint32_t(std::max(region.depth, 1)));
        }
    }
}
} // namespace

GuestFn nvn_texels_override(std::string_view name) {
    if (name == "nvnTextureWriteTexels") return transfer<true, false>;
    if (name == "nvnTextureWriteTexelsStrided") return transfer<true, true>;
    if (name == "nvnTextureReadTexels") return transfer<false, false>;
    if (name == "nvnTextureReadTexelsStrided") return transfer<false, true>;
    if (name == "nvnTextureFlushTexels") return cache_texels<std::memory_order_release>;
    if (name == "nvnTextureInvalidateTexels") return cache_texels<std::memory_order_acquire>;
    return nullptr;
}
} // namespace pc_aot
