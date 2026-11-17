/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Exercise the actual timestamp allocator without a GPU. A copy recorded while a rendering pass is held must
   not reuse either of that pass's queries. Reserving the last pair must also leave the pass closable when a
   subsequent copy has no query capacity. Unrelated profiler functions are removed by linker garbage collection. */
#include "nx/gpu/vk/gpuprof.c"
#include <assert.h>
#include <stdarg.h>

Settings g_settings;
VkState g_vk;
u64 g_vk_drawn, g_vk_dispatches;
u64 g_rec_xfers, g_rec_barriers, g_rec_xfer_kind[3], g_rec_buf_bytes;
PFN_vkCreateQueryPool vkCreateQueryPool;

static GpSlot slot;
static u32 written[16], nwritten;

u32 vk_frame_slot(void) { return 0; }
int inkypaint_graphics_engine_scale(void) { return 0; }
int vk_ok_(VkResult r, const char* what, const char* file, int line) {
    (void)what; (void)file; (void)line;
    return r == VK_SUCCESS;
}
void logf_(int level, const char* fmt, ...) { (void)level; (void)fmt; }
void rec_CmdResetQueryPool(VkCommandBuffer cb, VkQueryPool pool, u32 first, u32 count) {
    (void)cb; (void)pool; (void)first; (void)count;
    assert(!"test slot is already reset");
}
void rec_CmdWriteTimestamp2(VkCommandBuffer cb, VkPipelineStageFlags2 stage, VkQueryPool pool, u32 query) {
    (void)cb; (void)stage; (void)pool;
    assert(query < GP_QUERIES && nwritten < 16);
    written[nwritten++] = query;
}
void vk_rec_pass_area(u32* w, u32* h) { *w = *h = 1; }

static void reset(void) {
    memset(&slot, 0, sizeof slot);
    slot.reset = 1;
    g_slot[0] = &slot;
    g_on = 1;
    g_dead = g_in_pass = 0;
    g_cur_cb = VK_NULL_HANDLE;
    nwritten = 0;
}

int main(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)1;
    reset();
    vk_gpuprof_cb_begin(cb);
    vk_gpuprof_pass_begin(cb, NULL, NULL);
    assert(vk_gpuprof_op_begin(cb, VK_OP_COPY, 0, 16));
    vk_gpuprof_op_end(cb);
    vk_gpuprof_pass_end(cb);
    vk_gpuprof_cb_end(cb, VK_SUB_PRESENT, 1);
    assert(slot.used == 6 && slot.nsub == 1 && slot.npass == 1 && slot.ndisp == 1);
    assert(nwritten == 6);
    for (u32 i = 0; i < nwritten; i++)
        for (u32 j = i + 1; j < nwritten; j++) assert(written[i] != written[j]);
    assert(written[1] == slot.pass[0].qi && written[4] == slot.pass[0].qi + 1);
    assert(written[2] == slot.disp[0].qi && written[3] == slot.disp[0].qi + 1);

    reset();
    g_cur_cb = cb;
    slot.used = GP_QUERIES - 2;
    vk_gpuprof_pass_begin(cb, NULL, NULL);
    assert(!vk_gpuprof_op_begin(cb, VK_OP_COPY, 0, 16));
    vk_gpuprof_pass_end(cb);
    assert(slot.used == GP_QUERIES && slot.npass == 1 && slot.ndisp == 0);
    assert(nwritten == 2 && written[0] == GP_QUERIES - 2 && written[1] == GP_QUERIES - 1);
    puts("GPU profiler query reservations passed");
    return 0;
}
