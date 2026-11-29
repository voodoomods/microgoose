// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: flash/, the folder of the file tree that survives a reset.

   LittleFS (third_party/littlefs) on a flash region the platform gives
   mgfs_flash_mount: on an ESP32, the partition named "storage". LittleFS
   keeps its files whole through a power cut: a file is the old version or
   the new one, never half of each. A file's new contents are on flash once
   it is closed (or synced).

   mg_fs.c calls in here with its lock held, so LittleFS needs none of its
   own. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "lfs.h"
#include "mg_fs.h"

#define CACHE 256                  /* per open file, and for reads and writes */
#define LOOKAHEAD 64               /* free-block bitmap, 8 blocks a byte, a window at a time */

static lfs_t s_lfs;
static struct lfs_config s_cfg;
static mgfs_flash_dev_t s_dev;
static int s_mounted;

static int err(int e) {
    switch (e) {
    case LFS_ERR_NOENT: errno = ENOENT; break;
    case LFS_ERR_EXIST: errno = EEXIST; break;
    case LFS_ERR_NOTDIR: errno = ENOTDIR; break;
    case LFS_ERR_ISDIR: errno = EISDIR; break;
    case LFS_ERR_NOTEMPTY: errno = ENOTEMPTY; break;
    case LFS_ERR_BADF: errno = EBADF; break;
    case LFS_ERR_FBIG: errno = EFBIG; break;
    case LFS_ERR_INVAL: errno = EINVAL; break;
    case LFS_ERR_NOSPC: errno = ENOSPC; break;
    case LFS_ERR_NOMEM: errno = ENOMEM; break;
    case LFS_ERR_NAMETOOLONG: errno = ENAMETOOLONG; break;
    default: errno = EIO; break;
    }
    return -1;
}

/* "" is the folder itself, which LittleFS calls "/". */
static const char *lp(const char *rel) { return rel[0] ? rel : "/"; }

/* ---- the block device ---- */
static int b_read(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, void *dst,
                  lfs_size_t n) {
    (void)c;
    return s_dev.read(s_dev.ctx, b * s_dev.block_size + off, dst, n) ? LFS_ERR_IO : 0;
}
static int b_prog(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, const void *src,
                  lfs_size_t n) {
    (void)c;
    return s_dev.prog(s_dev.ctx, b * s_dev.block_size + off, src, n) ? LFS_ERR_IO : 0;
}
static int b_erase(const struct lfs_config *c, lfs_block_t b) {
    (void)c;
    return s_dev.erase(s_dev.ctx, b * s_dev.block_size, s_dev.block_size) ? LFS_ERR_IO : 0;
}
static int b_sync(const struct lfs_config *c) { (void)c; return 0; }

/* ---- files ---- */
static int f_open(const char *rel, int flags, void **file) {
    int lf = 0;
    switch (flags & O_ACCMODE) {
    case O_RDONLY: lf = LFS_O_RDONLY; break;
    case O_WRONLY: lf = LFS_O_WRONLY; break;
    default: lf = LFS_O_RDWR; break;
    }
    if (flags & O_CREAT) lf |= LFS_O_CREAT;
    if (flags & O_EXCL) lf |= LFS_O_EXCL;
    if (flags & O_TRUNC) lf |= LFS_O_TRUNC;
    if (flags & O_APPEND) lf |= LFS_O_APPEND;
    lfs_file_t *f = calloc(1, sizeof *f);
    if (!f) { errno = ENOMEM; return -1; }
    int e = lfs_file_open(&s_lfs, f, lp(rel), lf);
    if (e < 0) {
        free(f);
        return err(e);
    }
    *file = f;
    return 0;
}

static int f_close(void *file) {
    int e = lfs_file_close(&s_lfs, file);
    free(file);
    return e < 0 ? err(e) : 0;
}

static ssize_t f_read(void *file, void *dst, size_t n) {
    lfs_ssize_t k = lfs_file_read(&s_lfs, file, dst, (lfs_size_t)n);
    return k < 0 ? err((int)k) : (ssize_t)k;
}

static ssize_t f_write(void *file, const void *src, size_t n) {
    lfs_ssize_t k = lfs_file_write(&s_lfs, file, src, (lfs_size_t)n);
    return k < 0 ? err((int)k) : (ssize_t)k;
}

static off_t f_lseek(void *file, off_t off, int whence) {
    int w = whence == SEEK_SET ? LFS_SEEK_SET : whence == SEEK_CUR ? LFS_SEEK_CUR : LFS_SEEK_END;
    lfs_soff_t k = lfs_file_seek(&s_lfs, file, (lfs_soff_t)off, w);
    return k < 0 ? err((int)k) : (off_t)k;
}

static void fill(struct stat *st, int dir, size_t size) {
    memset(st, 0, sizeof *st);
    st->st_mode = dir ? S_IFDIR | 0755 : S_IFREG | 0644;
    st->st_size = dir ? 0 : (off_t)size;
    st->st_nlink = 1;
}

