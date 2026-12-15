// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "nvn_obj.h"

static inline blend_st pc_nvn_default_blend(uint32_t target) {
    blend_st state = {0};
    state.target = target;
    state.src_rgb = state.src_a = NVN_BLEND_FUNC_ONE;
    state.dst_rgb = state.dst_a = NVN_BLEND_FUNC_ZERO;
    state.eq_rgb = state.eq_a = NVN_BLEND_EQUATION_ADD;
    return state;
}

static inline color_st pc_nvn_default_color(void) {
    color_st state = {0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS};
    return state;
}

static inline chmask_st pc_nvn_default_channels(void) {
    chmask_st state = {UINT32_MAX};
    return state;
}

static inline ms_st pc_nvn_default_multisample(void) {
    ms_st state = {0};
    state.enable = state.a2c_dither = 1;
    return state;
}

static inline poly_st pc_nvn_default_polygon(void) {
    poly_st state = {NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0};
    return state;
}

static inline ds_st pc_nvn_default_depth_stencil(void) {
    ds_st state = {0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS,
        NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP,
        NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP};
    return state;
}
