/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_CODEGEN_REV_H
#define SNX_CODEGEN_REV_H

#include <limits.h>
#include <string.h>

#define CODEGEN_REV 1
#define SNX_CODEGEN_FIELD "codegen "

/* A missing field in a legacy stamp means revision zero. */
static inline unsigned snx_codegen_revision(const char* stamp) {
    const char* line = stamp;
    while ((line = strchr(line, '\n')) != NULL) {
        ++line;
        if (strncmp(line, SNX_CODEGEN_FIELD, sizeof(SNX_CODEGEN_FIELD) - 1)) continue;
        const char* p = line + sizeof(SNX_CODEGEN_FIELD) - 1;
        unsigned revision = 0;
        for (; *p >= '0' && *p <= '9'; ++p) {
            unsigned digit = (unsigned)(*p - '0');
            if (revision > (UINT_MAX - digit) / 10) return 0;
            revision = revision * 10 + digit;
        }
        return !*p || *p == '\n' || (*p == '\r' && p[1] == '\n') ? revision : 0;
    }
    return 0;
}

/* Latest applicable reason first. The table's newest revision must equal CODEGEN_REV. */
static inline const char* snx_codegen_recompile_reason(unsigned revision, int windows) {
    static const struct { unsigned revision; int windows_only; const char* reason; } changes[] = {
        {1, 1, "Windows game code needs stack probes to prevent crashes in functions with large stack frames."},
    };
    for (size_t i = 0; i < sizeof changes / sizeof changes[0]; ++i)
        if (revision < changes[i].revision && (!changes[i].windows_only || windows)) return changes[i].reason;
    return NULL;
}
#endif
