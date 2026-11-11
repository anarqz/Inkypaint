/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/loader/codegen_view.h"
#include "nx/loader/platform.h"
#include <stdlib.h>
#include "common/cpu/aarch64/a64_decoder.h"

SnxU64 snx_nx_cpu_features(SnxU64 title_id, int extended) {
    /* Raiders is the verified Switch 2 input. Another title gets the extended HLE profile when its NPDM says it is an
       Ounce game or cpu_extensions asks for it, and else the Switch's (0) */
    if (snx_nx_is_switch2(title_id)) return SNX_A64_TARGET_SWITCH2;
    return extended ? SNX_A64_TARGET_SWITCH_EXTENDED : 0;
}
int snx_nx_codegen_analyze(SnxCodegen* codegen, const SnxProgram* program, const SnxU64* hints, size_t hint_count,
                           int quiet, SnxU64 features) {
    SnxCodeImage* views;
    size_t i;
    int result;
    views = (SnxCodeImage*)snx_alloc(program->module_count * sizeof(*views));
    for (i = 0; i < program->module_count; ++i) {
        const SnxModuleImage* m = &program->modules[i];
        views[i].image = m->image;
        views[i].image_size = m->image_size;
        views[i].base = m->base;
        views[i].text_off = m->text_off;
        views[i].text_size = m->text_size;
        views[i].functions = m->functions;
        views[i].function_count = m->function_count;
        views[i].relptrs = m->relptrs;
        views[i].relptr_count = m->relptr_count;
        views[i].routed = m->routed;
        views[i].routed_count = m->routed_count;
        views[i].fde = m->fde;
        views[i].fde_count = m->fde_count;
    }
    result = snx_codegen_analyze(codegen, views, program->module_count, hints, hint_count, quiet, features);
    free(views);
    return result;
}
