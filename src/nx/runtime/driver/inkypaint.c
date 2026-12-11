/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
#include "nx/runtime/driver/inkypaint.h"

#include <stdio.h>
#include <stdlib.h>

int inkypaint_any_title(void) {
    const char* any = getenv("INKYPAINT_ANY_TITLE");
    return any && *any && *any != '0';
}

int inkypaint_supported_title(SnxU64 title) {
    return title == INKYPAINT_TITLE_ID || title == INKYPAINT_RAIDERS_TITLE_ID;
}

/* skip_render_map.ini, read once: the title and the vertex programs whose draws it leaves out */
#define SKIP_MAX 16
static struct {
    int read;
    unsigned n;
    struct {
        SnxU64 title, program;
    } at[SKIP_MAX];
} g_skip;

static void skip_map_read(const char* path) {
    FILE* f = fopen(path, "r");
    char line[512];
    if (!f) return;
    while (g_skip.n < SKIP_MAX && fgets(line, sizeof line, f)) {
        char* p = line;
        char* start;
        SnxU64 title;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '\n' || *p == '\r' || *p == ';' || *p == '#') continue; /* a blank line or a comment */
        start = p;
        title = strtoull(p, &p, 16);
        if (p == start) continue;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '=') continue;
        for (p++; *p;) {
            SnxU64 program = strtoull(p, &p, 16);
            while (*p == ' ' || *p == '\t') p++;
            if (program && g_skip.n < SKIP_MAX) {
                g_skip.at[g_skip.n].title = title;
                g_skip.at[g_skip.n].program = program;
                g_skip.n++;
            }
            if (*p != ',') break;
            p++;
        }
    }
    fclose(f);
}

int inkypaint_skip_draw(SnxU64 title, SnxU64 program) {
    unsigned i;
    if (!g_skip.read) {
        g_skip.read = 1;
        skip_map_read("skip_render_map.ini"); /* the build writes it beside the game: src/nx/runtime's */
    }
    for (i = 0; i < g_skip.n; i++)
        if (g_skip.at[i].title == title && g_skip.at[i].program == program) return 1;
    return 0;
}

int inkypaint_check_dump(const SnxDump* dump) {
    char title[17];
    if (inkypaint_any_title()) return 0;
    if (dump->program.found && dump->program.title_id == INKYPAINT_RAIDERS_TITLE_ID) return 0;
    if (!dump->program.found || dump->program.title_id != INKYPAINT_TITLE_ID) {
        snx_title_text(dump->program.found ? dump->program.title_id : 0, title);
        return snx_error("inkypaint supports Splatoon 3 (0100C2500FC20000) and Splatoon Raiders (0400380020056000), but this dump is %s. For Splatoon 3 give the base "
                         "game's NSP or XCI, with the %s update as --update",
                         dump->program.found ? title : "not a game", INKYPAINT_UPDATE_NAME);
    }
    if (!dump->patch.found)
        return snx_error("Splatoon 3 needs its %s update: give its NSP with --update", INKYPAINT_UPDATE_NAME);
    /* another update still extracts: the runtime's hooks check their code and stand down where it moved, and the
       runtime says the same at start (inkypaint_version_check) */
    if (dump->version == SNX_NO_VERSION)
        snx_error("warning: the update's version cannot be read. LinkSol is for Splatoon 3 %s (v%llu) only, and another "
                  "version might not work as expected",
                  INKYPAINT_UPDATE_NAME, INKYPAINT_UPDATE_VERSION);
    else if (dump->version != INKYPAINT_UPDATE_VERSION)
        snx_error("warning: this is Splatoon 3's update v%llu. LinkSol is for %s (v%llu) only, and this version might "
                  "not work as expected",
                  (unsigned long long)dump->version, INKYPAINT_UPDATE_NAME, INKYPAINT_UPDATE_VERSION);
    return 0;
}
