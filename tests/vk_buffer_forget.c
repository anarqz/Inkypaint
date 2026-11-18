/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Exercise the real cache cleanup with nonzero storage in reserved entry zero.
   It was never initialized, and must never be treated as a live allocation.
   Unrelated buffer paths are removed by linker garbage collection. */
#include "nx/gpu/vk/buffer.c"
#include <assert.h>
#include <stdio.h>

Settings g_settings;
static u32 releases, imports;

void vk_uma_forget_all(void) { imports++; }
void vk_defer_buffer(VkBuffer buffer, VmaAllocation memory) {
    if (buffer != (VkBuffer)(uintptr_t)0x1000 || memory != (VmaAllocation)(uintptr_t)0x2000) {
        fprintf(stderr, "cleanup tried to release the reserved cache entry\n");
        exit(1);
    }
    releases++;
}
static void owned(u32 i) {
    g_vb[i].own = 1;
    g_vb[i].buf = (VkBuffer)(uintptr_t)0x1000;
    g_vb[i].mem = (VmaAllocation)(uintptr_t)0x2000;
    own_link(i);
    g_buffer.n++;
    g_buffer.bytes += g_vb[i].len;
}
int main(void) {
    vk_buf_forget_all();
    assert(imports == 1 && !releases);
    u32 first = vb_new(0x400000, 4096), second = vb_new(0x500000, 8192);
    assert(first == 1 && second == 2);
    /* A reused malloc block may contain shader words rather than zeros. */
    Vb poison;
    memset(&poison, 0xa5, sizeof poison);
    memcpy(&g_vb[0], &poison, sizeof poison);
    owned(first);
    vk_buf_forget_all();
    assert(releases == 1 && imports == 2);
    assert(!g_vblive && !g_buffer.n && !g_buffer.bytes && !g_buffer.head && !g_buffer.tail);
    assert(!g_vb[first].len && !g_vb[second].len);
    assert(!memcmp(&g_vb[0], &poison, sizeof poison));
    vk_buf_forget_all();
    assert(releases == 1);
    u32 reused = vb_new(0x600000, 4096);
    assert(reused == second);
    owned(reused);
    vk_buf_forget_all();
    assert(releases == 2 && !g_vblive && !g_buffer.n && !g_buffer.bytes);
    assert(!memcmp(&g_vb[0], &poison, sizeof poison));
    free(g_vb);
    free(g_vbi);
    puts("buffer cleanup preserves entry zero and retires each live allocation once");
    return 0;
}
