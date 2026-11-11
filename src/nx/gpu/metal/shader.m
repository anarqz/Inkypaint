/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* SPIR-V is an intermediate representation only. No Vulkan device or MoltenVK is involved. */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/options.h"
#include <spirv_cross_c.h>
#include <xxhash.h>
#include <string.h>
#include <stdlib.h>

static const DsState* translating_ds;
static const DispatchState* translating_dx;
static int translating_stage;
static MtShader* translating_shader;
static int translating_points, translating_alpha, translating_flip;
static u32 cb_word(const DsState* ds, const DispatchState* dx, int stage, u32 bank, u32 offset) {
    if (bank >= (dx ? DX_CBUFS : DS_CBUFS)) return 0;
    DsCbBlock in = dx ? dx_cb_inline(dx, bank) : ds_cb_inline(ds, stage == ST_FS ? 4 : 0, bank);
    if (in.bytes) return ds_inline_word(in, offset);
    u64 address = dx ? dx->cb_addr[bank] : ds->bind.cb_addr[stage == ST_FS ? 4 : 0][bank];
    u32 size = dx ? dx->cb_size[bank] : ds->bind.cb_size[stage == ST_FS ? 4 : 0][bank];
    if (!size) size = 65536;
    return address && offset <= size - 4 ? gmem_r32(address + offset) : 0;
}
static int read_constant(u32 bank, u32 offset, u32* value) {
    *value = cb_word(translating_ds, translating_dx, translating_stage, bank, offset);
    if (translating_shader) {
        if (translating_shader->nreads == 128) return 0;
        u32 i = translating_shader->nreads++;
        translating_shader->reads[i].bank = bank;
        translating_shader->reads[i].offset = offset;
        translating_shader->reads[i].value = *value;
    }
    return 1;
}
static u64 hash_bytes(u64 h, const void* data, size_t size) {
    const u8* p = data;
    for (size_t i = 0; i < size; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
id<MTLFunction> mt_function(const u32* words, size_t count, int stage, int argument_buffer) {
    spvc_context context = NULL;
    spvc_parsed_ir ir;
    spvc_compiler compiler;
    spvc_compiler_options options;
    id<MTLFunction> function = nil;
    const char* source = NULL;
    SpvExecutionModel model = stage == ST_VS   ? SpvExecutionModelVertex
                              : stage == ST_FS ? SpvExecutionModelFragment
                                               : SpvExecutionModelGLCompute;
#define CROSS(call)                                                                                                    \
    if ((call) != SPVC_SUCCESS) goto failed
    CROSS(spvc_context_create(&context));
    CROSS(spvc_context_parse_spirv(context, words, count, &ir));
    CROSS(spvc_context_create_compiler(context, SPVC_BACKEND_MSL, ir, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &compiler));
    CROSS(spvc_compiler_create_compiler_options(compiler, &options));
    CROSS(spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_VERSION, 20300));
    CROSS(spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_PLATFORM, SPVC_MSL_PLATFORM_MACOS));
    CROSS(spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_ARGUMENT_BUFFERS, argument_buffer));
    CROSS(spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_ARGUMENT_BUFFERS_TIER, 2));
    CROSS(spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_ENABLE_POINT_SIZE_BUILTIN,
                                         translating_points && stage == ST_VS));
    CROSS(spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_INVARIANT_FP_MATH, g_shader_no_contraction));
    CROSS(spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_FLIP_VERTEX_Y,
                                         translating_flip && stage == ST_VS));
    CROSS(spvc_compiler_install_compiler_options(compiler, options));
    if (argument_buffer) {
        spvc_msl_resource_binding binding;
        for (u32 i = 0; i < SNX_VKB_END; i++) {
            spvc_msl_resource_binding_init(&binding);
            binding.stage = model;
            binding.desc_set = shader_vk_set(stage);
            binding.binding = i;
            binding.msl_buffer = 2 * i;
            binding.msl_texture = 2 * i;
            binding.msl_sampler = 2 * i + 1;
            CROSS(spvc_compiler_msl_add_resource_binding(compiler, &binding));
        }
        spvc_msl_resource_binding_init(&binding);
        binding.stage = model;
        binding.desc_set = shader_vk_set(stage);
        binding.binding = SPVC_MSL_ARGUMENT_BUFFER_BINDING;
        binding.msl_buffer = MTL_ARGUMENT_INDEX;
        CROSS(spvc_compiler_msl_add_resource_binding(compiler, &binding));
        binding.desc_set = SPVC_MSL_PUSH_CONSTANT_DESC_SET;
        binding.binding = SPVC_MSL_PUSH_CONSTANT_BINDING;
        binding.msl_buffer = MTL_PUSH_INDEX;
        CROSS(spvc_compiler_msl_add_resource_binding(compiler, &binding));
    }
    CROSS(spvc_compiler_compile(compiler, &source));
    if (translating_shader)
        for (u32 i = 0; i < SNX_VKB_END; i++)
            translating_shader->active[i] =
                spvc_compiler_msl_is_resource_used(compiler, model, shader_vk_set(stage), i);
    {
        NSError* error = nil;
        MTLCompileOptions* opts = [[MTLCompileOptions alloc] init];
        opts.languageVersion = MTLLanguageVersion2_3;
        opts.fastMathEnabled = !g_shader_no_contraction;
        id<MTLLibrary> library = [g_mtl.device newLibraryWithSource:[NSString stringWithUTF8String:source]
                                                            options:opts
                                                              error:&error];
        [opts release];
        if (!library) {
            WARN_LIMIT(16, "metal: MSL compilation failed: %s\n", error.localizedDescription.UTF8String);
            goto failed;
        }
        const char* entry = spvc_compiler_get_cleansed_entry_point_name(compiler, "main", model);
        NSString* name = [NSString stringWithUTF8String:entry ? entry : "main0"];
        function = [library newFunctionWithName:name];
        if (function.functionConstantsDictionary.count) {
            MTLFunctionConstantValues* values = [[MTLFunctionConstantValues alloc] init];
            for (MTLFunctionConstant* constant in function.functionConstantsDictionary.allValues) {
                if (constant.index == SNX_SPEC_ALPHA_TEST && constant.type == MTLDataTypeBool) {
                    BOOL on = translating_alpha;
                    [values setConstantValue:&on type:MTLDataTypeBool atIndex:constant.index];
                }
            }
            [function release];
            function = [library newFunctionWithName:name constantValues:values error:&error];
            [values release];
            if (!function)
                WARN_LIMIT(16, "metal: function specialization failed: %s\n", error.localizedDescription.UTF8String);
        }
        [library release];
    }
    spvc_context_destroy(context);
    return function;