static int f_fstat(void *file, struct stat *st) {
    lfs_soff_t k = lfs_file_size(&s_lfs, file);
    if (k < 0) return err((int)k);
    fill(st, 0, (size_t)k);
    return 0;
}

static int f_sync(void *file) {
    int e = lfs_file_sync(&s_lfs, file);
    return e < 0 ? err(e) : 0;
}

/* ---- names ---- */
static int p_stat(const char *rel, struct stat *st) {
    struct lfs_info i;
    int e = lfs_stat(&s_lfs, lp(rel), &i);
    if (e < 0) return err(e);
    fill(st, i.type == LFS_TYPE_DIR, i.size);
    return 0;
}

static int p_unlink(const char *rel) {
    struct lfs_info i;
    int e = lfs_stat(&s_lfs, lp(rel), &i);
    if (e < 0) return err(e);
    if (i.type == LFS_TYPE_DIR) { errno = EISDIR; return -1; }
    e = lfs_remove(&s_lfs, rel);
    return e < 0 ? err(e) : 0;
}

static int p_rmdir(const char *rel) {
    struct lfs_info i;
    if (!rel[0]) { errno = EBUSY; return -1; }
    int e = lfs_stat(&s_lfs, rel, &i);
    if (e < 0) return err(e);
    if (i.type != LFS_TYPE_DIR) { errno = ENOTDIR; return -1; }
    e = lfs_remove(&s_lfs, rel);
    return e < 0 ? err(e) : 0;
}

static int p_rename(const char *from, const char *to) {
    if (!from[0] || !to[0]) { errno = EBUSY; return -1; }
    int e = lfs_rename(&s_lfs, from, to);
    return e < 0 ? err(e) : 0;
}

static int p_mkdir(const char *rel) {
    if (!rel[0]) { errno = EEXIST; return -1; }
    int e = lfs_mkdir(&s_lfs, rel);
    return e < 0 ? err(e) : 0;
}

static int p_list(const char *rel, void (*add)(void *, const char *, int), void *ctx) {
    lfs_dir_t d;
    int e = lfs_dir_open(&s_lfs, &d, lp(rel));
    if (e < 0) return err(e);
    struct lfs_info i;
    while ((e = lfs_dir_read(&s_lfs, &d, &i)) > 0) {
        if (!strcmp(i.name, ".") || !strcmp(i.name, "..")) continue;
        add(ctx, i.name, i.type == LFS_TYPE_DIR);
    }
    lfs_dir_close(&s_lfs, &d);
    return e < 0 ? err(e) : 0;
}

static const mgfs_backend_t s_backend = {
    f_open, f_close, f_read, f_write, f_lseek, f_fstat, f_sync,
    p_stat, p_unlink, p_rename, p_mkdir, p_rmdir, p_list,
};

static void unmount_locked(void) {
    if (!s_mounted) return;
    mgfs_attach_backend(NULL);
    lfs_unmount(&s_lfs);
    s_mounted = 0;
}

static int mount_locked(const mgfs_flash_dev_t *dev) {
    unmount_locked();
    if (!dev || dev->block_size < 128 || dev->block_count < 2) return 0;
    s_dev = *dev;
    memset(&s_cfg, 0, sizeof s_cfg);
    s_cfg.read = b_read;
    s_cfg.prog = b_prog;
    s_cfg.erase = b_erase;
    s_cfg.sync = b_sync;
    s_cfg.read_size = 16;
    s_cfg.prog_size = 16;
    s_cfg.block_size = dev->block_size;
    s_cfg.block_count = dev->block_count;
    s_cfg.block_cycles = 500;          /* move busy metadata on, to spread the wear */
    s_cfg.cache_size = CACHE;
    s_cfg.lookahead_size = LOOKAHEAD;
    s_cfg.name_max = MG_FS_PATH - 1;
    int formatted = 0;
    if (lfs_mount(&s_lfs, &s_cfg) < 0) {
        /* Blank flash, or another layout: start it over. */
        if (lfs_format(&s_lfs, &s_cfg) < 0 || lfs_mount(&s_lfs, &s_cfg) < 0) return 0;
        formatted = 1;
    }
    s_mounted = 1;
    mgfs_attach_backend(&s_backend);
    return formatted ? 2 : 1;
}

int mgfs_flash_mount(const mgfs_flash_dev_t *dev) {
    mgfs_lock();
    int r = mount_locked(dev);
    mgfs_unlock();
    return r;
}

void mgfs_flash_unmount(void) {
    mgfs_lock();
    unmount_locked();
    mgfs_unlock();
}

int mgfs_flash_usage(size_t *used, size_t *total) {
    mgfs_lock();
    lfs_ssize_t blocks = s_mounted ? lfs_fs_size(&s_lfs) : -1;
    if (blocks >= 0) {
        *used = (size_t)blocks * s_cfg.block_size;
        *total = (size_t)s_cfg.block_count * s_cfg.block_size;
    }
    mgfs_unlock();
    return blocks >= 0;
}
