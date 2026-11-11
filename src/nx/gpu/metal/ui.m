/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/ui.h"
#include "nx/runtime/platform/overlay.h"
#include "nx/runtime/platform/prepare_screen.h"
#include "nx/runtime/platform/vpad.h"
#include "nx/runtime/platform/hud.h"
#include "nx/runtime/platform/stats.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/log.h"
#include <string.h>

typedef struct {
    float pos[2], uv[2], color[4];
} UiVertex;
static id<MTLTexture> atlas, image;
static id<MTLRenderPipelineState> pipeline;
static id<MTLSamplerState> samplers[2];
static u32 atlas_version, image_version;
static SnxUiQuad quads[4096];
static void texture_update(id<MTLTexture>* texture, u32 w, u32 h, const void* data) {
    [*texture release];
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                 width:w
                                                                                height:h
                                                                             mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = MTLTextureUsageShaderRead;
    *texture = [g_mtl.device newTextureWithDescriptor:d];
    [*texture replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:data bytesPerRow:w * 4];
}
void mt_ui(id<MTLRenderCommandEncoder> e, u32 w, u32 h) {
    if (!pipeline) {
        MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
        d.vertexFunction = [g_mtl.utility newFunctionWithName:@"ui_vertex"];
        d.fragmentFunction = [g_mtl.utility newFunctionWithName:@"ui_fragment"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        d.colorAttachments[0].blendingEnabled = YES;
        d.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
        d.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
        d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        d.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        NSError* error = nil;
        pipeline = [g_mtl.device newRenderPipelineStateWithDescriptor:d error:&error];
        [d.vertexFunction release];
        [d.fragmentFunction release];
        [d release];
        if (!pipeline) fatal("Metal UI pipeline: %s", error.localizedDescription.UTF8String);
        for (u32 i = 0; i < 2; i++) {
            MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor alloc] init];
            sd.minFilter = sd.magFilter = i ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
            samplers[i] = [g_mtl.device newSamplerStateWithDescriptor:sd];
            [sd release];
        }
    }
    SnxUiList list = {quads, 0, 4096};
    int safe[4], aw = 0, ah = 0;
    backend_window_safe(&safe[0], &safe[1], &safe[2], &safe[3]);
    ui_lock();
    u32 version;
    const u32* pixels = ui_atlas(&aw, &ah, &version);
    if (pixels && version != atlas_version) {
        texture_update(&atlas, aw, ah, pixels);
        atlas_version = version;
        ui_atlas_done();
    }
    const u8* ip = ui_image_get(&version);
    if (ip && version != image_version) {
        texture_update(&image, SNX_UI_IMAGE_W, SNX_UI_IMAGE_H, ip);
        image_version = version;
    }
    if (prepare_screen_shown())
        prepare_screen_draw(&list, w, h, safe, overlay_display_percent());
    else {
        vpad_draw(&list, safe);
        vpad_showcase_draw(&list, safe, vpad_showcase_fps(g_mtl.frames, plat_ns()));
        int px, py, scale;
        overlay_place(w, h, &px, &py, &scale);
        stats_draw(&list, safe, scale, plat_ns());
    }
    int px, py, scale;
    overlay_place(w, h, &px, &py, &scale);
    hud_draw(&list, safe, scale);
    overlay_draw(&list, w, h, plat_ns());
    ui_unlock();
    if (!atlas || !list.n) return;
    MtBuffer vertices = mt_upload((u64)list.n * 6 * sizeof(UiVertex), 256);
    UiVertex* v = (UiVertex*)vertices.bytes;
    static const u8 corners[] = {0, 1, 2, 0, 2, 3};
    for (int i = 0; i < list.n; i++) {
        const SnxUiQuad* q = &quads[i];
        id<MTLTexture> t = q->sample == UI_IMAGE && image ? image : atlas;
        for (int k = 0; k < 6; k++) {
            u32 c = corners[k], uv = (c + 4 - (q->turn & 3)) & 3;
            UiVertex* p = &v[i * 6 + k];
            p->pos[0] = q->x + ((c == 1 || c == 2) ? q->w : 0);
            p->pos[1] = q->y + (c >= 2 ? q->h : 0);
            p->uv[0] = (q->u + ((uv == 1 || uv == 2) ? q->uw : 0)) / (float)t.width;
            p->uv[1] = (q->v + (uv >= 2 ? q->vh : 0)) / (float)t.height;
            for (int j = 0; j < 4; j++) p->color[j] = ((q->rgba >> (8 * j)) & 255) / 255.f;
        }
    }
    [e setRenderPipelineState:pipeline];
    [e setCullMode:MTLCullModeNone];
    [e setViewport:(MTLViewport){0, 0, w, h, 0, 1}];
    [e setScissorRect:(MTLScissorRect){0, 0, w, h}];
    [e setVertexBuffer:vertices.buffer offset:vertices.offset atIndex:0];
    float extent[2] = {w, h};
    [e setVertexBytes:extent length:sizeof extent atIndex:1];
    for (int i = 0; i < list.n; i++) {
        const SnxUiQuad* q = &quads[i];
        [e setFragmentTexture:q->sample == UI_IMAGE && image ? image : atlas atIndex:0];
        [e setFragmentSamplerState:samplers[q->sample == UI_SHARP] atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:i * 6 vertexCount:6];
    }
}
