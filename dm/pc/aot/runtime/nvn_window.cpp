// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"
#include "plugin_host.h"
#include "ui_icons.h"

#include "nvn.h"

#include <algorithm>
#include <array>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr uint32_t WindowMagic = 0x444e4957;
struct Builder {
    uint64_t device, native_window;
    std::array<uint64_t, 4> textures;
    int32_t count, active, interval;
};
struct Window {
    Builder settings;
    NVNrectangle crop;
    uint32_t magic, next, acquired;
};
static_assert(sizeof(Builder) <= sizeof(NVNwindowBuilder));
static_assert(sizeof(Window) <= sizeof(NVNwindow));

void defaults(Ctx *context) {
    Builder builder{};
    builder.device = read_guest<uint64_t>(context, context->x[0]);
    builder.interval = 1;
    write_guest(context, context->x[0], builder);
}

template<auto Member> void set_builder(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    auto &value = builder.*Member;
    value = static_cast<std::remove_reference_t<decltype(value)>>(context->x[1]);
    write_guest(context, context->x[0], builder);
}

template<auto Member> void get_builder(Ctx *context) {
    context->x[0] = read_guest<Builder>(context, context->x[0]).*Member;
}

void set_textures(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    builder.count = static_cast<int32_t>(context->x[1]);
    if (builder.count < 0 || builder.count > static_cast<int32_t>(builder.textures.size()))
        throw std::runtime_error("NVN window texture count is outside the supported range");
    builder.textures = {};
    if (builder.count) {
        const auto size = builder.count * sizeof(uint64_t);
        const auto input = horizon(context).arena.readable_prefix(context->x[2], size);
        if (input.size() != size) throw std::runtime_error("Invalid NVN window texture list");
        std::memcpy(builder.textures.data(), input.data(), size);
    }
    write_guest(context, context->x[0], builder);
}

void get_texture(Ctx *context) {
    const auto builder = read_guest<Builder>(context, context->x[0]);
    const auto index = static_cast<uint32_t>(context->x[1]);
    context->x[0] = index < builder.count && index < builder.textures.size() ? builder.textures[index] : 0;
}

int active_count(const Builder &builder) {
    return builder.active > 0 && builder.active < builder.count ? builder.active : builder.count;
}
void get_builder_active(Ctx *context) {
    context->x[0] = active_count(read_guest<Builder>(context, context->x[0]));
}

void initialize(Ctx *context) {
    const auto builder = read_guest<Builder>(context, context->x[1]);
    if (builder.count < 1 || builder.count > static_cast<int32_t>(builder.textures.size())) {
        context->x[0] = 0;
        return;
    }
    const auto extent = nvn_texture_extent(context, builder.textures[0]);
    for (int i = 1; i < builder.count; ++i) {
        if (nvn_texture_extent(context, builder.textures[i]) != extent) {
            context->x[0] = 0;
            return;
        }
    }
    const NVNrectangle crop{0, 0, static_cast<int>(extent.first), static_cast<int>(extent.second)};
    write_guest(context, context->x[0], Window{builder, crop, WindowMagic, 0, 0});
    context->x[0] = 1;
}

void finalize(Ctx *context) { write_guest(context, context->x[0], Window{}); }

template<auto Member> void set_window(Ctx *context) {
    auto window = read_guest<Window>(context, context->x[0]);
    auto &value = window.settings.*Member;
    value = static_cast<std::remove_reference_t<decltype(value)>>(context->x[1]);
    write_guest(context, context->x[0], window);
}

template<auto Member> void get_window(Ctx *context) {
    context->x[0] = read_guest<Window>(context, context->x[0]).settings.*Member;
}

void get_window_active(Ctx *context) {
    context->x[0] = active_count(read_guest<Window>(context, context->x[0]).settings);
}

void set_crop(Ctx *context) {
    auto window = read_guest<Window>(context, context->x[0]);
    window.crop = {static_cast<int>(context->x[1]), static_cast<int>(context->x[2]),
                   static_cast<int>(context->x[3]), static_cast<int>(context->x[4])};
    write_guest(context, context->x[0], window);
}

void get_crop(Ctx *context) {
    auto crop = read_guest<Window>(context, context->x[0]).crop;
    if (crop.width <= 0 || crop.height <= 0) {
        const auto settings = read_guest<Window>(context, context->x[0]).settings;
        const auto [width, height] = nvn_texture_extent(context, settings.textures[0]);
        crop = {0, 0, static_cast<int>(width), static_cast<int>(height)};
    }
    write_guest(context, context->x[1], crop);
}