failed:
    WARN_LIMIT(16, "metal: SPIR-V to MSL failed: %s\n",
               context ? spvc_context_get_last_error_string(context) : "no context");
    if (context) spvc_context_destroy(context);
    return nil;
#undef CROSS
}
static int texture_key(ShaderInfo* info, const DsState* ds, const DispatchState* dx, int stage) {
    u64 ints = 0, sints = 0, rects = 0, color_compares = 0;
    u32 compare_functions = 0, ncompares = 0;
    u8 hints[SH_MAXTEX] = {0};
    for (int i = 0; i < info->ntex; i++) {
        const ShTex* tex = &info->tex[i];
        u32 tic[8], tsc[8];
        if (!mt_texture_descriptor(ds, dx, stage == ST_FS ? 4 : 0, tex, tic, tsc)) continue;
        TicFields tf;
        tic_decode(tic, &tf);
        MtFormat f = mt_texture_format(tf.format, tf.srgb);
        if (tex->shadow && !f.depth && !f.integer) {
            u32 function = (tsc[0] & (1u << 9)) ? (tsc[0] >> 10) & 7 : 3;
            if (ncompares == SH_DC_COLOR_MAX) fatal("Metal color depth-compare key exhausted");
            color_compares |= 1ull << i;
            compare_functions |= function << (3 * ncompares++);
        }
        if (f.integer) ints |= 1ull << i;
        if (f.sint) sints |= 1ull << i;
        if (!(tic[5] >> 31)) rects |= 1ull << i;
        if (info->tex_query_mask & (1ull << i)) {
            u32 type = tf.type;
            hints[i] = type == 2                ? 3
                       : type == 3              ? 4
                       : type == 4              ? 5
                       : type == 5              ? 6
                       : type == 8              ? 8
                       : type == 0 || type == 6 ? 1
                                                : 2;
        }
    }
    int changed = ints != info->tex_int_mask || sints != info->tex_sint_mask || rects != info->tex_rect_mask ||
                  color_compares != info->tex_dc_color_mask || compare_functions != info->tex_dc_color_funcs ||
                  memcmp(hints, info->tex_query_hint, sizeof hints);
    info->tex_int_mask = ints;
    info->tex_sint_mask = sints;
    info->tex_rect_mask = rects;
    info->tex_dc_color_mask = color_compares;
    info->tex_dc_color_funcs = compare_functions;
    memcpy(info->tex_query_hint, hints, sizeof hints);
    return changed;
}
static void read_code(u64 address, u8* code, u32 size, int compute) {
    u32 prefix = compute ? 80 : 0, window = size - prefix;
    if (compute) {
        u8 header[8];
        if (address >= 0x100 && gmem_read_code_snapshot(address - 0x100, header, 8) == 8) {
            u32 declared = snx_ld_le32(header + 4);
            if (snx_ld_le32(header) == 0x12345679 && declared >= 0x80 && declared <= window && !(declared & 7) &&
                gmem_host(address, declared))
                window = declared;
        }
    }
    /* Compute code has no SPH. The shared Maxwell translator expects an 80-byte stand-in. */
    u64 copied = gmem_read_code_snapshot(address, code + prefix, window);
    u32 length = 0;
    shader_hash(code, size, &length);
    u32 reached = length > prefix ? length - prefix : 0;
    if (gmem_code_cut(length, copied + prefix, window + prefix) || mt_mem_pending(address, reached))
        gmem_read_code(address, code + prefix, window);
}
/* Every byte of *key is set: the key is hashed as bytes. */
static void shader_key(ShaderInfo* key, const DsState* ds, const DispatchState* dx, int stage, u32 unfed) {
    memset(key, 0, sizeof *key);
    key->stage = stage;
    if (dx) {
        memcpy(key->cs_local, dx->block, sizeof key->cs_local);
        key->shared_size = dx->shared;
    } else if (stage == ST_VS) {
        key->attr_int_mask = ds->vfmt.is_int;
        key->attr_sint_mask = ds->vfmt.is_sint;
        key->clip_enable = ds->prog.clip_enable | (!ds->vp.transform_on ? SNX_SH_WINDOW_XY : 0);
    } else {
        key->in_unfed_mask = unfed;
        key->early_fragment_tests = ds->prog.early_z;
        for (u32 i = 0; i < ds->tgt.count; i++) {
            MtFormat f = mt_color_format(ds->tgt.color[i].format);
            if (f.integer) key->rt_int_mask |= 1u << i;
            if (f.sint) key->rt_sint_mask |= 1u << i;
        }
    }
}
/* What the draw binds agrees with what the program was translated for: its textures' kinds and the constants the
   translation read. */
