/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The texel readback cache's stamps (memstamp.c): the renderer's side of nvn_copy.c's kept readback bytes */
#ifndef SNX_GPU_VK_MEMSTAMP_H
#define SNX_GPU_VK_MEMSTAMP_H
#include "nx/gpu/renderer.h"

int vk_mem_stamp(int watch, u64 gva, u64 cpu, u64 size, RendererMemStamp* s);
int vk_mem_stamp_same(int watch, u64 gva, u64 cpu, u64 size, const RendererMemStamp* s);

#endif
