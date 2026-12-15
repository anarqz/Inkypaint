// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_guest.h"
#include "../../nvn_state.h"

namespace pc_aot {
namespace {
bool enabled(uint64_t value) { return (value & 0xff) != 0; }

template<typename State, auto Set> void set_field(Ctx *context) {
    auto state = read_guest<State>(context, context->x[0]);
    Set(state, static_cast<uint32_t>(context->x[1]));
    write_guest(context, context->x[0], state);
}

template<typename State, auto Get> void get_field(Ctx *context) {
    context->x[0] = Get(read_guest<State>(context, context->x[0]));
}

// The shared state includes packed bit-fields, which cannot be addressed
// through C++ member pointers.
#define SET_STATE(Type, Field) set_field<Type, [](Type &state, uint32_t value) { state.Field = value; }>
#define SET_BOOL(Type, Field) set_field<Type, [](Type &state, uint32_t value) { state.Field = enabled(value); }>
#define GET_STATE(Type, Field) get_field<Type, [](const Type &state) { return state.Field; }>

void blend_defaults(Ctx *context) {
    write_guest(context, context->x[0], pc_nvn_default_blend(0));
}

void blend_function(Ctx *context) {
    auto state = read_guest<blend_st>(context, context->x[0]);
    state.src_rgb = context->x[1];
    state.dst_rgb = context->x[2];
    state.src_a = context->x[3];
    state.dst_a = context->x[4];
    write_guest(context, context->x[0], state);
}

void blend_equation(Ctx *context) {
    auto state = read_guest<blend_st>(context, context->x[0]);
    state.eq_rgb = context->x[1];
    state.eq_a = context->x[2];
    write_guest(context, context->x[0], state);
}

void get_blend_function(Ctx *context) {
    const auto state = read_guest<blend_st>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], uint32_t(state.src_rgb));
    if (context->x[2]) write_guest(context, context->x[2], uint32_t(state.dst_rgb));
    if (context->x[3]) write_guest(context, context->x[3], uint32_t(state.src_a));
    if (context->x[4]) write_guest(context, context->x[4], uint32_t(state.dst_a));
}

void get_blend_equation(Ctx *context) {
    const auto state = read_guest<blend_st>(context, context->x[0]);
    if (context->x[1]) write_guest(context, context->x[1], uint32_t(state.eq_rgb));
    if (context->x[2]) write_guest(context, context->x[2], uint32_t(state.eq_a));
}

void get_stencil_function(Ctx *context) {
    const auto state = read_guest<ds_st>(context, context->x[0]);
    context->x[0] = (static_cast<uint32_t>(context->x[1]) == NVN_FACE_BACK) ? state.sf_b : state.sf_f;
}

void get_stencil_operations(Ctx *context) {
    const auto state = read_guest<ds_st>(context, context->x[0]);
    const bool back = static_cast<uint32_t>(context->x[1]) == NVN_FACE_BACK;
    if (context->x[2]) write_guest(context, context->x[2], uint32_t(back ? state.fail_b : state.fail_f));
    if (context->x[3]) write_guest(context, context->x[3], uint32_t(back ? state.zfail_b : state.zfail_f));
    if (context->x[4]) write_guest(context, context->x[4], uint32_t(back ? state.zpass_b : state.zpass_f));
}

void pipeline_noop(Ctx *) {}

void get_sample_locations_grid(Ctx *context) {
    if (context->x[1]) write_guest(context, context->x[1], int32_t{1});
    if (context->x[2]) write_guest(context, context->x[2], int32_t{1});
}

void blend_advanced(Ctx *context) {
    auto state = read_guest<blend_st>(context, context->x[0]);
    const auto mode = static_cast<uint32_t>(context->x[1]);
    state.adv = mode <= NVN_BLEND_ADVANCED_MODE_HSL_LUMINOSITY ? mode : 0;
    write_guest(context, context->x[0], state);
}

void color_defaults(Ctx *context) {
    write_guest(context, context->x[0], pc_nvn_default_color());
}

void blend_enable(Ctx *context) {
    const auto index = static_cast<uint32_t>(context->x[1]);
    if (index >= 8) return;
    auto state = read_guest<color_st>(context, context->x[0]);
    const auto bit = 1u << index;
    state.blend_en = enabled(context->x[2]) ? state.blend_en | bit : state.blend_en & ~bit;
    write_guest(context, context->x[0], state);
}

void get_blend_enable(Ctx *context) {
    const auto state = read_guest<color_st>(context, context->x[0]);
    const auto index = static_cast<uint32_t>(context->x[1]);
    context->x[0] = index < 8 && (state.blend_en & (1u << index));
}

void mask_defaults(Ctx *context) {
    write_guest(context, context->x[0], pc_nvn_default_channels());
}

