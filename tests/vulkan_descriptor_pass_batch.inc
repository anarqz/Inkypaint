/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Real recorder and descriptor pools. Every bind must resolve a set that was
   already updated, with its own offset, even across batch/hold boundaries. */
static struct {
    PFN_vkUpdateDescriptorSets update;
    PFN_vkCmdBindDescriptorSets bind;
    VkDescriptorSet set[256];
    u64 offset[256], expected[256];
    u32 count, updates, max_writes, binds, errors, wanted;
} pass_sets;
static VKAPI_ATTR void VKAPI_CALL pass_sets_update(VkDevice device, u32 n, const VkWriteDescriptorSet* writes,
                                                  u32 copies, const VkCopyDescriptorSet* copy) {
    pass_sets.updates++;
    if (n > pass_sets.max_writes) pass_sets.max_writes = n;
    for (u32 i = 0; i < n; i++) {
        if (writes[i].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            writes[i].descriptorCount != 1 || !writes[i].pBufferInfo) {
            pass_sets.errors++;
            continue;
        }
        if (writes[i].dstBinding != SNX_VKB_CB) continue;
        if (pass_sets.count == 256) { pass_sets.errors++; continue; }
        u32 at = pass_sets.count++;
        pass_sets.set[at] = writes[i].dstSet;
        pass_sets.offset[at] = writes[i].pBufferInfo->offset;
    }
    pass_sets.update(device, n, writes, copies, copy);
}
static VKAPI_ATTR void VKAPI_CALL pass_sets_bind(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipelineLayout layout,
                                                u32 first, u32 n, const VkDescriptorSet* sets, u32 ndyn,
                                                const u32* dynamic) {
    for (u32 i = 0; i < n; i++) {
        u32 at = 0;
        while (at < pass_sets.count && pass_sets.set[at] != sets[i]) at++;
        if (at == pass_sets.count || pass_sets.binds >= pass_sets.wanted ||
            pass_sets.offset[at] != pass_sets.expected[pass_sets.binds]) pass_sets.errors++;
        pass_sets.binds++;
    }
    pass_sets.bind(cb, point, layout, first, n, sets, ndyn, dynamic);
}
static int pass_sets_one(VkCommandBuffer cb, VkBuffer buffer, u64 offset) {
    VkDescriptorBufferInfo info = {buffer, offset, 16};
    VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = SNX_VKB_CB,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &info};
    VkDescriptorSet set = vk_rec_new_set(g_vk_dslayout[0][0], 1, &write);
    CHECK(set);
    vk_descriptors_bind(cb, vk_playout(0), 0, 1, &set);
    return 0;
}
static int check_descriptor_pass_batch(void) {
    const char* option = getenv("SNX_PASS_SET_BATCH");
    int batched = option && strcmp(option, "0");
    CHECK(vk_rec_threaded() && !g_vk.has_descriptor_buffers && !g_vk.has_descriptor_heaps);
    vk_lock();
    vk_finish();
    vk_rec_sync();
    VkBuffer buffer;
    u64 base, align = vk_stage_align();
    CHECK(vk_stage_upload(96 * align, align, &buffer, &base));
    VkCommandBuffer cb = vk_cmd();
    memset(&pass_sets, 0, sizeof pass_sets);
    pass_sets.update = vkUpdateDescriptorSets;
    pass_sets.bind = vkCmdBindDescriptorSets;
    vkUpdateDescriptorSets = pass_sets_update;
    vkCmdBindDescriptorSets = pass_sets_bind;
    /* Three capacity-sized batches, with no need to submit later than before. */
    for (u32 i = 0; i < 48; i++) pass_sets.expected[pass_sets.wanted++] = base + i * align;
    vk_rec_pass_open();
    for (u32 i = 0; i < 48; i++) CHECK(!pass_sets_one(cb, buffer, base + i * align));
    vk_rec_pass_close();
    vk_rec_sync();
    CHECK(pass_sets.binds == 48 && !pass_sets.errors);
    if (batched) CHECK(pass_sets.updates == 3 && pass_sets.max_writes == 16);
    else CHECK(pass_sets.updates == 48 && pass_sets.max_writes == 1);
    /* A hoisted bind executes ahead of the held bind. Both sets must already
       exist, while preserving each bind's distinct contents. */
    pass_sets.expected[pass_sets.wanted++] = base + 49 * align;
    pass_sets.expected[pass_sets.wanted++] = base + 48 * align;
    vk_rec_pass_open();
    CHECK(!pass_sets_one(cb, buffer, base + 48 * align));
    CHECK(vk_rec_hoist(1));
    CHECK(!pass_sets_one(cb, buffer, base + 49 * align));
    vk_rec_hoist(0);
    vk_rec_pass_close();
    vk_rec_sync();
    /* A drain may initialize fresh sets without releasing their held binds. */
    pass_sets.expected[pass_sets.wanted++] = base + 50 * align;
    vk_rec_pass_open();
    CHECK(!pass_sets_one(cb, buffer, base + 50 * align));
    vk_rec_sync();
    CHECK(pass_sets.binds == 50);
    vk_rec_pass_close();
    vk_rec_sync();
    /* Exceed the hold size: the descriptor batch must precede the block even
       when rec_push, rather than pass_close, releases it. */
    pass_sets.expected[pass_sets.wanted++] = base + 51 * align;
    vk_rec_pass_open();
    CHECK(!pass_sets_one(cb, buffer, base + 51 * align));
    VkRect2D rect = {{0, 0}, {1, 1}};
    for (u32 i = 0; i < 40000; i++) rec_CmdSetScissor(cb, 0, 1, &rect);
    vk_rec_pass_close();
    vk_rec_sync();
    /* Eighteen writes per set hit the 256-write limit before the 16-set limit:
       fourteen sets (252 writes), then the final set. */
    u32 previous_updates = pass_sets.updates;
    for (u32 i = 52; i < 67; i++) pass_sets.expected[pass_sets.wanted++] = base + i * align;
    vk_rec_pass_open();
    for (u32 i = 52; i < 67; i++) {
        VkDescriptorBufferInfo info = {buffer, base + i * align, 16};
        VkWriteDescriptorSet writes[18];
        for (u32 slot = 0; slot < 18; slot++)
            writes[slot] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstBinding = SNX_VKB_CB + slot, .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &info};
        VkDescriptorSet set = vk_rec_new_set(g_vk_dslayout[0][0], 18, writes);
        CHECK(set);
        vk_descriptors_bind(cb, vk_playout(0), 0, 1, &set);
    }
    vk_rec_pass_close();
    vk_finish();
    vk_rec_sync();
    vkUpdateDescriptorSets = pass_sets.update;
    vkCmdBindDescriptorSets = pass_sets.bind;
    CHECK(pass_sets.binds == pass_sets.wanted && !pass_sets.errors);
    if (batched) CHECK(pass_sets.updates - previous_updates == 2 && pass_sets.max_writes == 252);
    else CHECK(pass_sets.updates - previous_updates == 15 && pass_sets.max_writes == 18);
    vk_unlock();
    printf("PASS descriptor pass batching: %u sets, %u update calls, max %u writes; all updates precede binds\n",
           pass_sets.count, pass_sets.updates, pass_sets.max_writes);
    return 0;
}
