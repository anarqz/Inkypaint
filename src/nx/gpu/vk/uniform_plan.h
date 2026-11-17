/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_UNIFORM_PLAN_H
#define SNX_UNIFORM_PLAN_H
#include "common/utilities/common.h"
#define VK_UNIFORM_SPANS 256
#define VK_UNIFORM_BYTES (256u << 10)
typedef struct { u64 address, size, offset; } VkUniformSpan;
typedef struct { VkUniformSpan span[VK_UNIFORM_SPANS]; u32 count; u64 bytes; } VkUniformPlan;
/* Insert in address order and merge overlapping/adjacent requests. No gap is
   read speculatively. Bind offsets retain the device's required alignment. */
static inline int vk_uniform_plan_add(VkUniformPlan* p, u64 address, u64 size, u64 align) {
    if (!address || !size || !align || align > VK_UNIFORM_BYTES || address % align ||
        address > ~(u64)0 - size || size > VK_UNIFORM_BYTES) return 0;
    u64 end = address + size;
    u32 lo = 0, hi;
    while (lo < p->count && p->span[lo].address + p->span[lo].size < address) lo++;
    hi = lo;
    while (hi < p->count && p->span[hi].address <= end) {
        if (p->span[hi].address < address) address = p->span[hi].address;
        u64 tail = p->span[hi].address + p->span[hi].size;
        if (tail > end) end = tail;
        hi++;
    }
    u64 bytes = p->bytes;
    for (u32 i = lo; i < hi; i++) bytes -= (p->span[i].size + align - 1) / align * align;
    bytes += (end - address + align - 1) / align * align;
    if (bytes > VK_UNIFORM_BYTES || (lo == hi && p->count == VK_UNIFORM_SPANS)) return 0;
    if (hi == lo) {
        for (u32 i = p->count; i > lo; i--) p->span[i] = p->span[i - 1];
        p->count++;
    } else {
        for (u32 i = hi; i < p->count; i++) p->span[lo + 1 + i - hi] = p->span[i];
        p->count -= hi - lo - 1;
    }
    p->span[lo] = (VkUniformSpan){address, end - address, 0}; p->bytes = bytes;
    return 1;
}
#endif