void channel_mask(Ctx *context) {
    const auto index = static_cast<uint32_t>(context->x[1]);
    if (index >= 8) return;
    auto state = read_guest<chmask_st>(context, context->x[0]);
    uint32_t mask = 0;
    for (unsigned channel = 0; channel < 4; ++channel)
        mask |= uint32_t(enabled(context->x[channel + 2])) << channel;
    const auto shift = 4 * index;
    state.mask = (state.mask & ~(15u << shift)) | (mask << shift);
    write_guest(context, context->x[0], state);
}

void get_channel_mask(Ctx *context) {
    const auto state = read_guest<chmask_st>(context, context->x[0]);
    const auto index = static_cast<uint32_t>(context->x[1]);
    const auto mask = index < 8 ? state.mask >> (4 * index) : 0;
    for (unsigned channel = 0; channel < 4; ++channel)
        if (context->x[channel + 2])
            write_guest(context, context->x[channel + 2], uint8_t((mask >> channel) & 1));
}

void multisample_defaults(Ctx *context) {
    write_guest(context, context->x[0], pc_nvn_default_multisample());
}

void polygon_defaults(Ctx *context) {
    write_guest(context, context->x[0], pc_nvn_default_polygon());
}

void depth_stencil_defaults(Ctx *context) {
    write_guest(context, context->x[0], pc_nvn_default_depth_stencil());
}

void stencil_function(Ctx *context) {
    auto state = read_guest<ds_st>(context, context->x[0]);
    const auto faces = static_cast<uint32_t>(context->x[1]);
    if (faces & NVN_FACE_FRONT) state.sf_f = context->x[2];
    if (faces & NVN_FACE_BACK) state.sf_b = context->x[2];
    write_guest(context, context->x[0], state);
}

void stencil_operations(Ctx *context) {
    auto state = read_guest<ds_st>(context, context->x[0]);
    const auto faces = static_cast<uint32_t>(context->x[1]);
    if (faces & NVN_FACE_FRONT) {
        state.fail_f = context->x[2];
        state.zfail_f = context->x[3];
        state.zpass_f = context->x[4];
    }
    if (faces & NVN_FACE_BACK) {
        state.fail_b = context->x[2];
        state.zfail_b = context->x[3];
        state.zpass_b = context->x[4];
    }
    write_guest(context, context->x[0], state);
}

