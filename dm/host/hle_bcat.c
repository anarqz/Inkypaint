// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
// nn::bcat delivery reads from the cache synchronized by the Inkypaint launcher.
#include "hle.h"
#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <unistd.h>

enum { BCAT_NOT_FOUND = 122 | (80 << 9), BCAT_DONE = 9 };
static _Atomic int mounted;
typedef struct { char name[32]; int64_t size; unsigned char digest[16]; } bcat_entry;
_Static_assert(sizeof(bcat_entry) == 0x38, "BCAT directory entry ABI");
typedef struct { DIR *stream; } bcat_directory;

static int bcat_name(const char *name, size_t n) {
    if (!n || n > 31 || (n == 1 && name[0] == '.') || (n == 2 && !memcmp(name, "..", 2))) return 0;
    for (size_t i = 0; i < n; i++)
        if (!name[i] || !strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-", name[i])) return 0;
    return 1;
}

static int bcat_root(void) {
    const char *folder = getenv("DM_GRID0_BCAT");
    return folder && *folder ? open(folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
}

static int bcat_child(int parent, const char *name, int dir) {
    if (parent < 0 || !name || !bcat_name(name, strnlen(name, 32))) return -1;
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | (dir ? O_DIRECTORY : 0));
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || (dir ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))) {
        close(fd);
        return -1;
    }
    return fd;
}

static int bcat_open_directory(const char *name) {
    if (!atomic_load(&mounted)) return -1;
    int root = bcat_root();
    int fd = bcat_child(root, name, 1);
    if (root >= 0) close(root);
    return fd;
}

HLE_FORCE("_ZN2nn4bcat10InitializeEv", "initializes the local delivery cache", void, h_bcat_Init, void) {}
HLE_FORCE("_ZN2nn4bcat25MountDeliveryCacheStorageEv", "mounts the launcher's local delivery cache", Result, h_bcat_Mount, void) {
    int fd = bcat_root();
    if (fd < 0) return BCAT_NOT_FOUND;
    close(fd);
    atomic_store(&mounted, 1);
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat27UnmountDeliveryCacheStorageEv", "unmounts the delivery cache", void, h_bcat_Unmount, void) {
    atomic_store(&mounted, 0);
}

