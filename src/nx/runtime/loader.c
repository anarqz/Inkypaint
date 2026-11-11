/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The runtime's loader: maps each module the game module was recompiled from (g_mod's list) at its base, from the
   game's data folder, after checking the file is that module, then gives its pages the permissions the console
   would. Written from Switchbrew's NSO and NRO pages and what the recompiler (nx/loader/loader.c) records */
#include "nx/runtime/loader.h"
#include "nx/runtime/main.h"
#include "nx/runtime/driver/inkypaint.h"
#include "nx/hle/filesystem/fs.h"
#include "common/utilities/patches.h"
#include "common/utilities/zbic.h"
#include "nx/memory/mem.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include "common/utilities/endian.h"
#include <lz4.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u64 g_code_lo, g_code_hi;

#define PAGE 0x1000ull

static u64 page_up(u64 v) { return (v + PAGE - 1) & ~(PAGE - 1); }
static u64 page_down(u64 v) { return v & ~(PAGE - 1); }
static int inside(u64 offset, u64 length, u64 total) { return offset <= total && length <= total - offset; }

/* The module's file: exefs/<file> first, then <file> at the data folder's root. An NRO is <name>.nro, so a stale
   NSO named main can't stand in for main.nro */
static int open_module(const SnxModInfo* mi, PFileMap* map) {
    char file[300], path[320];
    snprintf(file, sizeof file, "%s%s", mi->name, mi->is_nro ? ".nro" : "");
    snprintf(path, sizeof path, "exefs/%s", file);
    if (!fs_map_file(path, map)) return 0;
    if (!fs_map_file(file, map)) return 0;
    WARN("The game's module %s is missing from %sexefs/\n", file, g_datadir);
    return -1;
}

/* An NRO: the image is the file's start, its segments one after another (as the recompiler requires), assets after
   it never mapped. -1 for a file that isn't a usable NRO, -2 for one that isn't the NRO recompiled */
static int check_nro(const SnxModInfo* mi, const PFileMap* map) {
    const u8* f = map->data;
    u32 image, text_off, text_size, ro_off, ro_size, data_off, data_size, bss;
    if (map->size < 0x80 || memcmp(f + 0x10, "NRO0", 4) || (snx_ld_le32(f + 0x1c) & 2)) goto invalid;
    image = snx_ld_le32(f + 0x18);
    text_off = snx_ld_le32(f + 0x20);
    text_size = snx_ld_le32(f + 0x24);
    ro_off = snx_ld_le32(f + 0x28);
    ro_size = snx_ld_le32(f + 0x2c);
    data_off = snx_ld_le32(f + 0x30);
    data_size = snx_ld_le32(f + 0x34);
    bss = snx_ld_le32(f + 0x38);
    if (image < 0x80 || image > map->size || image > mi->size || (u64)bss > mi->size - image) goto invalid;
    if (text_off || text_size < 0x80 || ro_off != text_size || (u64)ro_off + ro_size != data_off ||
        (u64)data_off + data_size != image)
        goto invalid;
    if (memcmp(f + 0x40, mi->build_id, 32) || text_off != mi->text_off || text_size != mi->text_size ||
        ro_off != mi->ro_off || ro_size != mi->ro_size || data_off != mi->data_off || data_size != mi->data_size ||
        bss != mi->bss_size) {
        WARN("%s.nro is not the NRO that was recompiled: recompile the game\n", mi->name);
        return -2;
    }
    return 0;
invalid:
    WARN("%s.nro: invalid or unsupported NRO layout\n", mi->name);
    return -1;
}

/* An NSO: every segment's stored bytes inside the file and its memory inside the mapping. -2 for another build */
static int check_nso(const SnxModInfo* mi, const PFileMap* map) {
    const u8* f = map->data;
    u32 flags, i;
    if (map->size < 0x100 || memcmp(f, "NSO0", 4)) {
        WARN("%s is not an NSO\n", mi->name);
        return -1;
    }
    flags = snx_ld_le32(f + 0x0c);
    for (i = 0; i < 3; i++) {
        u32 file_off = snx_ld_le32(f + 0x10 + i * 0x10), mem_off = snx_ld_le32(f + 0x14 + i * 0x10),
            size = snx_ld_le32(f + 0x18 + i * 0x10);
        u32 stored = flags & (1u << i) ? snx_ld_le32(f + 0x60 + i * 4) : size;
        if (!inside(file_off, stored, map->size) || !inside(mem_off, size, mi->size)) {
            WARN("%s: segment %u lies outside the file or the module\n", mi->name, (unsigned)i);
            return -1;
        }
    }
    if (memcmp(f + 0x40, mi->build_id, 32) || snx_ld_le32(f + 0x14) != mi->text_off ||
        snx_ld_le32(f + 0x18) != mi->text_size || snx_ld_le32(f + 0x24) != mi->ro_off ||
        snx_ld_le32(f + 0x28) != mi->ro_size || snx_ld_le32(f + 0x34) != mi->data_off ||
        snx_ld_le32(f + 0x38) != mi->data_size) {
        WARN("%s is not the NSO that was recompiled: recompile the game\n", mi->name);
        return -2;
    }
    return 0;
}

