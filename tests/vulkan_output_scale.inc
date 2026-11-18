/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Mixed native scene/upscale and half-size composition targets. The same four-by-four guest quad passes sixteen
   samples on each target: four physical samples on composition, sixteen on either native target. Both queued GPU
   reports and CPU reports must retain that count across target changes. */
static int check_output_scale(void) {
    const u64 span = 0x6000000, targets[] = {PB_GVA + 0x100000, PB_GVA + 0x1000000, PB_GVA + 0x4000000};
    const u32 widths[] = {1280, 3840, 1920}, heights[] = {720, 2160, 1080};
    const u32 owner = 0x7f11;
    CHECK(g_vk_output_1080p && g_vk_scale == .5f);
    CHECK(mem_map(PB_CPU, span, MS_NORMAL, PERM_RW) == 0);
    gmmu_map(PB_GVA, PB_CPU, span);
    GpuChannel* ch = pb_channel();
    CHECK(ch);
    CHECK(!pb_colors(PB_GVA + 0x13000, PB_RED, 0, PB_VERTS));
    ch->ds.owner = owner;
    u64 old_window = g_gpu.window_tex[0];
    g_gpu.window_tex[0] = targets[1]; /* output buffers must be scaled too */
    g_renderer->samples_reset(owner);
    for (u32 i = 0; i < 3; i++) {
        rt_clear(ch, targets[i], widths[i], heights[i], 0, 1);
        vk_lock();
        Surf* s = vk_rt_find(targets[i]);
        CHECK(s && s->w == widths[i] && s->h == heights[i]);
        CHECK(s->sw == (i == 1 ? 1920 : widths[i]) && s->sh == (i == 1 ? 1080 : heights[i]));
        pb_stream(ch, PB_GVA + 0x13000, PB_LEN);
        pb_draw(ch, PB_ALL);
        CHECK(g_renderer->samples_report(owner, PB_REPORTS + i * 32, 16, i));
        vk_unlock();
    }
    vk_lock();
    SamplesCount counts[3];
    u32 n = 0;
    u8 reports[96];
    CHECK(vk_release_read_counts(PB_REPORTS, reports, sizeof reports, counts, 3, &n) && n == 3);
    VkBuffer storage, readback;
    u64 off;
    u8* jobs = vk_stage(sizeof reports, vk_stage_align(), &storage, &off);
    CHECK(jobs);
    memcpy(jobs, reports, sizeof reports);
    CHECK(vk_query_counts(storage, off, counts, n));
    u8* result = vk_readback_buffer(sizeof reports, &readback);
    CHECK(result);
    VkBufferCopy copy = {off, 0, sizeof reports};
    rec_CmdCopyBuffer(vk_cmd(), storage, readback, 1, &copy);
    vk_finish();
    vk_readback_ready();
    for (u32 i = 0; i < 3; i++) {
        u64 got = snx_ld_le64(result + i * 32);
        if (g_vk.feat.occlusionQueryPrecise) CHECK(got == 16 * (i + 1));
        else CHECK(got != 0);
    }
    vk_unlock();
    vk_release_drain();
    CHECK(!gmem_read(PB_REPORTS, reports, sizeof reports));
    for (u32 i = 0; i < 3; i++) {
        u64 got = snx_ld_le64(reports + i * 32);
        if (g_vk.feat.occlusionQueryPrecise) CHECK(got == 16 * (i + 1));
        else CHECK(got != 0);
        CHECK(snx_ld_le64(reports + i * 32 + 8) == i);
    }
    g_renderer->samples_enable(owner, 0);
    g_gpu.window_tex[0] = old_window;
    free(ch);
    CHECK(mem_unmap(PB_CPU, span) == 0);
    puts("PASS 1080p output: native 720p scene, native 1080p upscale, half-size 4K window; mixed CPU/GPU sample counts exact=1");
    return 0;
}
