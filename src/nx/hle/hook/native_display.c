/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors
   Native display boundary informed by nxnative dm/gfx/hle_vi.c (MIT),
   Copyright (c) 2026 seedds. */
/* SDK 21.4.4's vi API otherwise calls through its unbooted console vi2 backend.
   The native NVN window presents directly through the runtime's renderer. Its
   Display/Layer/NativeWindow objects are opaque guest tokens, not service handles.
   Vsync uses the existing display clock and real reference-counted kernel event. */
#include "nx/hle/hle.h"
#include "hle/hook/hooks.hook.h"

#define VI_FAILED SNX_RC_VI_OPERATION_FAILED
#define VI_MISSING SNX_RC_VI_NOT_FOUND
#define LOCK() pm_lock(&g_host.vi.lock)
#define RETURN(value) do { pm_unlock(&g_host.vi.lock); return (value); } while (0)
static int display_valid(u64 display) {
    return g_hle.hook.vi_refs && g_hle.hook.vi_display_refs && display == g_hle.hook.vi_objects;
}
static int layer_valid(u64 layer) {
    return g_hle.hook.vi_refs && g_hle.hook.vi_layer_live && layer == g_hle.hook.vi_objects + 8;
}
void native_vi_initialize(CPU* c) {
    (void)c;
    LOCK();
    if (!g_hle.hook.nv_initialized) fatal("vi::Initialize: native graphics not initialized");
    if (!g_hle.hook.vi_objects) {
        g_hle.hook.vi_objects = kmem_alloc(0x1000, MS_KERNEL, PERM_RW);
        if (!g_hle.hook.vi_objects) fatal("vi::Initialize: no memory for native display objects");
    }
    g_hle.hook.vi_refs++;
    pm_unlock(&g_host.vi.lock);
}
void native_vi_finalize(CPU* c) {
    (void)c;
    LOCK();
    if (!g_hle.hook.vi_refs) fatal("vi::Finalize: not initialized");
    if (--g_hle.hook.vi_refs == 0) {
        g_hle.hook.vi_display_refs = g_hle.hook.vi_layer_live = 0;
        g_hle.hook.vi_swap_min = g_hle.hook.vi_swap_max = 0;
    }
    pm_unlock(&g_host.vi.lock);
}
u32 native_vi_open_display(CPU* c, u64 out) {
    LOCK();
    if (!out || !g_hle.hook.vi_refs) RETURN(VI_FAILED);
    snx_st_le64(hook_host(c, out), g_hle.hook.vi_objects);
    g_hle.hook.vi_display_refs++;
    RETURN(0);
}
void native_vi_close_display(CPU* c, u64 display) {
    (void)c;
    LOCK();
    if (!display_valid(display)) fatal("vi::CloseDisplay: invalid display");
    g_hle.hook.vi_display_refs--;
    pm_unlock(&g_host.vi.lock);
}
u32 native_vi_create_layer(CPU* c, u64 out, u64 display) {
    LOCK();
    if (!display_valid(display)) RETURN(VI_MISSING);
    if (!out || g_hle.hook.vi_layer_live) RETURN(VI_FAILED);
    g_hle.hook.vi_layer_live = 1;
    snx_st_le64(hook_host(c, out), g_hle.hook.vi_objects + 8);
    RETURN(0);
}
void native_vi_destroy_layer(CPU* c, u64 layer) {
    (void)c;
    LOCK();
    if (!layer_valid(layer)) fatal("vi::DestroyLayer: invalid layer");
    g_hle.hook.vi_layer_live = 0;
    g_hle.hook.vi_swap_min = g_hle.hook.vi_swap_max = 0;
    pm_unlock(&g_host.vi.lock);
}
u32 native_vi_native_window(CPU* c, u64 out, u64 layer) {
    LOCK();
    if (!layer_valid(layer)) RETURN(VI_MISSING);
    if (!out) RETURN(VI_FAILED);
    snx_st_le64(hook_host(c, out), g_hle.hook.vi_objects + 16);
    RETURN(0);
}
u32 native_vi_vsync_event(CPU* c, u64 out, u64 display) {
    LOCK();
    if (!display_valid(display)) RETURN(VI_MISSING);
    if (!out || !g_hle.vi.vsync) RETURN(VI_FAILED);
    u32 handle = ev_handle(g_hle.vi.vsync);
    if (!handle) RETURN(VI_FAILED);
    /* SDK 21.4.4 AttachReadableHandleToSystemEvent: a self-linked wait list,
       auto clear, initialized/owns-readable flags, readable handle, and
       SystemEvent kind 2 at +0x28. No writable handle is exposed. */
    u8* p = hook_host(c, out);
    memset(p, 0, 0x30);
    snx_st_le64(p, out);
    snx_st_le64(p + 8, out);
    p[0x10] = p[0x11] = p[0x12] = 1;
    snx_st_le32(p + 0x14, handle);
    p[0x28] = 2;
    RETURN(0);
}
u32 native_vi_hdr_status(CPU* c, u64 on, u64 format, u64 peak, u64 display) {
    LOCK();
    if (!display_valid(display)) RETURN(VI_MISSING);
    /* The current native swapchain presents SDR. The SDK writes bool/u32/u16
       here, distinct from the wider vi2 wire reply. */
    if (on) *hook_host(c, on) = 0;
    if (format) snx_st_le32(hook_host(c, format), 0);
    if (peak) snx_st_le16(hook_host(c, peak), 0);
    RETURN(0);
}
u32 native_vi_paper_white(CPU* c, u64 nits, u64 display) {
    LOCK();
    if (!display_valid(display)) RETURN(VI_MISSING);
    if (nits) snx_st_le16(hook_host(c, nits), 203);
    RETURN(0);
}
u32 native_vi_vrr_supported(CPU* c, u64 on, u64 display) {
    LOCK();
    if (!display_valid(display)) RETURN(VI_MISSING);
    if (on) *hook_host(c, on) = 0;
    RETURN(0);
}
u32 native_vi_set_vrr(CPU* c, u64 display, u32 on) {
    (void)c; (void)on;
    LOCK();
    if (!display_valid(display)) RETURN(VI_MISSING);
    /* Capability notification does not enable VRR: it is advertised absent. */
    RETURN(0);
}
u32 native_vi_swap_interval(CPU* c, u64 layer, i32 minimum, i32 maximum) {
    (void)c;
    LOCK();
    if (!layer_valid(layer)) RETURN(VI_MISSING);
    if (minimum < 0 || maximum < minimum) RETURN(VI_FAILED);
    /* Keep the hints; actual native pacing follows NVN's present interval. */
    g_hle.hook.vi_swap_min = minimum;
    g_hle.hook.vi_swap_max = maximum;
    RETURN(0);
}
u32 native_vi_clear_swap_interval(CPU* c, u64 layer) {
    return native_vi_swap_interval(c, layer, 0, 0);
}
u32 native_vi_hdr_luminance(CPU* c, u64 layer, u32 minimum, u32 maximum) {
    (void)c; (void)minimum; (void)maximum;
    LOCK();
    if (!layer_valid(layer)) RETURN(VI_MISSING);
    /* HDR metadata has no effect while the native output is SDR. */
    RETURN(0);
}