/* The NSO's segments, decompressed where they go. The mapping is already zeroed */
static int copy_nso(const SnxModInfo* mi, const PFileMap* map) {
    const u8* f = map->data;
    u32 flags = snx_ld_le32(f + 0x0c), i;
    for (i = 0; i < 3; i++) {
        u32 file_off = snx_ld_le32(f + 0x10 + i * 0x10), mem_off = snx_ld_le32(f + 0x14 + i * 0x10),
            size = snx_ld_le32(f + 0x18 + i * 0x10);
        u8* out = GP(mi->base + mem_off);
        if (!(flags & (1u << i))) {
            memcpy(out, f + file_off, size);
            continue;
        }
        if (!size) continue;
        u32 stored = snx_ld_le32(f + 0x60 + i * 4);
        if (snx_zbic_is(f + file_off, stored)) {
            if (snx_zbic_decompress(out, size, f + file_off, stored) != (long)size) {
                WARN("ZBIC failed in %s\n", mi->name);
                return -1;
            }
            continue;
        }
        if (stored > LZ4_MAX_INPUT_SIZE || size > LZ4_MAX_INPUT_SIZE ||
            LZ4_decompress_safe((const char*)f + file_off, (char*)out, (int)stored, (int)size) != (int)size) {
            WARN("LZ4 failed in %s\n", mi->name);
            return -1;
        }
    }
    return 0;
}

/* The mods' patches the program was recompiled with (fs_patches) written over the NSO's segments as copied, as the
   recompiler wrote them over the code it made: 0, else -1, said */
static int patch_nso(const SnxModInfo* mi) {
    u32 end = mi->text_off + mi->text_size;
    char error[1024], *const *patches;
    size_t count = fs_patches(&patches), i;
    unsigned char* applied = (unsigned char*)snx_alloc(count + 1);
    int rc = 0;
    if (mi->ro_off + mi->ro_size > end) end = mi->ro_off + mi->ro_size;
    if (mi->data_off + mi->data_size > end) end = mi->data_off + mi->data_size;
    if (snx_patch_module(GP(mi->base), end, mi->build_id, patches, count, applied, error, sizeof error)) {
        WARN("%s: %s\n", mi->name, error);
        rc = -1;
    }
    for (i = 0; !rc && i < count; i++)
        if (applied[i]) LOG("%s patched by the mod's %s\n", mi->name, patches[i]);
    free(applied);
    return rc;
}

/* Text executable, rodata read-only, data and BSS writable to the end of the mapping. A byte-packed NRO can share a
   page between segments: the page takes the earlier segment's permission for text, the later one's for data */
static int protect(const SnxModInfo* mi) {
    u64 text_end = page_up((u64)mi->text_off + mi->text_size);
    u64 data_start = page_down(mi->data_off);
    if (data_start < text_end) data_start = text_end;
    if (text_end > page_down(mi->text_off) &&
        mem_set_state(mi->base + page_down(mi->text_off), text_end - page_down(mi->text_off), MS_CODE, PERM_RX))
        return -1;
    if (data_start > text_end && mem_set_state(mi->base + text_end, data_start - text_end, MS_CODE, PERM_R))
        return -1;
    if (mi->size > data_start && mem_set_state(mi->base + data_start, mi->size - data_start, MS_CODEDATA, PERM_RW))
        return -1;
    return 0;
}

/* Apply the selected patch to the freshly loaded image and invalidate only changed instructions. */
static int patch_at_launch(const SnxModInfo* mi, const char* path, void (*changed)(u64, u64)) {
    char error[1024];
    u8* image = GP(mi->base);
    u8* text = image + mi->text_off;
    u32 end = mi->text_off + mi->text_size;
    if (mi->ro_off + mi->ro_size > end) end = mi->ro_off + mi->ro_size;
    if (mi->data_off + mi->data_size > end) end = mi->data_off + mi->data_size;
    int matches = snx_patch_for(path, mi->build_id, error, sizeof error);
    if (matches != 1) {
        WARN("launch patch: %s\n", matches < 0 ? error : "The patch build ID does not match the main executable.");
        return -1;
    }
    u8* before = malloc(mi->text_size);
    if (!before) return -1;
    memcpy(before, text, mi->text_size);
    int rc = snx_patch_apply(path, image, end, error, sizeof error);
    if (rc) WARN("launch patch: %s\n", error);
    else {
        u64 at = 0;
        while (at + 4 <= mi->text_size) {
            if (!memcmp(before + at, text + at, 4)) {
                at += 4;
                continue;
            }
            u64 start = at;
            do at += 4;
            while (at + 4 <= mi->text_size && memcmp(before + at, text + at, 4));
            changed(mi->base + mi->text_off + start, at - start);
        }
        LOG("launch patch: applied %s\n", path);
    }
    free(before);
    return rc;
}