struct Entry { std::string_view name; GuestFn function; };
constexpr Entry Entries[] = {
    {"nvnBlendStateSetDefaults", blend_defaults},
    {"nvnBlendStateSetBlendTarget", SET_STATE(blend_st, target)},
    {"nvnBlendStateSetBlendFunc", blend_function},
    {"nvnBlendStateSetBlendEquation", blend_equation},
    {"nvnBlendStateSetAdvancedMode", blend_advanced},
    {"nvnBlendStateSetAdvancedPremultipliedSrc",
        set_field<blend_st, [](blend_st &state, uint32_t value) { state.adv_npm = !enabled(value); }>},
    {"nvnBlendStateSetAdvancedNormalizedDst",
        set_field<blend_st, [](blend_st &state, uint32_t value) { state.adv_dst_free = !enabled(value); }>},
    {"nvnBlendStateSetAdvancedOverlap", SET_STATE(blend_st, adv_ovl)},
    {"nvnBlendStateGetBlendTarget", GET_STATE(blend_st, target)},
    {"nvnBlendStateGetBlendFunc", get_blend_function},
    {"nvnBlendStateGetBlendEquation", get_blend_equation},
    {"nvnBlendStateGetAdvancedMode", GET_STATE(blend_st, adv)},
    {"nvnBlendStateGetAdvancedPremultipliedSrc",
        get_field<blend_st, [](const blend_st &state) { return uint32_t(!state.adv_npm); }>},
    {"nvnBlendStateGetAdvancedNormalizedDst",
        get_field<blend_st, [](const blend_st &state) { return uint32_t(!state.adv_dst_free); }>},
    {"nvnBlendStateGetAdvancedOverlap", GET_STATE(blend_st, adv_ovl)},
    {"nvnColorStateSetDefaults", color_defaults},
    {"nvnColorStateSetBlendEnable", blend_enable},
    {"nvnColorStateSetLogicOp", SET_STATE(color_st, logic_op)},
    {"nvnColorStateSetAlphaTest", SET_STATE(color_st, alpha_func)},
    {"nvnColorStateGetBlendEnable", get_blend_enable},
    {"nvnColorStateGetLogicOp", GET_STATE(color_st, logic_op)},
    {"nvnColorStateGetAlphaTest", GET_STATE(color_st, alpha_func)},
    {"nvnChannelMaskStateSetDefaults", mask_defaults},
    {"nvnChannelMaskStateSetChannelMask", channel_mask},
    {"nvnChannelMaskStateGetChannelMask", get_channel_mask},
    {"nvnMultisampleStateSetDefaults", multisample_defaults},
    {"nvnMultisampleStateSetMultisampleEnable", SET_BOOL(ms_st, enable)},
    {"nvnMultisampleStateSetSamples", SET_STATE(ms_st, samples)},
    {"nvnMultisampleStateSetAlphaToCoverageEnable", SET_BOOL(ms_st, a2c)},
    {"nvnMultisampleStateSetAlphaToCoverageDither", SET_BOOL(ms_st, a2c_dither)},
    {"nvnMultisampleStateSetRasterSamples", SET_STATE(ms_st, raster_samples)},
    {"nvnMultisampleStateSetCoverageModulationMode", SET_STATE(ms_st, cov_mod)},
    {"nvnMultisampleStateSetCoverageToColorEnable", SET_BOOL(ms_st, cov2color_en)},
    {"nvnMultisampleStateSetCoverageToColorOutput", SET_STATE(ms_st, cov2color_out)},
    {"nvnMultisampleStateSetSampleLocationsEnable", SET_BOOL(ms_st, sl_en)},
    {"nvnMultisampleStateSetSampleLocationsGridEnable", SET_BOOL(ms_st, sl_grid)},
    {"nvnMultisampleStateGetMultisampleEnable", GET_STATE(ms_st, enable)},
    {"nvnMultisampleStateGetSamples", GET_STATE(ms_st, samples)},
    {"nvnMultisampleStateGetAlphaToCoverageEnable", GET_STATE(ms_st, a2c)},
    {"nvnMultisampleStateGetAlphaToCoverageDither", GET_STATE(ms_st, a2c_dither)},
    {"nvnMultisampleStateGetRasterSamples", GET_STATE(ms_st, raster_samples)},
    {"nvnMultisampleStateGetCoverageModulationMode", GET_STATE(ms_st, cov_mod)},
    {"nvnMultisampleStateGetCoverageToColorEnable", GET_STATE(ms_st, cov2color_en)},
    {"nvnMultisampleStateGetCoverageToColorOutput", GET_STATE(ms_st, cov2color_out)},
    {"nvnMultisampleStateGetSampleLocationsEnable", GET_STATE(ms_st, sl_en)},
    {"nvnMultisampleStateGetSampleLocationsGridEnable", GET_STATE(ms_st, sl_grid)},
    {"nvnMultisampleStateSetSampleLocations", pipeline_noop},
    {"nvnMultisampleStateGetSampleLocations", pipeline_noop},
    {"nvnMultisampleStateGetSampleLocationsGrid", get_sample_locations_grid},
    {"nvnPolygonStateSetDefaults", polygon_defaults},
    {"nvnPolygonStateSetCullFace", SET_STATE(poly_st, cull)},
    {"nvnPolygonStateSetFrontFace", SET_STATE(poly_st, front)},
    {"nvnPolygonStateSetPolygonMode", SET_STATE(poly_st, mode)},
    {"nvnPolygonStateSetPolygonOffsetEnables", SET_STATE(poly_st, offset_en)},
    {"nvnPolygonStateGetCullFace", GET_STATE(poly_st, cull)},
    {"nvnPolygonStateGetFrontFace", GET_STATE(poly_st, front)},
    {"nvnPolygonStateGetPolygonMode", GET_STATE(poly_st, mode)},
    {"nvnPolygonStateGetPolygonOffsetEnables", GET_STATE(poly_st, offset_en)},
    {"nvnDepthStencilStateSetDefaults", depth_stencil_defaults},
    {"nvnDepthStencilStateSetDepthTestEnable", SET_BOOL(ds_st, dt)},
    {"nvnDepthStencilStateSetDepthWriteEnable", SET_BOOL(ds_st, dw)},
    {"nvnDepthStencilStateSetDepthFunc", SET_STATE(ds_st, df)},
    {"nvnDepthStencilStateSetStencilTestEnable", SET_BOOL(ds_st, st)},
    {"nvnDepthStencilStateSetStencilFunc", stencil_function},
    {"nvnDepthStencilStateSetStencilOp", stencil_operations},
    {"nvnDepthStencilStateGetDepthTestEnable", GET_STATE(ds_st, dt)},
    {"nvnDepthStencilStateGetDepthWriteEnable", GET_STATE(ds_st, dw)},
    {"nvnDepthStencilStateGetDepthFunc", GET_STATE(ds_st, df)},
    {"nvnDepthStencilStateGetStencilTestEnable", GET_STATE(ds_st, st)},
    {"nvnDepthStencilStateGetStencilFunc", get_stencil_function},
    {"nvnDepthStencilStateGetStencilOp", get_stencil_operations},
};
#undef GET_STATE
#undef SET_BOOL
#undef SET_STATE
} // namespace

GuestFn nvn_pipeline_override(std::string_view name) {
    for (const auto &entry : Entries)
        if (entry.name == name) return entry.function;
    return nullptr;
}
} // namespace pc_aot
