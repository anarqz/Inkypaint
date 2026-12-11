/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* A refused tensor-core upscaler's stand-in (vk_compute's cs_upscale_stand_in): its input frame scaled into its output
   image, bilinear, on the GPU (upscale.comp), and decoded from sRGB to linear when the program itself ends with that
   decode, as LinkSol Eglantine's KeplerCompute::UpscaleInsteadOfNativeProgram copies it (Copyright 2026 Eden Emulator
   Project, GPL-3.0-or-later). It is not the game's upscaler: it reconstructs and sharpens nothing */
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/upscale_spv.h"
#include "nx/runtime/platform/log.h"
#include <stdlib.h>

static struct {
    VkDescriptorSetLayout ds;
    VkPipelineLayout layout;
    VkPipeline pipe;
    VkSampler smp;
    int failed;
} g_up;

static int up_init(void) {
    if (g_up.pipe) return 1;
    if (g_up.failed) return 0;
    g_up.failed = 1; /* until everything below is made */
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo di = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = b};
    if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &di, NULL, &g_up.ds))) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 3 * sizeof(u32)};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &g_up.ds,
                                     .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &push};
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_up.layout))) return 0;
    VkShaderModuleCreateInfo mi = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = upscale_spv_size, .pCode = upscale_spv};
    VkShaderModule m;
    if (!VK_OK(vkCreateShaderModule(g_vk.dev, &mi, NULL, &m))) return 0;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                .module = m,
                                                .pName = "main"},
                                      .layout = g_up.layout};
    int ok = VK_OK(vkCreateComputePipelines(g_vk.dev, vk_pipeline_cache(), 1, &ci, NULL, &g_up.pipe));
    vkDestroyShaderModule(g_vk.dev, m, NULL);
    if (!ok) {
        g_up.pipe = VK_NULL_HANDLE;
        return 0;
    }
    /* linear, clamped to the edge, one level: a TSC's words (texture/descriptor.h) */
    static const u32 tsc[8] = {2u | 2u << 3 | 2u << 6, 2u | 2u << 4 | 1u << 6, 0, 0, 0, 0, 0, 0};
    g_up.smp = vk_sampler(tsc, 0, 0);
    if (!g_up.smp) return 0;
    g_up.failed = 0;
    return 1;
}

/* A full-frame storage output is also sampled and presented as an image. Give it the render-target cache's
   identity so those consumers can use its pixels directly. Publishing it to guest memory on a host without
   ownership traps otherwise reads the entire 4K frame back to the CPU, then uploads it again every frame.
   Restrict this to layouts the render-target cache represents exactly; other layouts keep the existing path. */
static Surf* upscale_target(Surf* t) {
    if (getenv("SNX_UPSCALE_READBACK")) return NULL;
    if (t->is_rt) return t;
    if (t->type != VK_IMAGE_VIEW_TYPE_2D || t->layers != 1 || t->levels != 1 ||
        t->f.conv || t->f.bw != 1 || t->f.bh != 1 || t->tile_w || t->bd || (t->gva >> 63)) return NULL;
    u32 key = vk_rt_format_key(t->f.vk);
    if (!key) return NULL;
    Surf* rt = vk_rt_array(t->gva, t->w, t->h, key, t->bl ? t->bh << 4 : 0x1000, t->pitch,
                           1, t->layer_size, 0, DS_MSAA_1X1);
    return rt && rt->f.vk == t->f.vk && rt->storage_capable ? rt : NULL;
}

int vk_surf_upscale(Surf* src, Surf* dst, int decode) {
    if (!src || !dst || src == dst || src->f.depth || dst->f.depth || src->f.is_int || dst->f.is_int || src->msaa ||
        dst->msaa || src->layout == VK_IMAGE_LAYOUT_UNDEFINED || !dst->storage_capable ||
        !g_vk.feat.shaderStorageImageWriteWithoutFormat || !up_init())
        return 0;
    Surf* target = upscale_target(dst);
    if (target == src) target = NULL;
    if (target) dst = target;
    static const VkComponentMapping identity = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                                VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    VkImageView in = vk_tex_view(src, VK_IMAGE_VIEW_TYPE_2D, 0, &identity, 0);
    VkImageView out = vk_tex_storage_view(dst, VK_IMAGE_VIEW_TYPE_2D);
    VkDescriptorSet set = in && out ? vk_desc_alloc(g_up.ds) : VK_NULL_HANDLE;
    if (!set) return 0;
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    vk_surf_use(cb, dst, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    VkDescriptorImageInfo ii[2] = {{g_up.smp, in, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {VK_NULL_HANDLE, out, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet w[2] = {{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                  .dstSet = set,
                                  .dstBinding = 0,
                                  .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                  .pImageInfo = &ii[0]},
                                 {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                  .dstSet = set,
                                  .dstBinding = 1,
                                  .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                  .pImageInfo = &ii[1]}};
    vkUpdateDescriptorSets(g_vk.dev, 2, w, 0, NULL);
    u32 push[3] = {dst->sw, dst->sh, decode ? 1u : 0u};
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_up.pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_up.layout, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, g_up.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    rec_CmdDispatch(cb, (dst->sw + 7) / 8, (dst->sh + 7) / 8, 1);
    vk_surf_wrote(dst);
    if (target) {
        vk_rt_drawn(dst); /* texture views, copies and presentation find the GPU's newest pixels */
        LOG_LIMIT(1, "vulkan: upscale output kept on the GPU at %ux%u, without full-frame CPU readback\n", dst->sw, dst->sh);
    } else if (!vk_surf_publish(dst)) {
        LOG_LIMIT(1, "vulkan: the upscale stand-in's output isn't kept on the GPU: it is written back\n");
        vk_surf_flush(dst, NULL);
    }
    vk_surf_touch(dst);
    return 1;
}
