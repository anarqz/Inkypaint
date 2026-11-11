/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"
#include "nx/runtime/platform/log.h"
#include <string.h>

#define QUERY_SLOTS  2048
#define QUERY_OWNERS 128
/* Each counted draw takes a slot of the visibility buffer. A counter's count is the sum of its slots since its
   last reset (its generation). A reset and a report do not wait for the GPU: a report is a release that sums the
   slots when the GPU has written them (mt_query_count). Only a full slot table waits, to fold the counts. */
static id<MTLBuffer> visibility;
static struct {
    u32 owner, generation;
    int used, started, disabled;
    u64 value;
} counters[QUERY_OWNERS];
static u8 owners[QUERY_SLOTS];
static u32 generations[QUERY_SLOTS];
static u32 slots;
static int counter(u32 owner, int make) {
    int free_slot = -1;
    for (u32 i = 0; i < QUERY_OWNERS; i++) {
        if (counters[i].used && counters[i].owner == owner) return (int)i;
        if (!counters[i].used && free_slot < 0) free_slot = (int)i;
    }
    if (!make) return -1;
    if (free_slot < 0) fatal("Metal visibility counter owner table is full");
    counters[free_slot].used = 1;
    counters[free_slot].owner = owner;
    return free_slot;
}
/* Any thread, once the GPU has run the draws of the slots below end. The GPU thread changes those slots only in
   collect, after every queued report has taken its count. */
u64 mt_query_count(u32 index, u32 generation, u32 end, u64 base) {
    const u64* values = visibility ? visibility.contents : NULL;
    u64 count = base;
    for (u32 i = 0; values && i < end; i++)
        if (owners[i] == index && generations[i] == generation) count += values[i];
    return count;
}
static void collect(void) {
    if (!slots) return;
    MT_TRACE("query collect, %u slots\n", slots);
    mt_release_drain();
    const u64* values = visibility.contents;
    for (u32 i = 0; i < slots; i++)
        if (generations[i] == counters[owners[i]].generation) counters[owners[i]].value += values[i];
    memset(visibility.contents, 0, slots * 8);
    slots = 0;
}
id<MTLBuffer> mt_query_buffer(void) {
    if (slots == QUERY_SLOTS) collect();
    int active = 0;
    for (u32 i = 0; i < QUERY_OWNERS; i++) active |= counters[i].used && counters[i].started && !counters[i].disabled;
    if (!active) return nil;
    if (!visibility) {
        visibility = [g_mtl.device newBufferWithLength:QUERY_SLOTS * 8 options:MTLResourceStorageModeShared];
        if (!visibility) fatal("Metal visibility buffer allocation failed");
        memset(visibility.contents, 0, QUERY_SLOTS * 8);
        visibility.label = @"Inkypaint visibility readback";
    }
    return visibility;
}
void mt_query_draw(u32 owner, id<MTLRenderCommandEncoder> e) {
    int i = owner == MT_NO_OWNER ? -1 : counter(owner, 0);
    if (i < 0 || !counters[i].started || counters[i].disabled) {
        /* The pass goes on from a draw that counted. */
        if (g_mtl.pass_counting) [e setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        g_mtl.pass_counting = 0;
        return;
    }
    if (slots == QUERY_SLOTS) fatal("Metal visibility slot reservation was lost");
    owners[slots] = (u8)i;
    generations[slots] = counters[i].generation;
    [e setVisibilityResultMode:MTLVisibilityResultModeCounting offset:slots * 8];
    g_mtl.pass_counting = 1;
    slots++;
}
void mt_query_reset(u32 owner) {
    int i = counter(owner, 1);
    counters[i].value = 0;
    counters[i].generation++;
    counters[i].started = 1;
}
void mt_query_enable(u32 owner, int on) {
    int i = counter(owner, 1);
    counters[i].disabled = !on;
}
int mt_query_report(u32 owner, u64 address, u32 len, u64 ticks) {
    int i = counter(owner, 0);
    if (i < 0 || !counters[i].started || (len != 4 && len != 16)) return 0;
    mt_release_samples(address, len, ticks, (u32)i, counters[i].generation, slots, counters[i].value);
    return 1;
}
void mt_query_forget(void) {
    slots = 0;
    memset(counters, 0, sizeof counters);
    if (visibility) memset(visibility.contents, 0, QUERY_SLOTS * 8);
}