static int shader_fits(MtShader* s, const DsState* ds, const DispatchState* dx, int stage) {
    ShaderInfo bound = s->info;
    if (texture_key(&bound, ds, dx, stage)) return 0;
    for (u32 j = 0; j < s->nreads; j++)
        if (cb_word(ds, dx, stage, s->reads[j].bank, s->reads[j].offset) != s->reads[j].value) return 0;
    return 1;
}
/* length[0] and length[1]: the guest bytes the hash covers, of the program and of a dual vertex program's part A. */
static MtShader* shader_translated(const DsState* ds, const DispatchState* dx, int stage, u32 unfed, int points,
                                   u32 length[2]) {
    enum { CODE_BYTES = 0x20000 };
    u8* code = calloc(1, CODE_BYTES);
    if (!code) fatal("Metal shader allocation failed");
    u64 address = dx ? dx->code : ds->prog.code[stage == ST_FS ? 5 : 1];
    length[0] = length[1] = 0;
    translating_ds = ds;
    translating_dx = dx;
    translating_stage = stage;
    int (*previous)(u32, u32, u32*) = g_shader_cb_read;
    g_shader_cb_read = read_constant;
    read_code(address, code, CODE_BYTES, stage == ST_CS);
    if (ds && stage == ST_VS && (ds->prog.on & 1) && ds->prog.code[0]) {
        u8 *a = calloc(1, CODE_BYTES), *merged = calloc(1, CODE_BYTES);
        if (!a || !merged) fatal("Metal dual vertex shader allocation failed");
        read_code(ds->prog.code[0], a, CODE_BYTES, 0);
        shader_hash(a, CODE_BYTES, &length[1]);
        shader_hash(code, CODE_BYTES, &length[0]);
        if (!shader_merge_dual(a, code, merged, CODE_BYTES)) fatal("Metal cannot merge the dual vertex program");
        free(a);
        free(code);
        code = merged;
    }
    ShaderInfo key;
    shader_key(&key, ds, dx, stage, unfed);
    u32 len = 0;
    u64 h = shader_hash(code, CODE_BYTES, &len);
    if (!length[1]) length[0] = len > (stage == ST_CS ? 80u : 0u) ? len - (stage == ST_CS ? 80u : 0u) : 0;
    h = hash_bytes(h, &key, sizeof key);
    h = hash_bytes(h, &points, sizeof points);
    MtShader* slot = NULL;
    for (u32 i = 0; i < MTL_SHADERS; i++) {
        MtShader* s = &g_mtl.shaders[i];
        if (s->hash == h && s->stage == stage) {
            if (shader_fits(s, ds, dx, stage)) {
                s->used = ++g_mtl.serial;
                free(code);
                g_shader_cb_read = previous;
                return s;
            }
        }
        if (!slot || (!s->function && !s->hash) || (slot->hash && s->used < slot->used)) slot = s;
        if (!s->hash) break;
    }
    [slot->function release];
    [slot->arguments release];
    [slot->compute release];
    memset(slot, 0, sizeof *slot);
    slot->hash = h;
    slot->stage = stage;
    slot->info = key;
    slot->used = ++g_mtl.serial;
    slot->identity = slot->used;
    slot->push_index = MTL_PUSH_INDEX;
    translating_shader = slot;
    translating_points = points & 1;
    translating_alpha = !!(points & 2);
    translating_flip = !!(points & 4);
    size_t nwords = 0;
    u32* words = NULL;
    for (u32 pass = 0; pass < 4; pass++) {
        slot->nreads = 0;
        u64 rect_key = slot->info.tex_rect_mask;
        words = shader_to_spirv(code, CODE_BYTES, stage, &slot->info, &nwords, SH_FTZ_NATIVE, 0, 0, 1);
        slot->info.tex_rect_mask = rect_key;
        slot->info.early_fragment_tests = key.early_fragment_tests;
        if (!words || !texture_key(&slot->info, ds, dx, stage)) break;
        free(words);
        words = NULL;
    }
    g_shader_cb_read = previous;
    free(code);
    if (words) {
        slot->function = mt_function(words, nwords, stage, 1);
        free(words);
    }
    translating_shader = NULL;
    if (!slot->function) {
        slot->failed = 1;
        fatal("Metal shader at %llx failed: %s", (unsigned long long)address,
              slot->info.first_unsupported[0] ? slot->info.first_unsupported : "MSL compilation (see log)");
    }
    int any = 0;
    for (u32 i = 0; i < SNX_VKB_END; i++) any |= slot->active[i];
    if (any) slot->arguments = [slot->function newArgumentEncoderWithBufferIndex:MTL_ARGUMENT_INDEX];
    return slot;
}
/* Programs by where their code is. Reading, hashing and comparing a program's 128 KiB window for every draw took
   more of the GPU thread than the draws. An entry holds while the bytes its hash covers are the same: they are
   hashed again, in place, once in each frame. */