static void bcat_file_close(intptr_t *self) {
    if (*self) close((int)(*self - 1));
    *self = 0;
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFileC1Ev", "constructs a closed delivery file", void, h_bcat_FileCtor, intptr_t *self) { *self = 0; }
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFileD1Ev", "releases a delivery file", void, h_bcat_FileDtor, intptr_t *self) { bcat_file_close(self); }
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile5CloseEv", "closes a delivery file", void, h_bcat_FileClose, intptr_t *self) { bcat_file_close(self); }

static Result bcat_file_open(intptr_t *self, const char *directory, const char *file) {
    if (*self) return RES_FAIL;
    int dir = bcat_open_directory(directory);
    int fd = bcat_child(dir, file, 0);
    if (dir >= 0) close(dir);
    if (fd < 0) return BCAT_NOT_FOUND;
    *self = (intptr_t)fd + 1;
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile4OpenEPKc", "opens a delivery file by directory/name", Result, h_bcat_FileOpen, intptr_t *self, const char *path) {
    size_t len = path ? strnlen(path, 64) : 0;
    const char *slash = len && len < 64 ? memchr(path, '/', len) : NULL;
    if (!slash || !bcat_name(path, (size_t)(slash - path))) return BCAT_NOT_FOUND;
    char directory[32] = {0};
    memcpy(directory, path, (size_t)(slash - path));
    return bcat_file_open(self, directory, slash + 1);
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile4OpenERKNS0_13DirectoryNameERKNS0_8FileNameE", "opens a delivery file", Result, h_bcat_FileOpenNames, intptr_t *self, const char *directory, const char *file) {
    return bcat_file_open(self, directory, file);
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile4ReadEPmlPvm", "reads the delivery file at an offset", Result, h_bcat_FileRead, intptr_t *self, size_t *out, int64_t offset, void *buf, size_t size) {
    if (!out) return RES_FAIL;
    *out = 0;
    if (!*self || offset < 0 || (size && !buf) || size > SSIZE_MAX) return RES_FAIL;
    if (!size) return RES_OK;
    ssize_t n;
    do { n = pread((int)(*self - 1), buf, size, offset); } while (n < 0 && errno == EINTR);
    if (n < 0) return RES_FAIL;
    *out = (size_t)n;
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat17DeliveryCacheFile7GetSizeEv", "returns the local delivery file size", int64_t, h_bcat_FileSize, intptr_t *self) {
    struct stat st;
    return *self && !fstat((int)(*self - 1), &st) ? st.st_size : 0;
}

static void bcat_directory_close(bcat_directory *self) {
    if (self->stream) closedir(self->stream);
    self->stream = NULL;
}
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectoryC1Ev", "constructs a closed delivery directory", void, h_bcat_DirCtor, bcat_directory *self) { self->stream = NULL; }
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectoryD1Ev", "releases a delivery directory", void, h_bcat_DirDtor, bcat_directory *self) { bcat_directory_close(self); }
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory5CloseEv", "closes a delivery directory", void, h_bcat_DirClose, bcat_directory *self) { bcat_directory_close(self); }
HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory4OpenEPKc", "opens a cached delivery directory", Result, h_bcat_DirOpen, bcat_directory *self, const char *name) {
    if (self->stream) return RES_FAIL;
    int fd = bcat_open_directory(name);
    if (fd < 0) return BCAT_NOT_FOUND;
    self->stream = fdopendir(fd);
    if (!self->stream) close(fd);
    return self->stream ? RES_OK : RES_FAIL;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
// Horizon's cache entry contains an MD5 fingerprint. Downloads are verified with SHA-256 by the launcher.
static int bcat_entry_info(int fd, bcat_entry *entry) {
    struct stat st;
    if (fstat(fd, &st)) return 0;
    CC_MD5_CTX ctx;
    CC_MD5_Init(&ctx);
    unsigned char bytes[8192];
    ssize_t n;
    while ((n = read(fd, bytes, sizeof bytes)) > 0) CC_MD5_Update(&ctx, bytes, (CC_LONG)n);
    if (n < 0) return 0;
    CC_MD5_Final(entry->digest, &ctx);
    entry->size = st.st_size;
    return 1;
}
#pragma clang diagnostic pop

HLE_FORCE("_ZN2nn4bcat22DeliveryCacheDirectory4ReadEPiPNS0_27DeliveryCacheDirectoryEntryEi", "enumerates files in a delivery directory", Result, h_bcat_DirRead, bcat_directory *self, int *count, bcat_entry *out, int max) {
    if (!count || max < 0 || (max && !out)) return RES_FAIL;
    *count = 0;
    if (!self->stream) return BCAT_NOT_FOUND;
    struct dirent *entry;
    while (*count < max && (entry = readdir(self->stream))) {
        int fd = bcat_child(dirfd(self->stream), entry->d_name, 0);
        if (fd < 0) continue;
        bcat_entry item = {0};
        int ok = bcat_entry_info(fd, &item);
        close(fd);
        if (!ok) continue;
        memcpy(item.name, entry->d_name, strlen(entry->d_name) + 1);
        out[(*count)++] = item;
    }
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat31EnumerateDeliveryCacheDirectoryEPiPNS0_13DirectoryNameEi", "enumerates local delivery cache directories", Result, h_bcat_Enumerate, int *count, char (*out)[32], int max) {
    if (!count || max < 0 || (max && !out)) return RES_FAIL;
    *count = 0;
    int fd = atomic_load(&mounted) ? bcat_root() : -1;
    if (fd < 0) return BCAT_NOT_FOUND;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return RES_FAIL; }
    struct dirent *entry;
    while (*count < max && (entry = readdir(dir))) {
        int child = bcat_child(fd, entry->d_name, 1);
        if (child < 0) continue;
        close(child);
        memset(out[*count], 0, sizeof *out);
        memcpy(out[*count], entry->d_name, strlen(entry->d_name));
        ++*count;
    }
    closedir(dir);
    return RES_OK;
}

typedef struct { Result result; int status; } bcat_progress;
HLE_FORCE("_ZN2nn4bcat21DeliveryCacheProgressC1Ev", "initializes delivery progress", void, h_bcat_ProgressCtor, bcat_progress *self) { *self = (bcat_progress){0}; }
HLE_FORCE("_ZN2nn4bcat21DeliveryCacheProgressD1Ev", "releases completed delivery progress", void, h_bcat_ProgressDtor, bcat_progress *self) { (void)self; }
HLE_FORCE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressEPKc", "reports the launcher's completed delivery refresh", Result, h_bcat_RequestSync, bcat_progress *self, const char *name) {
    if (!self || !getenv("DM_GRID0_BCAT_SYNC")) return RES_FAIL;
    int root = bcat_root();
    if (root < 0) return BCAT_NOT_FOUND;
    int fd = bcat_child(root, name, 1);
    close(root);
    if (fd >= 0) close(fd);
    *self = (bcat_progress){fd >= 0 ? RES_OK : BCAT_NOT_FOUND, BCAT_DONE};
    return RES_OK;
}
HLE_FORCE("_ZN2nn4bcat21DeliveryCacheProgress6UpdateEv", "reads a completed delivery refresh", void, h_bcat_ProgressUpdate, bcat_progress *self) { (void)self; }
HLE_FORCE("_ZNK2nn4bcat21DeliveryCacheProgress9GetStatusEv", "returns delivery status", int, h_bcat_ProgressStatus, bcat_progress *self) { return self->status; }
HLE_FORCE("_ZNK2nn4bcat21DeliveryCacheProgress9GetResultEv", "returns the delivery result", Result, h_bcat_ProgressResult, bcat_progress *self) { return self->result; }
HLE_FORCE("_ZNK2nn4bcat21DeliveryCacheProgress18GetWholeDownloadedEv", "the launcher downloads delivery before play", int64_t, h_bcat_ProgressBytes, bcat_progress *self) { (void)self; return 0; }
