/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_COPY_H
#define SNX_COPY_H

/* A copy of a small size without a call into the C library. The sizes in the recording path are small and known to be
   (a descriptor's image info of 24 bytes, a command record of 8 to 170), but they are run-time values, and a call to
   memcpy in a path that makes a hundred thousand of them a frame costs more than the bytes it moves. Every move below
   has a constant size, so the compiler makes it a load and a store */

#include <stddef.h>
#include <string.h>

/* the longest copy that is made here: past it the library's, which has the vectors for the size */
#define SNX_COPY_SMALL 256

static inline void snx_copy_small(void* dst, const void* src, size_t n) {
    if (n > SNX_COPY_SMALL) {
        memcpy(dst, src, n);
        return;
    }
    unsigned char* d = dst;
    const unsigned char* s = src;
    for (; n >= 16; n -= 16, d += 16, s += 16) memcpy(d, s, 16);
    if (n >= 8) {
        memcpy(d, s, 8);
        d += 8;
        s += 8;
        n -= 8;
    }
    if (n >= 4) {
        memcpy(d, s, 4);
        d += 4;
        s += 4;
        n -= 4;
    }
    if (n >= 2) {
        memcpy(d, s, 2);
        d += 2;
        s += 2;
        n -= 2;
    }
    if (n) *d = *s;
}

#endif
