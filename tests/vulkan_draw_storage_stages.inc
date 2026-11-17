/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* A geometry stage's overlapping bindings need its alias map. A read-only vertex stage keeps its independent
   bindings: writes of different shader stages are not ordered against one another. This fixture maps its own memory
   rather than relying on a previous mirror test. No extracted shaders or game data are used. */
static int check_draw_storage_stages(void) {
    const u64 gva = 0x4f0000000ull, cpu = HEAP_BASE + 0x37000000;
    CHECK(mem_map(cpu, 0x10000, MS_NORMAL, PERM_RW) == 0);
    gmmu_map(gva, cpu, 0x10000);
    VkDrawStorage draw = {0};
    draw.n[ST_GS] = 2; /* the geometry stage writes 256 bytes and reads an overlapping binding */
    draw.b[ST_GS][0] = (VkDrawGbuf){.addr = gva, .size = 256, .writable = 1};
    draw.b[ST_GS][1] = (VkDrawGbuf){.addr = gva + 64, .size = 64};
    draw.n[ST_VS] = 1; /* the vertex stage reads 64 of them */
    draw.b[ST_VS][0] = (VkDrawGbuf){.addr = gva + 64, .size = 64};
    vk_lock();
    CHECK(vk_draw_storage_any(&draw));
    CHECK(vk_buf_draw_has_alias(&draw) == 1);
    CHECK(vk_buf_draw_prepare(&draw));
    /* the page table of the aliased binding is in its map */
    CHECK(draw.map_buf[ST_GS] && draw.map_size[ST_GS] > 48 * 4);
    CHECK(draw.b[ST_GS][0].aliased && draw.b[ST_GS][1].aliased);
    CHECK(!draw.b[ST_VS][0].aliased && draw.map_size[ST_VS] == 48 * 4);
    CHECK(draw.map_buf[ST_VS] && !draw.map_buf[ST_FS]); /* the fragment stage has no global memory */
    vk_buf_writable_abort();
    vk_unlock();
    /* the same storage only read, by the geometry stage alone: nothing is written, so nothing aliases */
    VkDrawStorage read = {0};
    read.n[ST_GS] = 1;
    read.b[ST_GS][0] = (VkDrawGbuf){.addr = gva, .size = 256};
    vk_lock();
    CHECK(vk_draw_storage_any(&read) && vk_buf_draw_has_alias(&read) == 0);
    vk_unlock();
    vk_lock(); vk_finish(); vk_unlock();
    CHECK(mem_unmap(cpu, 0x10000) == 0);
    printf("draw storage: geometry bindings share their alias map; read-only vertex bindings remain independent\n");
    return 0;
}
