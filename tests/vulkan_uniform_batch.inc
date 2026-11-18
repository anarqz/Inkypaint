/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Eight immutable draws read overlapping uniform ranges and write distinct
   columns. Later binds/scissors overwrite the source state before replay. */
static int check_uniform_draw_batch(void) {
    const u64 gpu = 0x8f0000000ull, cpu = HEAP_BASE + 0x1c000000, target = gpu + 0x4000;
    const u64 constants = gpu + 0x8000;
    GpuChannel* ch = sample_raster_channel(gpu, cpu, 0);
    CHECK(ch);
    u64 fragment[5];
    for (u32 i = 0; i < 4; i++) fragment[i] = 0x4c98078800070000ull | ((u64)(0x40 + i) << 20) | i;
    fragment[4] = 0xe30000000007000full;
    CHECK(mesh_program(gpu + 0x800, fragment, 5, 1));
    const float colors[4][4] = {{1,0,0,1},{0,1,0,1},{0,0,1,1},{1,1,0,1}};
    for (u32 i = 0; i < 8; i++) CHECK(!gmem_write(constants + 256 * (i + 1), colors[i % 4], 16));
    vk_lock();
    rt_clear(ch, target, 4, 4, 0, 0);
    ch->r3d_dirty = ~0u; mx_draw_state_sync(ch);
    DsState* ds = &ch->ds;
    ds->owner = 0x80000021;
    ds->bind.cb_addr[ST_FS][2] = constants; ds->bind.cb_size[ST_FS][2] = 512;
    ds->gen[DS_BIND] = ds_generation_next();
    DrawCall dc = {.topology=4,.count=3,.instances=1};
    vk_render_draw(ds, &dc, &ch->owner); /* prime metadata without deferring */
    u64 reads = g_vk_uniform_reads, hits = g_vk_uniform_hits, copies = g_vk_cb_copies;
    u64 draws = g_vk_drawn;
    int enabled = vk_render_uniform_batch(-1);
    vk_render_uniform_batch(1);
    for (u32 i = 0; i < 8; i++) {
        ds->bind.cb_addr[ST_FS][2] = constants + 256 * i;
        ds->gen[DS_BIND] = ds_generation_next();
        ds->vp.scissor_on = 1;
        ds->vp.scissor_x[0] = (i % 4) | ((i % 4 + 1) << 16);
        ds->vp.scissor_y[0] = 4u << 16;
        ds->gen[DS_VIEWPORTS] = ds_generation_next();
        vk_render_draw(ds, &dc, &ch->owner);
    }
    ds->bind.cb_addr[ST_FS][2] = 0; ds->vp.scissor_x[0] = 0;
    ds->gen[DS_BIND] = ds_generation_next(); ds->gen[DS_VIEWPORTS] = ds_generation_next();
    vk_render_uniform_batch(0);
    CHECK(g_vk_drawn == draws + 8);
    if (enabled) {
        printf("uniform fixture: %llu source reads, %llu prepared binds, %llu copies\n",
            (unsigned long long)(g_vk_uniform_reads-reads),(unsigned long long)(g_vk_uniform_hits-hits),
            (unsigned long long)(g_vk_cb_copies-copies));
        CHECK(g_vk_uniform_reads == reads + 1);
        if (getenv("SNX_TEST_UNIFORM_FALLBACK")) CHECK(g_vk_uniform_hits == hits);
        else CHECK(g_vk_uniform_hits == hits + 8);
    }
    for (u32 x = 0; x < 4; x++) {
        u8 pixel[4]; CHECK(!read_pixel_at(vk_rt_find(target), x, 1, pixel));
        for (u32 k = 0; k < 4; k++) CHECK(pixel[k] == (u8)(colors[x][k] * 255));
    }
    /* A write boundary closes the old group before changing its input bytes.
       Earlier draws retain red/green; the later draw must see new blue. */
    ds->bind.cb_addr[ST_FS][2] = constants;
    ds->gen[DS_BIND] = ds_generation_next();
    ds->vp.scissor_x[0] = 1u << 16; ds->gen[DS_VIEWPORTS] = ds_generation_next();
    vk_render_draw(ds, &dc, &ch->owner);
    vk_render_uniform_batch(1);
    for (u32 i = 0; i < 2; i++) {
        ds->bind.cb_addr[ST_FS][2] = constants + i * 256;
        ds->gen[DS_BIND] = ds_generation_next();
        ds->vp.scissor_x[0] = i | ((i + 1) << 16);
        ds->gen[DS_VIEWPORTS] = ds_generation_next();
        vk_render_draw(ds, &dc, &ch->owner);
    }
    vk_render_uniform_batch(0);
    CHECK(!gmem_write(constants + 256, colors[2], 16));
    ds->bind.cb_addr[ST_FS][2] = constants;
    ds->gen[DS_BIND] = ds_generation_next();
    ds->vp.scissor_x[0] = 2u | (3u << 16); ds->gen[DS_VIEWPORTS] = ds_generation_next();
    vk_render_draw(ds, &dc, &ch->owner);
    for (u32 x = 0; x < 3; x++) {
        u8 pixel[4]; CHECK(!read_pixel_at(vk_rt_find(target), x, 1, pixel));
        for (u32 k = 0; k < 4; k++) CHECK(pixel[k] == (u8)(colors[x][k] * 255));
    }
    /* A target change with identical formats must prime its actual surfaces
       before queuing; the previous pass's alias intervals are not its own. */
    vk_render_draw(ds, &dc, &ch->owner);
    u64 queued = g_vk_uniform_batch_draws;
    ds->tgt.color[0].gva = gpu + 0x6000;
    ds->gen[DS_TARGETS] = ds_generation_next();
    vk_render_uniform_batch(1);
    vk_render_draw(ds, &dc, &ch->owner);
    CHECK(g_vk_uniform_batch_draws == queued);
    vk_render_uniform_batch(0);
    u8 changed[4]; CHECK(!read_pixel_at(vk_rt_find(gpu + 0x6000), 2, 1, changed));
    for (u32 k = 0; k < 4; k++) CHECK(changed[k] == (u8)(colors[2][k] * 255));
    vk_unlock();
    printf("PASS uniform draw batching: preserved bindings, scissors and ordered pixels\n");
    return 0;
}
