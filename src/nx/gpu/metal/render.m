/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/options.h"
#include <string.h>
#include <math.h>

typedef struct {
    u64 vs, fs;
    DsVertexFormat vertex;
    DsBlend blend;
    DsRasterKey raster;
    u64 formats[9];
    u32 topology, discard;
} PipelineKey;
static struct {
    PipelineKey key;
    id<MTLRenderPipelineState> state;
    u64 used, ticket;
    int pending;
    char failure[256];
} pipelines[MTL_PIPES];
static u64 pipeline_epoch;
static u32 pipeline_jobs;
static struct {
    DsDynamic key;
    id<MTLDepthStencilState> state;
    u64 used;
} depth_states[128];
static struct {
    u64 color, depth;
    u32 mask;
    id<MTLRenderPipelineState> state;
    u64 used;
} clear_pipelines[64];
static MTLBlendFactor factor(u32 value) {
    static const MTLBlendFactor table[] = {MTLBlendFactorZero,
                                           MTLBlendFactorOne,
                                           MTLBlendFactorSourceColor,
                                           MTLBlendFactorOneMinusSourceColor,
                                           MTLBlendFactorDestinationColor,
                                           MTLBlendFactorOneMinusDestinationColor,
                                           MTLBlendFactorSourceAlpha,
                                           MTLBlendFactorOneMinusSourceAlpha,
                                           MTLBlendFactorDestinationAlpha,
                                           MTLBlendFactorOneMinusDestinationAlpha,
                                           MTLBlendFactorBlendColor,
                                           MTLBlendFactorOneMinusBlendColor,
                                           MTLBlendFactorBlendAlpha,
                                           MTLBlendFactorOneMinusBlendAlpha,
                                           MTLBlendFactorSourceAlphaSaturated,
                                           MTLBlendFactorSource1Color,
                                           MTLBlendFactorOneMinusSource1Color,
                                           MTLBlendFactorSource1Alpha,
                                           MTLBlendFactorOneMinusSource1Alpha};
    return table[value < 19 ? value : 0];
}
static MTLBlendOperation operation(u32 v) {
    static const MTLBlendOperation table[] = {MTLBlendOperationAdd, MTLBlendOperationSubtract,
                                              MTLBlendOperationReverseSubtract, MTLBlendOperationMin,
                                              MTLBlendOperationMax};
    return table[v < 5 ? v : 0];
}
static MTLPrimitiveType primitive(u32 topology) {
    switch (topology) {
        case 0: return MTLPrimitiveTypePoint;
        case 1: return MTLPrimitiveTypeLine;
        case 3: return MTLPrimitiveTypeLineStrip;
        case 4: return MTLPrimitiveTypeTriangle;
        case 5: return MTLPrimitiveTypeTriangleStrip;
        default: fatal("Metal primitive %u needs index expansion", topology); return MTLPrimitiveTypeTriangle;
    }
}
static id<MTLRenderPipelineState> pipeline(const DsState* ds, const DrawCall* dc, MtShader* vs, MtShader* fs,
                                           MtSurface* rt[8], MtSurface* zt) {
    PipelineKey key = {.vs = vs->identity,
                       .fs = fs ? fs->identity : 0,
                       .vertex = ds->vfmt,
                       .blend = ds->blend,
                       .raster = ds->rkey,
                       .topology = dc->topology,
                       .discard = ds->dyn.discard};
    for (u32 i = 0; i < 8; i++) key.formats[i] = rt[i] ? rt[i]->format.pixel : MTLPixelFormatInvalid;
    key.formats[8] = zt ? zt->format.pixel : MTLPixelFormatInvalid;
    u32 slot = MTL_PIPES;
    for (u32 i = 0; i < MTL_PIPES; i++) {
        if (pipelines[i].key.vs && !memcmp(&pipelines[i].key, &key, sizeof key)) {
            pipelines[i].used = ++g_mtl.serial;
            if (pipelines[i].failure[0]) fatal("Metal render pipeline failed: %s", pipelines[i].failure);
            return pipelines[i].state;
        }
        if (!pipelines[i].pending &&
            (slot == MTL_PIPES || !pipelines[i].key.vs || pipelines[i].used < pipelines[slot].used))
            slot = i;
    }
    if (slot == MTL_PIPES || (g_settings.async_pipelines && pipeline_jobs >= 2)) return nil;
    if (ds->blend.logic_op || ds->rkey.conservative || ds->rkey.alpha_to_one)
        fatal("Metal logic operations, conservative rasterization or alpha tests need shader lowering");
    MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
    d.label = @"Inkypaint guest draw";
    d.vertexFunction = vs->function;
    d.fragmentFunction = fs ? fs->function : nil;
    d.rasterizationEnabled = !ds->dyn.discard;
    d.inputPrimitiveTopology = dc->topology == 0   ? MTLPrimitiveTopologyClassPoint
                               : dc->topology <= 3 ? MTLPrimitiveTopologyClassLine
                                                   : MTLPrimitiveTopologyClassTriangle;
    d.alphaToCoverageEnabled = ds->rkey.alpha_to_coverage;
    d.depthAttachmentPixelFormat = key.formats[8];
    if (zt && zt->format.stencil) d.stencilAttachmentPixelFormat = zt->format.pixel;
    for (u32 i = 0; i < 8; i++) {
        MTLRenderPipelineColorAttachmentDescriptor* c = d.colorAttachments[i];
        c.pixelFormat = key.formats[i];
        u32 mask = ds->blend.mask[i];
        c.writeMask = ((mask & 1) << 3) | ((mask & 2) << 1) | ((mask & 4) >> 1) | ((mask & 8) >> 3);
        c.blendingEnabled = rt[i] && !rt[i]->format.integer && ds->blend.en[i];
        c.rgbBlendOperation = operation(ds->blend.cop[i]);
        c.alphaBlendOperation = operation(ds->blend.aop[i]);
        c.sourceRGBBlendFactor = factor(ds->blend.sc[i]);
        c.destinationRGBBlendFactor = factor(ds->blend.dc[i]);
        c.sourceAlphaBlendFactor = factor(ds->blend.sa[i]);
        c.destinationAlphaBlendFactor = factor(ds->blend.da[i]);
    }
    MTLVertexDescriptor* vd = [[MTLVertexDescriptor alloc] init];
    u32 mask = vs->info.in_mask;
    for (u32 i = 0; i < 32; i++)
        if (mask & (1u << i)) {
            u32 stream = ds->vfmt.stream[i];
            MTLVertexAttributeDescriptor* a = vd.attributes[i];
            if (ds->vfmt.constant & (1u << i)) {
                /* A single float4 (0,0,0,1) in buffer 29, fetched without advancing. */
                a.format = (ds->vfmt.is_int & (1u << i))
                               ? ((ds->vfmt.is_sint & (1u << i)) ? MTLVertexFormatInt4 : MTLVertexFormatUInt4)
                               : MTLVertexFormatFloat4;
                a.bufferIndex = 29;
                a.offset = (ds->vfmt.is_int & (1u << i)) ? 16 : 0;
                vd.layouts[29].stride = 32;
                vd.layouts[29].stepFunction = MTLVertexStepFunctionConstant;
                vd.layouts[29].stepRate = 0;
            } else {
                if (stream >= 28) fatal("Metal vertex stream %u collides with reserved bindings", stream);
                a.format = mt_vertex_format(ds->vfmt.size[i], ds->vfmt.type[i], (ds->vfmt.bgra >> i) & 1);
                if (a.format == MTLVertexFormatInvalid)
                    fatal("Metal vertex attribute format %x/%u unsupported", ds->vfmt.size[i], ds->vfmt.type[i]);
                a.bufferIndex = stream + 1;
                a.offset = ds->vfmt.offset[i];
                vd.layouts[stream + 1].stride = ds->vfmt.stride[stream];
                vd.layouts[stream + 1].stepFunction = (ds->vfmt.instanced & (1u << stream))
                                                          ? MTLVertexStepFunctionPerInstance
                                                          : MTLVertexStepFunctionPerVertex;
                vd.layouts[stream + 1].stepRate = (ds->vfmt.instanced & (1u << stream))
                                                      ? (ds->vfmt.divisor[stream] ? ds->vfmt.divisor[stream] : 1)
                                                      : 1;
            }
        }
    d.vertexDescriptor = vd;
    [vd release];
    [pipelines[slot].state release];
    memset(&pipelines[slot], 0, sizeof pipelines[slot]);
    pipelines[slot].key = key;
    pipelines[slot].used = ++g_mtl.serial;
    if (g_settings.async_pipelines) {
        pipelines[slot].pending = 1;
        pipeline_jobs++;
        u64 epoch = pipeline_epoch, ticket = ++g_mtl.serial;
        pipelines[slot].ticket = ticket;
        [g_mtl.device newRenderPipelineStateWithDescriptor:d completionHandler:^(id<MTLRenderPipelineState> state,NSError* error) {
            MTL_SCOPE {
                mt_lock();pipeline_jobs--;
                if(epoch==pipeline_epoch&&pipelines[slot].ticket==ticket) {
            pipelines[slot].pending = 0;
            if (state)
                pipelines[slot].state = [state retain];
            else
                snprintf(pipelines[slot].failure, sizeof pipelines[slot].failure, "%s",
                         error ? error.localizedDescription.UTF8String : "compiler returned no pipeline");
                }
                mt_unlock();
    }
}];
[d release];
return nil;
}
NSError* error = nil;
id<MTLRenderPipelineState> p = [g_mtl.device newRenderPipelineStateWithDescriptor:d error:&error];
[d release];
if (!p) fatal("Metal render pipeline failed: %s", error.localizedDescription.UTF8String);
pipelines[slot].state = p;
return p;
}
static MTLStencilOperation stencil(u32 op) {
    static const MTLStencilOperation t[] = {MTLStencilOperationKeep,           MTLStencilOperationZero,
                                            MTLStencilOperationReplace,        MTLStencilOperationIncrementClamp,
                                            MTLStencilOperationDecrementClamp, MTLStencilOperationInvert,
                                            MTLStencilOperationIncrementWrap,  MTLStencilOperationDecrementWrap};
    return t[op & 7];
}
static id<MTLDepthStencilState> depth(const DsDynamic* dyn) {
    DsDynamic key = *dyn;
    u32 slot = 0;
    for (u32 i = 0; i < 128; i++) {
        if (depth_states[i].state && !memcmp(&depth_states[i].key, &key, sizeof key)) {
            depth_states[i].used = ++g_mtl.serial;
            return depth_states[i].state;
        }
        if (!depth_states[i].state || depth_states[i].used < depth_states[slot].used) slot = i;
    }
    MTLDepthStencilDescriptor* d = [[MTLDepthStencilDescriptor alloc] init];
    d.depthCompareFunction = dyn->depth_test ? (MTLCompareFunction)dyn->depth_cmp : MTLCompareFunctionAlways;
    d.depthWriteEnabled = dyn->depth_test && dyn->depth_write;
    if (dyn->stencil_test)
        for (u32 i = 0; i < 2; i++) {
            MTLStencilDescriptor* s = [[MTLStencilDescriptor alloc] init];
            s.stencilCompareFunction = dyn->face[i].cmp;
            s.stencilFailureOperation = stencil(dyn->face[i].fail);
            s.depthFailureOperation = stencil(dyn->face[i].zfail);
            s.depthStencilPassOperation = stencil(dyn->face[i].pass);
            s.readMask = dyn->face[i].cmask;
            s.writeMask = dyn->face[i].wmask;
            if (i)
                d.backFaceStencil = s;
            else
                d.frontFaceStencil = s;
            [s release];
        }
    id<MTLDepthStencilState> state = [g_mtl.device newDepthStencilStateWithDescriptor:d];
    [d release];
    [depth_states[slot].state release];
    depth_states[slot].key = key;
    depth_states[slot].state = state;
    depth_states[slot].used = ++g_mtl.serial;
    return state;
}
static void targets(const DsState* ds, MtSurface* rt[8], MtSurface** zt) {
    if (ds->tgt.msaa) fatal("Metal multisampled guest targets need sample-layout conversion");
    for (u32 i = 0; i < 8; i++) rt[i] = i < ds->tgt.count ? mt_target(&ds->tgt.color[i], 0) : NULL;
    *zt = mt_target(&ds->tgt.depth, 1);
}
/* The pass that draws to these targets. Draws to the same targets share one pass: on this GPU each pass loads and
   stores every attachment, so a pass for each draw cost more than the draws. Whoever needs another encoder, or reads
   an attachment, ends the pass (mt_end). */