#define MT_FRONTS 1024
#define MT_PROBES 8
static struct {
    u64 address, dual, key, identity, epoch, generation, code_hash, dual_hash, used;
    u32 length, dual_length;
    int stage, points;
    MtShader* shader;
} fronts[MT_FRONTS];
static int front_code(u64 address, u32 length, u64 hash) {
    const u8* p = length ? gmem_host(address, length) : NULL;
    return p && XXH3_64bits(p, length) == hash;
}
MtShader* mt_shader(const DsState* ds, const DispatchState* dx, int stage, u32 unfed, int points) {
    u64 t0 = plat_ns();
    u64 address = dx ? dx->code : ds->prog.code[stage == ST_FS ? 5 : 1];
    u64 dual = ds && stage == ST_VS && (ds->prog.on & 1) ? ds->prog.code[0] : 0;
    ShaderInfo info;
    shader_key(&info, ds, dx, stage, unfed);
    u64 key = XXH3_64bits_withSeed(&info, sizeof info, ((u64)(u32)points << 8) | (u32)stage);
    /* The code is compared once in each frame: a program's bytes change far less often than textures do. */
    u64 epoch = g_mtl.frames + 1, generation = gpu_mem_generation();
    u32 first = (u32)((address ^ (address >> 15) ^ dual ^ key) % MT_FRONTS), slot = first;
    for (u32 i = 0; i < MT_PROBES; i++) {
        u32 at = (first + i) % MT_FRONTS;
        if (fronts[at].used < fronts[slot].used) slot = at;
        if (!fronts[at].shader || fronts[at].address != address || fronts[at].dual != dual || fronts[at].key != key ||
            fronts[at].stage != stage || fronts[at].points != points)
            continue;
        MtShader* s = fronts[at].shader;
        if (s->identity != fronts[at].identity || !s->function) continue;
        if (fronts[at].epoch != epoch || gpu_mem_dirty_since(fronts[at].generation, address, fronts[at].length) ||
            (dual && gpu_mem_dirty_since(fronts[at].generation, dual, fronts[at].dual_length))) {
            if (!front_code(address, fronts[at].length, fronts[at].code_hash) ||
                (dual && !front_code(dual, fronts[at].dual_length, fronts[at].dual_hash))) {
                fronts[at].shader = NULL;
                continue;
            }
            fronts[at].epoch = epoch;
            fronts[at].generation = generation;
        }
        if (mt_mem_pending(address, fronts[at].length) || !shader_fits(s, ds, dx, stage)) continue;
        s->used = fronts[at].used = ++g_mtl.serial;
        g_mtl.stat.shader_fast++;
        g_mtl.stat.shader_ns += plat_ns() - t0;
        return s;
    }
    u32 length[2];
    MtShader* s = shader_translated(ds, dx, stage, unfed, points, length);
    const u8* code = length[0] ? gmem_host(address, length[0]) : NULL;
    const u8* code_a = dual && length[1] ? gmem_host(dual, length[1]) : NULL;
    if (code && (!dual || code_a)) {
        fronts[slot].address = address;
        fronts[slot].dual = dual;
        fronts[slot].key = key;
        fronts[slot].identity = s->identity;
        fronts[slot].epoch = epoch;
        fronts[slot].generation = generation;
        fronts[slot].length = length[0];
        fronts[slot].dual_length = dual ? length[1] : 0;
        fronts[slot].code_hash = XXH3_64bits(code, length[0]);
        fronts[slot].dual_hash = dual ? XXH3_64bits(code_a, length[1]) : 0;
        fronts[slot].stage = stage;
        fronts[slot].points = points;
        fronts[slot].shader = s;
        fronts[slot].used = ++g_mtl.serial;
    }
    g_mtl.stat.shader_slow++;
    g_mtl.stat.shader_ns += plat_ns() - t0;
    return s;
}
void mt_shader_forget(void) {
    memset(fronts, 0, sizeof fronts);
    for (u32 i = 0; i < MTL_SHADERS; i++) {
        [g_mtl.shaders[i].function release];
        [g_mtl.shaders[i].arguments release];
        [g_mtl.shaders[i].compute release];
    }
    memset(g_mtl.shaders, 0, sizeof g_mtl.shaders);
}