static int load_module(const SnxModInfo* mi, const char* patch, void (*changed)(u64, u64)) {
    PFileMap map;
    int rc;
    memset(&map, 0, sizeof map);
    if (open_module(mi, &map)) return -1;
    if (mem_map(mi->base, mi->size, MS_CODE, PERM_RW)) {
        WARN("Cannot map %s at 0x%llx (0x%llx bytes)\n", mi->name, (unsigned long long)mi->base,
             (unsigned long long)mi->size);
        plat_file_unmap(&map);
        return -1;
    }
    /* everything is checked before guest memory is written */
    rc = mi->is_nro ? check_nro(mi, &map) : check_nso(mi, &map);
    if (!rc) {
        memset(GP(mi->base), 0, (size_t)mi->size);
        if (mi->is_nro)
            memcpy(GP(mi->base), map.data, snx_ld_le32(map.data + 0x18));
        else if (!(rc = copy_nso(mi, &map)))
            rc = patch_nso(mi);
        if (!rc && patch) rc = patch_at_launch(mi, patch, changed);
    }
    plat_file_unmap(&map);
    if (rc) return rc;
    if (protect(mi)) {
        WARN("Cannot set the permissions of %s\n", mi->name);
        return -1;
    }
    /* the whole mapping counts as the process's code memory (the guard pages between modules don't) */
    g_code_memory += mi->size;
    LOG("Loaded %s at 0x%llx\n", mi->name, (unsigned long long)mi->base);
    return 0;
}

/* Flexlion redirects Shoal's rule pointer into its replacement SDK at startup.
   Carry the selected rule into that table before the SDK installs the pointer. */
static void patch_flexlion_tricolor(const SnxModInfo* main, const SnxModInfo* sdk) {
    static const u8 main_id[32] = {0x28,0xc4,0x28,0x7a,0xee,0x36,0xf7,0x49,0x9d,0xa6,
                                  0x0f,0x3e,0x68,0xb5,0x4c,0x70,0xda,0x38,0x2d,0x75};
    static const u8 sdk_id[32] = {0x06,0x15,0x7c,0x61,0x37,0x9b,0x7a,0x27,0x84,0x0b,
                                 0x1f,0xa3,0x9c,0x98,0x55,0x74,0x15,0xa1,0x50,0x98};
    const u32 main_rule = 0x6003510, sdk_table = 0x427430;
    if (g_mod->title_id != INKYPAINT_TITLE_ID || !main || !sdk ||
        memcmp(main->build_id, main_id, sizeof main_id) || memcmp(sdk->build_id, sdk_id, sizeof sdk_id) ||
        main_rule < main->data_off || !inside(main_rule - main->data_off, 4, main->data_size) ||
        sdk_table < sdk->data_off || !inside(sdk_table - sdk->data_off, 24, sdk->data_size) ||
        snx_ld_le32(GP(main->base + main_rule)) != 5)
        return;
    u8* rules = GP(sdk->base + sdk_table);
    for (u32 i = 0; i < 6; ++i)
        if (snx_ld_le32(rules + 4 * i) != i) return;
    rules[16] = 5;
    LOG("launch patch: applied Tricolor to the Flexlion Shoal rule table\n");
}

int loader_load_patched(const char* path, void (*changed)(u64, u64)) {
    int applied = 0;
    const SnxModInfo *main = NULL, *sdk = NULL;
    for (u32 i = 0; i < g_mod->nmods; i++) {
        const SnxModInfo* mi = &g_mod->mods[i];
        const char* patch = path && !mi->is_nro && !strcmp(mi->name, "main") ? path : NULL;
        if (load_module(mi, patch, changed)) return -1;
        if (patch) {
            applied = 1;
            main = mi;
        }
        if (!mi->is_nro && !strcmp(mi->name, "sdk")) sdk = mi;
    }
    if (applied) patch_flexlion_tricolor(main, sdk);
    return path && !applied ? -1 : 0;
}

int loader_load(void) { return loader_load_patched(NULL, NULL); }
/* "module.segment" in out (size bytes): its length, as snprintf truncated it */
static size_t seg_name(char* out, size_t size, const char* module, const char* segment) {
    int n = snprintf(out, size, "%s.%s", module, segment);
    return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}
void loader_segments(LoaderSegEach each, void* ctx) {
    for (u32 i = 0; g_mod && i < g_mod->nmods; i++) {
        const SnxModInfo* mi = &g_mod->mods[i];
        char name[96];
        size_t n = seg_name(name, sizeof name, mi->name, "ro");
        if (mi->ro_size && inside(mi->ro_off, mi->ro_size, mi->size) &&
            each(ctx, name, n, GP(mi->base + mi->ro_off), mi->base + mi->ro_off, mi->ro_size, 0))
            return;
        n = seg_name(name, sizeof name, mi->name, "data");
        if (mi->data_size && inside(mi->data_off, mi->data_size, mi->size) &&
            each(ctx, name, n, GP(mi->base + mi->data_off), mi->base + mi->data_off, mi->data_size, 1))
            return;
    }
}
