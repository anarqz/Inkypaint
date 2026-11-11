/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Independent CPU-readable lighting targets share the deferred image queue on hosts without ownership traps. */
static int check_linear_readback_batch(void) {
    const u64 va = 0x7d0000000ull, cpu = HEAP_BASE + 0x780000;
    GpuChannel* ch = calloc(1, sizeof *ch);
    CHECK(ch);
    if (own_traps() || getenv("SNX_SERIAL_LINEAR_READBACK")) { free(ch); return 0; }
    vk_rt_publish_linear();
    vk_gfx_image_land();
    vk_finish();
    gmmu_map(va, cpu, 0x10000);
    for (u32 i = 0; i < 2; i++) {
        u32* r = ch->r3d;
        u64 address = va + i * 0x4000;
        float color[4] = {i ? 0 : 1, 0, i ? 1 : 0, 1};
        u8 before[1024];
        memset(before, 0x19, sizeof before);
        gmem_write(address, before, sizeof before);
        r[0x487] = 1;
        r[0x200] = (u32)(address >> 32);
        r[0x201] = (u32)address;
        r[0x202] = 64; /* 16 RGBA pixels per row */
        r[0x203] = 16;
        r[0x204] = 0xd5;
        r[0x205] = 0x1000; /* pitch linear */
        r[0x206] = 1;
        memcpy(&r[0x360], color, sizeof color);
        engine_clear(ch, 15 << 2);
        vk_render_end();
    }
    u64 finishes = g_vk_finishes;
    vk_rt_publish_linear();
    CHECK(g_vk_finishes == finishes);
    CHECK(vk_gfx_image_pending(va, 1024) && vk_gfx_image_pending(va + 0x4000, 1024));
    vk_gfx_image_put_aside();
    CHECK(g_vk_finishes == finishes);
    vk_gfx_image_land();
    for (u32 i = 0; i < 2; i++) {
        const u8 expected[4] = {i ? 0 : 255, 0, i ? 255 : 0, 255};
        u8 pixels[1024];
        gmem_read(va + i * 0x4000, pixels, sizeof pixels);
        for (u32 j = 0; j < sizeof pixels; j += 4) CHECK(!memcmp(pixels + j, expected, 4));
    }
    CHECK(!vk_gfx_image_pending(va, 0x8000));
    free(ch);
    puts("linear readbacks: independent targets deferred without per-target waits, exact pixels preserved");
    return 0;
}

/* The upscaler's storage texture becomes a GPU-resident target. Sampling it keeps the same image, with exact
   dimensions and colors; the sRGB decode still runs in the compute shader. No full-frame CPU readback is needed. */
static int check_upscale_resident(void) {
    const u64 va = 0x7d1000000ull, cpu = HEAP_BASE + 0x790000, dstva = va + 0x4000;
    GpuChannel* ch = calloc(1, sizeof *ch);
    CHECK(ch);
    gmmu_map(va, cpu, 0x10000);
    u32* r = ch->r3d;
    float color[4] = {0.5f, 0.25f, 0.75f, 1};
    r[0x487] = 1;
    r[0x200] = (u32)(va >> 32);
    r[0x201] = (u32)va;
    r[0x202] = 64;
    r[0x203] = 16;
    r[0x204] = 0xd5;
    r[0x205] = 0x1000;
    r[0x206] = 1;
    memcpy(&r[0x360], color, sizeof color);
    engine_clear(ch, 15 << 2);
    vk_render_end();
    Surf* src = vk_rt_find(va);
    const u32 rgba8 = 0x08 | 2u << 7 | 2u << 10 | 2u << 13 | 2u << 16 |
                      2u << 19 | 3u << 22 | 4u << 25 | 5u << 28;
    const u32 tic[8] = {rgba8, (u32)dstva, (u32)(dstva >> 32) | 3u << 21, 0,
                        31u | 1u << 23, 31u, 0, 0};
    CHECK(src);
    CHECK(vk_rt_format_key(VK_FORMAT_UNDEFINED) == 0);
    CHECK(vk_rt_format(vk_rt_format_key(VK_FORMAT_R8G8B8A8_UNORM)).vk == VK_FORMAT_R8G8B8A8_UNORM);
    for (int decode = 0; decode <= 1; decode++) {
        Surf* texture = vk_tex_from_tic_storage(tic);
        CHECK(texture && texture->w == 32 && texture->h == 32);
        u64 finishes = g_vk_finishes;
        CHECK(vk_surf_upscale(src, texture, decode));
        CHECK(g_vk_finishes == finishes);
        Surf* target = vk_rt_find(dstva);
        CHECK(target && target->w == 32 && target->h == 32 && vk_tex_from_tic(tic) == target);
        u8 pixel[4];
        CHECK(!read_pixel0(target, pixel));
        const int expected[2][4] = {{128, 64, 191, 255}, {55, 13, 133, 255}};
        for (u32 i = 0; i < 4; i++) CHECK(abs((int)pixel[i] - expected[decode][i]) <= 1);
        /* Compute texel coordinates are in the original 32x32 descriptor. Even at half render scale, the last
           texel must exist and contain the output, rather than reading beyond a 16x16 render target. */
        Surf* compute = vk_tex_from_tic_guest(tic, 0);
        CHECK(compute && compute->w == 32 && compute->h == 32 && compute->sw == 32 && compute->sh == 32);
        CHECK(!read_pixel_at(compute, 31, 31, pixel));
        for (u32 i = 0; i < 4; i++) CHECK(abs((int)pixel[i] - expected[decode][i]) <= 1);
    }
    free(ch);
    puts("upscale: storage output stays on GPU, sampled directly at full size, sRGB colors preserved");
    return 0;
}

