// DMROMFS1's shared index loader and path lookup for the native host, iOS startup and PC runtime.
#pragma once
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t a, b; uint32_t name; uint16_t nlen; uint8_t type, flags; } img_ent;   // directory: a = first child, b = children; file: a = offset, b = size
#ifdef __cplusplus
static_assert(sizeof(img_ent) == 24, "RomFS image entry layout");
#else
_Static_assert(sizeof(img_ent) == 24, "RomFS image entry layout");
#endif
#define IMG_ENT_DAMAGED 1    // in the image: this file failed the NCA's hash check and was written as read (nx_extract --allow-damaged)
#define IMG_ENT_REPORTED 2   // in memory only: the host has named this damaged file in its log
typedef struct { int fd; uint64_t n, damaged; img_ent *e; const char *names; } romfs_img;

typedef int (*romfs_read_at)(void *context, void *buffer, size_t size, uint64_t offset);

static inline void romfs_image_free_index(romfs_img *m) {
    if (m) { free(m->e); free(m); }
}

// Validate and retain the index using the caller's platform file reader.
static inline romfs_img *romfs_image_load_index(uint64_t file_size, romfs_read_at read_at, void *context) {
    uint8_t h[32]; romfs_img *m = NULL; uint64_t ioff, isz, n, pool, next_child;
    if (!read_at(context, h, sizeof h, 0)) return NULL;
    errno = EINVAL;
    if (memcmp(h, "DMROMFS1", 8) || file_size < sizeof h) goto bad;
    memcpy(&ioff, h + 8, 8); memcpy(&isz, h + 16, 8); memcpy(&n, h + 24, 8);
    if (!n || n > UINT32_MAX || ioff < sizeof h || ioff > file_size || isz != file_size - ioff || isz > SIZE_MAX || n > isz / sizeof(img_ent)) goto bad;
    if (!(m = (romfs_img *)calloc(1, sizeof *m))) goto bad;
    m->fd = -1;
    if (!(m->e = (img_ent *)malloc((size_t)isz)) || !read_at(context, m->e, (size_t)isz, ioff)) goto bad;
    m->n = n; m->names = (const char *)m->e + n * sizeof(img_ent);
    pool = isz - n * sizeof(img_ent); next_child = 1;
    errno = EINVAL;
    if (m->e[0].type || m->e[0].nlen) goto bad;
    for (uint64_t k = 0; k < n; k++) {
        const img_ent *x = &m->e[k];
        if ((uint64_t)x->name + x->nlen > pool || x->type > 1 || x->flags > (x->type ? IMG_ENT_DAMAGED : 0)) goto bad;
        m->damaged += x->flags;
        const char *name = m->names + x->name;
        if (k && (!x->nlen || x->nlen > 0x300 || memchr(name, 0, x->nlen) || memchr(name, '/', x->nlen) || (x->nlen == 1 && name[0] == '.') || (x->nlen == 2 && !memcmp(name, "..", 2)))) goto bad;
        if (x->type) { if (x->a < sizeof h || x->a > ioff || x->b > ioff - x->a) goto bad; }
        else {
            // Breadth-first child runs partition entries 1..n-1; reject cycles, aliases and unreachable entries.
            if (x->a != next_child || x->a <= k || x->a > n || x->b > n - x->a) goto bad;
            next_child += x->b;
        }
    }
    if (next_child != n) goto bad;
    for (uint64_t k = 0; k < n; k++) {
        const img_ent *d = &m->e[k]; if (d->type) continue;
        for (uint64_t j = 1; j < d->b; j++) {
            const img_ent *a = &m->e[d->a + j - 1], *b = a + 1;
            size_t len = a->nlen < b->nlen ? a->nlen : b->nlen;
            int c = memcmp(m->names + a->name, m->names + b->name, len);
            if (c > 0 || (!c && a->nlen >= b->nlen)) goto bad;
        }
    }
    return m;
bad: {
    int e = errno ? errno : EINVAL;
    romfs_image_free_index(m);
    errno = e; return NULL;
    }
}

// The entry a path names in an image: each component is a binary search of its directory's children, which the packer sorted by name (bytes, a shorter prefix first)
static inline int64_t img_find(const romfs_img *m, const char *rest) {
    uint64_t k = 0;
    while (*rest) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
        size_t len = end - rest;
        if (!(len == 1 && rest[0] == '.')) {
            if (m->e[k].type) { errno = ENOTDIR; return -1; }
            uint64_t lo = m->e[k].a, hi = lo + m->e[k].b; int found = 0;
            while (lo < hi) {
                uint64_t mid = lo + (hi - lo) / 2; const img_ent *x = &m->e[mid];
                int c = memcmp(m->names + x->name, rest, x->nlen < len ? x->nlen : len);
                if (!c) c = (x->nlen > len) - (x->nlen < len);
                if (!c) { k = mid; found = 1; break; }
                if (c < 0) lo = mid + 1; else hi = mid;
            }
            if (!found) { errno = ENOENT; return -1; }
        }
        rest = end;
    }
    return (int64_t)k;
}

#ifndef DM_ROMFS_INDEX_ONLY
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static void romfs_image_close(romfs_img *m) {
    if (m) { close(m->fd); romfs_image_free_index(m); }
}
static int romfs_image_read(int fd, void *buf, size_t size, off_t off) {
    size_t got = 0;
    while (got < size) {
        ssize_t n = pread(fd, (char *)buf + got, size - got, off + (off_t)got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (!n) errno = EINVAL; return 0; }
        got += (size_t)n;
    }
    return 1;
}

static int romfs_image_read_fd(void *context, void *buf, size_t size, uint64_t off) {
    return romfs_image_read(*(const int *)context, buf, size, (off_t)off);
}

static romfs_img *romfs_image_open(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    romfs_img *m = NULL;
    if (!fstat(fd, &st) && st.st_size >= 0)
        m = romfs_image_load_index((uint64_t)st.st_size, romfs_image_read_fd, &fd);
    if (!m) {
        int e = errno ? errno : EINVAL;
        close(fd);
        errno = e;
        return NULL;
    }
    m->fd = fd;
    return m;
}
#endif