static id<MTLRenderCommandEncoder> begin(MtSurface* rt[8], MtSurface* zt) {
    id<MTLBuffer> visibility = mt_query_buffer();
    int same = g_mtl.render && g_mtl.pass_depth == zt && (!visibility || g_mtl.pass_visibility) && !(zt && zt->clear);
    for (u32 i = 0; i < 8; i++) same = same && g_mtl.pass_color[i] == rt[i] && !(rt[i] && rt[i]->clear);
    if (same) return g_mtl.render;
    mt_end();
    MTLRenderPassDescriptor* d = [MTLRenderPassDescriptor renderPassDescriptor];
    for (u32 i = 0; i < 8; i++)
        if (rt[i]) mt_surface_attach(d, rt[i], i, 0);
    if (zt) mt_surface_attach(d, zt, 0, 1);
    d.visibilityResultBuffer = visibility;
    g_mtl.stat.passes++;
    g_mtl.render = [[mt_command() renderCommandEncoderWithDescriptor:d] retain];
    for (u32 i = 0; i < 8; i++) g_mtl.pass_color[i] = rt[i];
    g_mtl.pass_depth = zt;
    g_mtl.pass_visibility = visibility != nil;
    g_mtl.pass_counting = 0;
    return g_mtl.render;
}
static void batch(void) {
    if (g_mtl.old & 1) mt_end();
    g_mtl.bind_epoch++;
    /* New pages only: a draw's setup may use at most 24 MiB. Keep eight MiB for the next batch boundary. */
    u64 used = 0;
    for (u32 i = 0; i < g_mtl.npages; i++) used += g_mtl.pages[i].buffer.length;
    if (used >= 8u << 20) {
        mt_why(MT_WHY_BATCH);
        mt_submit(0);
    }
}
void mt_render_draw(const DsState* ds, const DrawCall* dc, DrawOwner* owner) {
    (void)owner;
    if (!dc->count && !dc->indirect) return;
    batch();
    if (ds->prog.on & 0x1c || ds->prog.xfb_on)
        fatal("Metal geometry, tessellation and transform feedback require stage lowering");
    MtSurface *rt[8], *zt;
    targets(ds, rt, &zt);
    u32 w = zt ? zt->width : 0, h = zt ? zt->height : 0;
    for (u32 i = 0; i < 8; i++)
        if (rt[i]) {
            w = rt[i]->width;
            h = rt[i]->height;
            break;
        }
    if (!w || !h) return;
    MT_TRACE("draw %u: color %llx %ux%u key %x (+%u), depth %llx, %u vertices x %u\n", (u32)g_mtl.stat.draws,
             (unsigned long long)(rt[0] ? rt[0]->address : 0), w, h, rt[0] ? rt[0]->key : 0, ds->tgt.count,
             (unsigned long long)(zt ? zt->address : 0), dc->count, dc->instances);
    int flip_y = !(ds->dyn.window_origin & DS_ORIGIN_LOWER_LEFT);
    if (ds->vp.transform_on) flip_y ^= (ds->vp.scale[0][1] < 0) ^ (((ds->vp.swizzle[0] >> 4) & 7) == 3);
    MtShader* vs = mt_shader(ds, NULL, ST_VS, 0, (dc->topology == 0) | (flip_y ? 4 : 0));
    MtShader* fs =
        (ds->prog.on & (1u << 5)) ? mt_shader(ds, NULL, ST_FS, ~vs->info.out_mask, ds->dyn.alpha_test ? 2 : 0) : NULL;
    MtBindings vb = mt_bind(vs, ds, NULL), fb = {0};
    if (fs) fb = mt_bind(fs, ds, NULL);
    /* Uploads may close a render encoder, so resolve every resource before beginning the pass. */
    /* Bound streams survive shader changes in NVN. Fetch only streams the current vertex program reads. */
    u32 needed_streams = 0;
    for (u32 attribute = 0; attribute < 32; attribute++)
        if ((vs->info.in_mask & ~ds->vfmt.constant) & (1u << attribute)) {
            u32 stream = ds->vfmt.stream[attribute];
            if (stream < 28) needed_streams |= 1u << stream;
        }
    MtBuffer streams[28] = {0};
    for (u32 i = 0; i < 28; i++)
        if ((ds->vfmt.stream_on & needed_streams) & (1u << i)) {
            u64 size = ds->vbuf.size[i];
            if (size > 8u << 20)
                fatal("Metal vertex buffer needs range slicing (%llu bytes)", (unsigned long long)size);
            if (size) {
                streams[i] = mt_guest_kept(ds->vbuf.addr[i], size);
                g_mtl.stat.vertex_bytes += size;
            }
        }
    MtBuffer indices = {0}, indirect = {0};
    u32 ib = ds->index.format == 0 ? 1 : ds->index.format == 1 ? 2 : 4;
    if (dc->indexed) {
        if (dc->indexed == 3) {
            indices = mt_upload((u64)dc->count * 4, 256);
            memcpy(indices.bytes, dc->inline_indices + dc->first, (u64)dc->count * 4);
            ib = 4;
        } else {
            indices = mt_guest_kept(ds->index.addr + (u64)dc->first * ib, (u64)dc->count * ib);
            g_mtl.stat.index_bytes += (u64)dc->count * ib;
        }
        if (ib == 1 || (ds->index.restart && ds->index.restart_index != (ib == 2 ? 0xffffu : 0xffffffffu))) {
            indices = mt_indices(indices, dc->count, ib, ds->index.restart, ds->index.restart_index);
            ib = 4;
        }
    }
    if (dc->indirect) fatal("Metal indirect draws need argument translation");
    (void)indirect;
    MtBuffer zero = mt_upload(32, 256);
    u32 defaults[8] = {0, 0, 0, 0x3f800000, 0, 0, 0, 1};
    memcpy(zero.bytes, defaults, 32);
    id<MTLRenderPipelineState> p = pipeline(ds, dc, vs, fs, rt, zt);
    if (!p) return;
    DsDynamic depth_key = ds->dyn;
    if (!zt) {
        depth_key.depth_test = depth_key.depth_write = depth_key.stencil_test = 0;
    } else if (!zt->format.stencil)
        depth_key.stencil_test = 0;
    id<MTLDepthStencilState> z = depth(&depth_key);
    id<MTLRenderCommandEncoder> e = begin(rt, zt);
    [e setRenderPipelineState:p];
    [e setDepthStencilState:z];
    [e setCullMode:ds->dyn.cull == DS_CULL_FRONT  ? MTLCullModeFront
                   : ds->dyn.cull == DS_CULL_BACK ? MTLCullModeBack
                                                  : MTLCullModeNone];
    int cw = ds->dyn.front_cw ^ !!(ds->dyn.window_origin & DS_ORIGIN_FLIP_Y);
    [e setFrontFacingWinding:cw ? MTLWindingClockwise : MTLWindingCounterClockwise];
    [e setTriangleFillMode:ds->rkey.polygon == DS_POLYGON_LINE ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
    [e setDepthClipMode:ds->rkey.depth_clamp ? MTLDepthClipModeClamp : MTLDepthClipModeClip];
    [e setBlendColorRed:ds->dyn.blend_const[0]
                  green:ds->dyn.blend_const[1]
                   blue:ds->dyn.blend_const[2]
                  alpha:ds->dyn.blend_const[3]];
    [e setStencilFrontReferenceValue:ds->dyn.face[0].ref backReferenceValue:ds->dyn.face[1].ref];
    float bias[3];
    ds_depth_bias(&ds->dyn, 1, bias);
    [e setDepthBias:bias[0] slopeScale:bias[2] clamp:bias[1]];
    double sx = fabs(ds->vp.scale[0][0]), sy = ds->vp.scale[0][1];
    double tx = ds->vp.translate[0][0], ty = ds->vp.translate[0][1];
    MTLViewport vp = {tx - sx, ty - sy, 2 * sx, 2 * sy, ds->vp.z_near[0], ds->vp.z_far[0]};
    if (!ds->vp.transform_on)
        vp = (MTLViewport){ds->dyn.clip_x,
                           ds->dyn.clip_y,
                           ds->dyn.clip_width ? ds->dyn.clip_width : w,
                           ds->dyn.clip_height ? ds->dyn.clip_height : h,
                           0,
                           1};
    if (ds->dyn.window_origin & DS_ORIGIN_LOWER_LEFT) {
        vp.originY += ds->dyn.clip_height;
        vp.height = -vp.height;
    }
    if (ds->vp.transform_on && ((ds->vp.swizzle[0] >> 4) & 7) == 3) {
        vp.originY += vp.height;
        vp.height = -vp.height;
    }
    if (vp.height < 0) {
        vp.originY += vp.height;
        vp.height = -vp.height;
    }
    if (ds->vp.transform_on && (ds->vp.scale[0][2] != 0 || ds->vp.translate[0][2] != 0)) {
        vp.znear = ds->vp.translate[0][2] - (ds->dyn.depth_mode ? 0 : ds->vp.scale[0][2]);
        vp.zfar = ds->vp.translate[0][2] + ds->vp.scale[0][2];
    }
    vp.znear = fmax(0, fmin(1, vp.znear));
    vp.zfar = fmax(0, fmin(1, vp.zfar));
    if (vp.width <= 0 || vp.height <= 0) return;
    [e setViewport:vp];
    u32 x0 = 0, y0 = 0, x1 = w, y1 = h;
    if (ds->vp.scissor_on & 1) {
        x0 = ds->vp.scissor_x[0] & 0xffff;
        x1 = ds->vp.scissor_x[0] >> 16;
        y0 = ds->vp.scissor_y[0] & 0xffff;
        y1 = ds->vp.scissor_y[0] >> 16;
    }
    if (x0 > w) x0 = w;
    if (y0 > h) y0 = h;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    u32 scissor_h = y1 - y0;
    if (ds->dyn.window_origin & DS_ORIGIN_LOWER_LEFT) { y0 = ds->dyn.clip_height > y1 ? ds->dyn.clip_height - y1 : 0; }
    [e setScissorRect:(MTLScissorRect){x0, y0, x1 - x0, scissor_h}];
    for (u32 i = 0; i < 28; i++)
        if (streams[i].buffer) [e setVertexBuffer:streams[i].buffer offset:streams[i].offset atIndex:i + 1];
    [e setVertexBuffer:zero.buffer offset:zero.offset atIndex:29];
    mt_bind_use(&vb, e, ST_VS);
    if (fs) mt_bind_use(&fb, e, ST_FS);
    float push[16] = {0, ds->dyn.depth_mode ? 0 : 1, 0, 0};
    u32 base = dc->base_instance - ds->dyn.depth_word;
    memcpy(&push[0], &base, 4);
    u32 extent =
        (ds->dyn.clip_width ? ds->dyn.clip_width : w) | ((ds->dyn.clip_height ? ds->dyn.clip_height : h) << 16);
    memcpy(&push[3], &extent, 4);
    push[4] = ds->dyn.alpha_test ? 1 : 0;
    push[5] = ds->dyn.alpha_func;
    push[6] = ds->dyn.alpha_ref;
    push[7] = ds->dyn.sprite_origin == !!(ds->dyn.window_origin & DS_ORIGIN_LOWER_LEFT) ? 1 : 0;
    u32 origin[2] = {!!(ds->dyn.window_origin & DS_ORIGIN_LOWER_LEFT), ds->dyn.clip_height};
    memcpy(&push[10], origin, 8);
    push[12] = (dc->state_flags & DS_DRAW_POINT_SIZE) && dc->point_size > 0 ? dc->point_size : 1;
    [e setVertexBytes:push length:sizeof push atIndex:MTL_PUSH_INDEX];
    if (fs) [e setFragmentBytes:push length:sizeof push atIndex:MTL_PUSH_INDEX];
    u32 instances = dc->instances ? dc->instances : 1;
    mt_query_draw(ds->owner, e);
    if (x1 > x0 && y1 > y0 && ds->dyn.cull != DS_CULL_FRONT_AND_BACK) {
        if (dc->indexed)
            [e drawIndexedPrimitives:primitive(dc->topology)
                          indexCount:dc->count
                           indexType:ib == 2 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32
                         indexBuffer:indices.buffer
                   indexBufferOffset:indices.offset
                       instanceCount:instances
                          baseVertex:(i32)dc->base_vertex
                        baseInstance:dc->base_instance];
        else
            [e drawPrimitives:primitive(dc->topology)
                  vertexStart:dc->first
                  vertexCount:dc->count
                instanceCount:instances
                 baseInstance:dc->base_instance];
        for (u32 i = 0; i < 8; i++)
            if (rt[i] && fs && ds->blend.mask[i] && ((fs->info.sph[18] >> (4 * i)) & 15)) {
                rt[i]->dirty = 1;
                rt[i]->revision = ++g_mtl.serial;
            }
        int zwrite = ds->dyn.depth_test && ds->dyn.depth_write;
        if (ds->dyn.stencil_test)
            for (u32 face = 0; face < 2; face++)
                zwrite |= ds->dyn.face[face].wmask &&
                          (ds->dyn.face[face].fail != DS_STENCIL_KEEP || ds->dyn.face[face].zfail != DS_STENCIL_KEEP ||
                           ds->dyn.face[face].pass != DS_STENCIL_KEEP);
        if (zt && zwrite) {
            zt->dirty = 1;
            zt->revision = ++g_mtl.serial;
        }
        g_draws++;
        g_mtl.stat.draws++;
        g_mtl.pass_draws++;
    }
    mt_bind_written(&vb, 0);
    if (fs) mt_bind_written(&fb, 0);
}
static void partial_clear(const DsState* ds, const DrawClear* c) {
    if (c->layer) fatal("Metal clear layer %u requires layered targets", c->layer);
    MtSurface *rt[8] = {0}, *zt = c->aspects ? mt_target(&ds->tgt.depth, 1) : NULL;
    if (c->color_mask && c->slot < ds->tgt.count) rt[0] = mt_target(&ds->tgt.color[c->slot], 0);
    if (!rt[0] && !zt) return;
    u32 w = rt[0] ? rt[0]->width : zt->width, h = rt[0] ? rt[0]->height : zt->height;
    u32 x0 = 0, y0 = 0, x1 = w, y1 = h;
    if (c->scissored) {
        x0 = ds->vp.scissor_x[0] & 0xffff;
        x1 = ds->vp.scissor_x[0] >> 16;
        y0 = ds->vp.scissor_y[0] & 0xffff;
        y1 = ds->vp.scissor_y[0] >> 16;
    }
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    if (x0 >= x1 || y0 >= y1) return;
    if (ds->dyn.window_origin & DS_ORIGIN_LOWER_LEFT) {
        u32 old = y0, clip = ds->dyn.clip_height;
        y0 = clip > y1 ? clip - y1 : 0;
        y1 = clip > old ? clip - old : 0;
        if (y1 > h) y1 = h;
        if (y0 >= y1) return;
    }
    u32 height = y1 - y0;
    u64 color = rt[0] ? rt[0]->format.pixel : 0, zeta = zt ? zt->format.pixel : 0;
    u32 slot = 0;
    id<MTLRenderPipelineState> pipe = nil;
    for (u32 i = 0; i < 64; i++) {
        if (clear_pipelines[i].state && clear_pipelines[i].color == color && clear_pipelines[i].depth == zeta &&
            clear_pipelines[i].mask == c->color_mask) {
            slot = i;
            pipe = clear_pipelines[i].state;
            break;
        }
        if (!clear_pipelines[i].state || clear_pipelines[i].used < clear_pipelines[slot].used) slot = i;
    }
    if (!pipe) {
        MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
        d.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
        d.vertexFunction = [g_mtl.utility newFunctionWithName:@"clear_vertex"];
        if (rt[0])
            d.fragmentFunction = [g_mtl.utility
                newFunctionWithName:rt[0]->format.integer ? (rt[0]->format.sint ? @"clear_sint" : @"clear_uint")
                                                          : @"clear_float"];
        d.colorAttachments[0].pixelFormat = color;
        u32 mask = c->color_mask;
        d.colorAttachments[0].writeMask = ((mask & 1) << 3) | ((mask & 2) << 1) | ((mask & 4) >> 1) | ((mask & 8) >> 3);
        d.depthAttachmentPixelFormat = zeta;
        if (zt && zt->format.stencil) d.stencilAttachmentPixelFormat = zeta;
        NSError* error = nil;
        pipe = [g_mtl.device newRenderPipelineStateWithDescriptor:d error:&error];
        [d.vertexFunction release];
        [d.fragmentFunction release];
        [d release];
        if (!pipe) fatal("Metal partial clear pipeline: %s", error.localizedDescription.UTF8String);
        [clear_pipelines[slot].state release];
        clear_pipelines[slot].state = pipe;
        clear_pipelines[slot].color = color;
        clear_pipelines[slot].depth = zeta;
        clear_pipelines[slot].mask = c->color_mask;
    }
    clear_pipelines[slot].used = ++g_mtl.serial;
    DsDynamic dynamic = {0};
    dynamic.depth_cmp = DS_CMP_ALWAYS;
    dynamic.depth_write = zt && !!(c->aspects & 1);
    dynamic.depth_test = dynamic.depth_write;
    dynamic.stencil_test = zt && zt->format.stencil && !!(c->aspects & 2);
    for (u32 i = 0; i < 2; i++) {
        dynamic.face[i].cmp = DS_CMP_ALWAYS;
        dynamic.face[i].pass = DS_STENCIL_REPLACE;
        dynamic.face[i].cmask = dynamic.face[i].wmask = 255;
    }
    id<MTLDepthStencilState> state = depth(&dynamic);
    id<MTLRenderCommandEncoder> e = begin(rt, zt);
    [e setRenderPipelineState:pipe];
    [e setDepthStencilState:state];
    [e setCullMode:MTLCullModeNone];
    /* The pass may hold what the draw before left. */
    [e setTriangleFillMode:MTLTriangleFillModeFill];
    [e setDepthClipMode:MTLDepthClipModeClamp];
    [e setDepthBias:0 slopeScale:0 clamp:0];
    mt_query_draw(MT_NO_OWNER, e);
    [e setViewport:(MTLViewport){0, 0, w, h, 0, 1}];
    [e setScissorRect:(MTLScissorRect){x0, y0, x1 - x0, height}];
    [e setStencilReferenceValue:c->stencil & 255];
    struct {
        u32 color[4];
        float depth;
        u32 pad[3];
    } params = {.depth = fmax(0, fmin(1, c->depth))};
    memcpy(params.color, c->color, 16);
    [e setVertexBytes:&params length:sizeof params atIndex:0];
    if (rt[0]) [e setFragmentBytes:&params length:sizeof params atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    if (rt[0]) {
        rt[0]->dirty = 1;
        rt[0]->revision = ++g_mtl.serial;
    }
    if (zt) {
        zt->dirty = 1;
        zt->revision = ++g_mtl.serial;
    }
}
void mt_render_clear(const DsState* ds, const DrawClear* c, const DrawOwner* owner) {
    (void)owner;
    batch();
    g_mtl.stat.clears++;
    MT_TRACE("clear: color %llx, depth %llx, mask %x aspects %x scissored %d\n",
             (unsigned long long)(c->slot < ds->tgt.count ? ds->tgt.color[c->slot].gva : 0),
             (unsigned long long)ds->tgt.depth.gva, c->color_mask, c->aspects, c->scissored);
    if (c->scissored || c->layer || (c->color_mask && c->color_mask != 15)) {
        partial_clear(ds, c);
        return;
    }
    if (ds->tgt.msaa) fatal("Metal multisampled clear requires sample-layout conversion");
    /* A whole-surface clear becomes the load action of the pass that next draws to the surface. Whoever reads the
       surface before that makes it happen (mt_surface_settle). */
    if (c->color_mask && c->slot < ds->tgt.count) {
        MtSurface* s = mt_clear_target(&ds->tgt.color[c->slot], 0, 0);
        if (s) {
            float floats[4];
            memcpy(floats, c->color, 16);
            if (mt_in_pass(s)) mt_end();
            for (u32 i = 0; i < 4; i++)
                s->clear_color[i] =
                    s->format.integer ? (s->format.sint ? (double)(i32)c->color[i] : (double)c->color[i]) : floats[i];
            s->clear |= 1;
            s->dirty = 1;
            s->revision = ++g_mtl.serial;
            if (g_mtl.old & 1) mt_surface_settle(s);
        }
    }
    if (c->aspects) {
        MtFormat f = mt_depth_format(ds->tgt.depth.format);
        int preserve = f.stencil ? (c->aspects & 3) != 3 : !(c->aspects & 1);
        MtSurface* zt = mt_clear_target(&ds->tgt.depth, 1, preserve);
        if (zt && ((c->aspects & 1) || ((c->aspects & 2) && zt->format.stencil))) {
            if (mt_in_pass(zt)) mt_end();
            if (c->aspects & 1) {
                zt->clear |= 2;
                zt->clear_depth = fmax(0, fmin(1, c->depth));
            }
            if ((c->aspects & 2) && zt->format.stencil) {
                zt->clear |= 4;
                zt->clear_stencil = c->stencil & 255;
            }
            zt->dirty = 1;
            zt->revision = ++g_mtl.serial;
        }
        if (zt && (g_mtl.old & 1)) mt_surface_settle(zt);
    }
}
void mt_render_compute(const DispatchState* dx) {
    batch();
    mt_end();
    if (!dx->grid[0] || !dx->grid[1] || !dx->grid[2]) return;
    g_mtl.stat.computes++;
    MtShader* sh = mt_shader(NULL, dx, ST_CS, 0, 0);
    MtBindings b = mt_bind(sh, NULL, dx);
    NSError* error = nil;
    if (!sh->compute) sh->compute = [g_mtl.device newComputePipelineStateWithFunction:sh->function error:&error];
    id<MTLComputePipelineState> p = sh->compute;
    if (!p) fatal("Metal compute pipeline failed: %s", error.localizedDescription.UTF8String);
    u64 threads = (u64)dx->block[0] * dx->block[1] * dx->block[2];
    if (threads > p.maxTotalThreadsPerThreadgroup) fatal("Metal compute workgroup exceeds the device limit");
    if (dx->indirect) fatal("Metal indirect dispatch needs argument translation");
    id<MTLComputeCommandEncoder> e = [mt_command() computeCommandEncoder];
    e.label = [NSString stringWithFormat:@"Inkypaint Maxwell compute %llx", (unsigned long long)dx->code];
    [e setComputePipelineState:p];
    mt_bind_use(&b, e, ST_CS);
    u32 push[16] = {0};
    [e setBytes:push length:sizeof push atIndex:MTL_PUSH_INDEX];
    [e dispatchThreadgroups:MTLSizeMake(dx->grid[0], dx->grid[1], dx->grid[2])
        threadsPerThreadgroup:MTLSizeMake(dx->block[0], dx->block[1], dx->block[2])];
    [e endEncoding];
    mt_bind_written(&b, 1);
}

void mt_render_forget(void) {
    mt_end();
    pipeline_epoch++;
    for (u32 i = 0; i < MTL_PIPES; i++) { [pipelines[i].state release]; }
    for (u32 i = 0; i < 128; i++) [depth_states[i].state release];
    for (u32 i = 0; i < 64; i++) [clear_pipelines[i].state release];
    memset(clear_pipelines, 0, sizeof clear_pipelines);
    memset(pipelines, 0, sizeof pipelines);
    memset(depth_states, 0, sizeof depth_states);
}
