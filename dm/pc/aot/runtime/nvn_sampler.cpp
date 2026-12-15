// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_sampler.h"

#include "include/nvn.h"
#include "nvn_guest.h"

#include <array>

namespace pc_aot {
namespace {
using namespace nvn_guest;

constexpr SamplerState DefaultSampler{
    NVN_MIN_FILTER_LINEAR, NVN_MAG_FILTER_LINEAR,
    NVN_WRAP_MODE_REPEAT, NVN_WRAP_MODE_REPEAT, NVN_WRAP_MODE_REPEAT,
    NVN_COMPARE_MODE_NONE, NVN_COMPARE_FUNC_LESS, 0,
    0, 1000, 0, 1, {}
};
constexpr uint32_t SamplerMagic = 0x00504d53;
struct Builder { uint64_t device; SamplerState state; };
struct Sampler { uint32_t magic, reserved; SamplerState state; };
static_assert(sizeof(Builder) == 48 && sizeof(Sampler) == 48);

void defaults(Ctx *context) {
    // Like nxnative on macOS, SetDefaults preserves the device binding.
    write_guest(context, context->x[0], Builder{read_guest<uint64_t>(context, context->x[0]), DefaultSampler});
}

void set_device(Ctx *context) { write_guest(context, context->x[0], context->x[1]); }

void get_device(Ctx *context) { context->x[0] = read_guest<uint64_t>(context, context->x[0]); }

template<auto... Member> void set_integer_fields(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    unsigned arg = 1;
    ((builder.state.*Member = static_cast<uint8_t>(context->x[arg++])), ...);
    write_guest(context, context->x[0], builder);
}

template<auto... Member> void set_float_fields(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    unsigned arg = 0;
    ((builder.state.*Member = context->v[arg++].f[0]), ...);
    write_guest(context, context->x[0], builder);
}

template<typename T> void set_border(Ctx *context) {
    auto builder = read_guest<Builder>(context, context->x[0]);
    const auto input = read_guest<std::array<T, 4>>(context, context->x[1]);
    for (size_t index = 0; index < input.size(); ++index)
        builder.state.border[index] = static_cast<float>(input[index]);
    write_guest(context, context->x[0], builder);
}

void initialize(Ctx *context) {
    const auto builder = read_guest<Builder>(context, context->x[1]);
    write_guest(context, context->x[0], Sampler{SamplerMagic, 0, builder.state});
    context->x[0] = 1;
}

void finalize(Ctx *context) { write_guest(context, context->x[0], uint32_t{0}); }

template<typename Object> SamplerState get_state(const Ctx *context, uint64_t address) {
    const auto object = read_guest<Object>(context, address);
    if constexpr (std::is_same_v<Object, Sampler>) {
        if (object.magic != SamplerMagic) throw std::runtime_error("Invalid NVN sampler");
    }
    return object.state;
}

template<typename Object, auto... Member> void get_integer_fields(Ctx *context) {
    const auto state = get_state<Object>(context, context->x[0]);
    unsigned arg = 1;
    (write_guest(context, context->x[arg++], static_cast<uint32_t>(state.*Member)), ...);
}

template<typename Object> void get_lod_clamp(Ctx *context) {
    const auto state = get_state<Object>(context, context->x[0]);
    write_guest(context, context->x[1], state.min_lod);
    write_guest(context, context->x[2], state.max_lod);
}

template<typename Object, auto Member> void get_float(Ctx *context) {
    context->v[0] = V128::f32(get_state<Object>(context, context->x[0]).*Member);
}

template<typename Object> void get_border(Ctx *context) {
    write_guest(context, context->x[1], get_state<Object>(context, context->x[0]).border);
}

template<typename Object> void get_reduction(Ctx *context) {
    context->x[0] = get_state<Object>(context, context->x[0]).reduction;
}

template<typename Object> void register_sampler(Ctx *context) {
    const auto address = context->x[0];
    const auto pool = read_guest<DescriptorPool>(context, address);
    const auto index = static_cast<uint32_t>(context->x[1]);
    auto &state = horizon(context);
    std::lock_guard lock(state.mutex);
    auto &pools = state.sampler_descriptors;
    const auto descriptors = pools.find(address);
    if (descriptors == pools.end() || index >= pool.count)
        throw std::runtime_error("NVN sampler descriptor index is outside its initialized pool");
    const auto next_state = get_state<Object>(context, context->x[2]);
    if (const auto existing = descriptors->second.find(index);
        existing != descriptors->second.end() &&
        std::memcmp(&existing->second, &next_state, sizeof next_state) == 0) {
        return;
    }
    descriptors->second.insert_or_assign(index, next_state);
    if (state.dirty_sampler_slots.size() < 2048) {
        state.dirty_sampler_slots.push_back({address, index});
    } else {
        state.dirty_sampler_slots.clear();
        ++state.sampler_pool_reset_gen;
    }
    state.sampler_pool_dirty_gen = state.sampler_pool_gen.fetch_add(1, std::memory_order_release) + 1;
}

void set_debug_label(Ctx *) {
    // Matches the native host. Labels do not change sampler state.
}
void sampler_noop(Ctx *) {}
void get_zero_float(Ctx *context) { context->v[0] = V128::f32(0.0f); }

template<typename Object, typename T> void get_border_typed(Ctx *context) {
    const auto state = get_state<Object>(context, context->x[0]);
    std::array<T, 4> out{};
    for (size_t i = 0; i < 4; ++i) out[i] = static_cast<T>(state.border[i]);
    write_guest(context, context->x[1], out);
}

void compare_samplers(Ctx *context) {
    const auto a = get_state<Sampler>(context, context->x[0]);
    const auto b = get_state<Sampler>(context, context->x[1]);
    context->x[0] = std::memcmp(&a, &b, sizeof a) == 0 ? 1u : 0u;
}

struct Entry { std::string_view name; GuestFn function; };
using S = SamplerState;
constexpr Entry Entries[] = {
    {"nvnSamplerBuilderSetDefaults", defaults},
    {"nvnSamplerBuilderSetDevice", set_device},
    {"nvnSamplerBuilderGetDevice", get_device},
    {"nvnSamplerBuilderSetMinMagFilter", set_integer_fields<&S::min_filter, &S::mag_filter>},
    {"nvnSamplerBuilderSetWrapMode", set_integer_fields<&S::wrap_s, &S::wrap_t, &S::wrap_r>},
    {"nvnSamplerBuilderSetLodClamp", set_float_fields<&S::min_lod, &S::max_lod>},
    {"nvnSamplerBuilderSetLodBias", set_float_fields<&S::lod_bias>},
    {"nvnSamplerBuilderSetCompare", set_integer_fields<&S::compare_mode, &S::compare_func>},
    {"nvnSamplerBuilderSetBorderColor", set_border<float>},
    {"nvnSamplerBuilderSetBorderColori", set_border<int32_t>},
    {"nvnSamplerBuilderSetBorderColorui", set_border<uint32_t>},
    {"nvnSamplerBuilderSetLodSnap", sampler_noop},
    {"nvnSamplerBuilderSetMaxAnisotropy", set_float_fields<&S::anisotropy>},
    {"nvnSamplerBuilderSetReductionFilter", set_integer_fields<&S::reduction>},
    {"nvnSamplerBuilderGetMinMagFilter", get_integer_fields<Builder, &S::min_filter, &S::mag_filter>},
    {"nvnSamplerBuilderGetWrapMode", get_integer_fields<Builder, &S::wrap_s, &S::wrap_t, &S::wrap_r>},
    {"nvnSamplerBuilderGetLodClamp", get_lod_clamp<Builder>},
    {"nvnSamplerBuilderGetLodBias", get_float<Builder, &S::lod_bias>},
    {"nvnSamplerBuilderGetLodSnap", get_zero_float},
    {"nvnSamplerBuilderGetCompare", get_integer_fields<Builder, &S::compare_mode, &S::compare_func>},
    {"nvnSamplerBuilderGetBorderColor", get_border<Builder>},
    {"nvnSamplerBuilderGetBorderColori", get_border_typed<Builder, int32_t>},
    {"nvnSamplerBuilderGetBorderColorui", get_border_typed<Builder, uint32_t>},
    {"nvnSamplerBuilderGetMaxAnisotropy", get_float<Builder, &S::anisotropy>},
    {"nvnSamplerBuilderGetReductionFilter", get_reduction<Builder>},
    {"nvnSamplerInitialize", initialize},
    {"nvnSamplerFinalize", finalize},
    {"nvnSamplerSetDebugLabel", set_debug_label},
    {"nvnSamplerCompare", compare_samplers},
    {"nvnSamplerGetMinMagFilter", get_integer_fields<Sampler, &S::min_filter, &S::mag_filter>},
    {"nvnSamplerGetWrapMode", get_integer_fields<Sampler, &S::wrap_s, &S::wrap_t, &S::wrap_r>},
    {"nvnSamplerGetLodClamp", get_lod_clamp<Sampler>},
    {"nvnSamplerGetLodBias", get_float<Sampler, &S::lod_bias>},
    {"nvnSamplerGetCompare", get_integer_fields<Sampler, &S::compare_mode, &S::compare_func>},
    {"nvnSamplerGetBorderColor", get_border<Sampler>},
    {"nvnSamplerGetBorderColori", get_border_typed<Sampler, int32_t>},
    {"nvnSamplerGetBorderColorui", get_border_typed<Sampler, uint32_t>},
    {"nvnSamplerGetMaxAnisotropy", get_float<Sampler, &S::anisotropy>},
    {"nvnSamplerGetReductionFilter", get_reduction<Sampler>},
    {"nvnSamplerPoolRegisterSampler", register_sampler<Sampler>},
    {"nvnSamplerPoolRegisterSamplerBuilder", register_sampler<Builder>},
};
} // namespace

GuestFn nvn_sampler_override(std::string_view name) {
    if (!name.starts_with("nvnSampler")) return nullptr;
    for (const auto &entry : Entries)
        if (name == entry.name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