/* Two overlapping storage-only dispatches on the single graphics/compute queue: the second reads the first's
   pending value and stores it beside it. Neither dispatch needs a CPU landing or a separate queue submit. */
static int check_shared_queue_compute(void) {
    if (g_vk.compute != g_vk.gfx || getenv("SNX_COMPUTE_ARENA")) return 0;
    const u64 va = 0x7d2000000ull, cbuf = va + 0x4000, stored = va + 0x8000;
    const u64 code0[] = {0x001f8000fc0007e0ull, 0x4c98078004470000ull, 0x4c98078004570001ull,
                         storage_mov(2, 0x5eed), 0x001f8000fc0007e0ull,
                         0xeedc200000070002ull, 0xe30000000007000full};
    const u64 code1[] = {0x001f8000fc0007e0ull, 0x4c98078004470000ull, 0x4c98078004570001ull,
                         0xeed4200000070002ull, 0x001f8000fc0007e0ull,
                         0xeedc200000470002ull, 0xe30000000007000full};
    const u32 descriptor[3] = {(u32)stored, (u32)(stored >> 32), 16};
    GpuChannel* channel = calloc(1, sizeof *channel);
    CHECK(channel);
    gmmu_map(va, HEAP_BASE + 0x7a0000, 0x10000);
    CHECK(invalidate_write_code(va, code0, sizeof code0 / sizeof *code0));
    CHECK(invalidate_write_code(va + 0x1000, code1, sizeof code1 / sizeof *code1));
    CHECK(!storage_write_words(cbuf + 0x110, descriptor, 3));
    CHECK(!storage_write_words(stored, (const u32[4]){0, 0, 0, 0}, 4));
    u32 qmd[64] = {0};
    qmd[QMD_GRID_DIM_X] = 1;
    qmd[QMD_GRID_DIM_YZ] = 1 | 1u << 16;
    qmd[QMD_BLOCK_DIM_X] = 1u << 16;
    qmd[QMD_BLOCK_DIM_YZ] = 1 | 1u << 16;
    qmd[QMD_CONST_BUFFER_ENABLE] = 1;
    qmd[QMD_CONST_BUFFER_CONFIG] = (u32)cbuf;
    qmd[QMD_CONST_BUFFER_CONFIG + 1] = (u32)(cbuf >> 32) | 0x200u << 15;
    u64 finishes = g_vk_finishes, dispatches = g_vk_dispatches;
    for (u32 i = 0; i < 2; i++) {
        DispatchState d;
        mx_dispatch_state(qmd, channel->rcomp, va + i * 0x1000, &d);
        vk_dispatch(&d);
    }
    CHECK(g_vk_dispatches == dispatches + 2 && g_vk_finishes == finishes);
    u8 result[8];
    CHECK(!gmem_read(stored, result, sizeof result));
    CHECK(snx_ld_le32(result) == 0x5eed && snx_ld_le32(result + 4) == 0x5eed);
    free(channel);
    puts("single queue: overlapping compute dispatches consume GPU results without per-dispatch CPU waits");
    return 0;
}