uint32_t acquire(Ctx *context, uint64_t address, uint64_t sync_address, uint64_t output) {
    horizon(context).sync_dynamic_resolution();
    auto window = read_guest<Window>(context, address);
    if (window.magic != WindowMagic) return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_NATIVE_ERROR;
    if (sync_address && read_guest<Sync>(context, sync_address).magic != SyncMagic)
        return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_NATIVE_ERROR;
    const auto active = static_cast<unsigned>(active_count(window.settings));
    for (unsigned count = 0; count < active; ++count) {
        const auto index = (window.next + count) % active;
        if (window.acquired & (1u << index)) continue;
        write_guest(context, output, index);
        if (sync_address) write_guest(context, sync_address, Sync{SyncMagic, 0, 0});
        window.acquired |= 1u << index;
        window.next = (index + 1) % active;
        write_guest(context, address, window);
        return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS;
    }
    return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_NATIVE_ERROR;
}

void acquire_window(Ctx *context) {
    context->x[0] = acquire(context, context->x[0], context->x[1], context->x[2]);
}

void acquire_queue(Ctx *context) {
    if (read_guest<Queue>(context, context->x[0]).magic != QueueMagic) {
        context->x[0] = NVN_QUEUE_ACQUIRE_TEXTURE_RESULT_NATIVE_ERROR;
        return;
    }
    context->x[0] = acquire(context, context->x[1], 0, context->x[2]);
}

void debug_label(Ctx *) {
    // Labels do not change window state.
}

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnWindowBuilderSetDefaults", defaults},
    {"nvnWindowBuilderSetDevice", set_builder<&Builder::device>},
    {"nvnWindowBuilderSetNativeWindow", set_builder<&Builder::native_window>},
    {"nvnWindowBuilderSetPresentInterval", set_builder<&Builder::interval>},
    {"nvnWindowBuilderSetNumActiveTextures", set_builder<&Builder::active>},
    {"nvnWindowBuilderSetTextures", set_textures},
    {"nvnWindowBuilderGetDevice", get_builder<&Builder::device>},
    {"nvnWindowBuilderGetNativeWindow", get_builder<&Builder::native_window>},
    {"nvnWindowBuilderGetPresentInterval", get_builder<&Builder::interval>},
    {"nvnWindowBuilderGetNumTextures", get_builder<&Builder::count>},
    {"nvnWindowBuilderGetNumActiveTextures", get_builder_active},
    {"nvnWindowBuilderGetTexture", get_texture},
    {"nvnWindowInitialize", initialize},
    {"nvnWindowFinalize", finalize},
    {"nvnWindowSetDebugLabel", debug_label},
    {"nvnWindowGetNativeWindow", get_window<&Builder::native_window>},
    {"nvnWindowGetNumTextures", get_window<&Builder::count>},
    {"nvnWindowGetNumActiveTextures", get_window_active},
    {"nvnWindowSetNumActiveTextures", set_window<&Builder::active>},
    {"nvnWindowSetPresentInterval", set_window<&Builder::interval>},
    {"nvnWindowGetPresentInterval", get_window<&Builder::interval>},
    {"nvnWindowSetCrop", set_crop},
    {"nvnWindowGetCrop", get_crop},
    {"nvnWindowAcquireTexture", acquire_window},
    {"nvnQueueAcquireTexture", acquire_queue},
};
} // namespace

GuestFn nvn_window_override(std::string_view name) {
    if (!name.starts_with("nvnWindow") && name != "nvnQueueAcquireTexture") return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}

void nvn_window_present(Ctx *context, uint64_t queue_addr, uint64_t window_addr, int32_t texture_index) {
    auto window = read_guest<Window>(context, window_addr);
    if (window.magic != WindowMagic) throw std::runtime_error("Invalid NVN window for present");
    if (texture_index < 0 || texture_index >= window.settings.count ||
        texture_index >= static_cast<int32_t>(window.settings.textures.size()))
        throw std::runtime_error("NVN present texture index is out of range");

    const auto texture = read_guest<NvnTexture>(context, window.settings.textures[texture_index]);
    if (texture.magic != TextureMagic) throw std::runtime_error("Invalid NVN present texture");

    window.acquired &= ~(1u << static_cast<unsigned>(texture_index));
    write_guest(context, window_addr, window);

    if (auto *backend = horizon(context).gpu_backend)
        backend->present_texture(queue_addr, window_addr, texture, window.settings.interval, window.crop);
    ui_icons_tick(horizon(context));
    horizon(context).sync_dynamic_resolution();
    plugins::guest_frame(*context);
}
} // namespace pc_aot
