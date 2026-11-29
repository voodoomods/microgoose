// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose's RAM filesystem (mg_fs.c), and the redirects that send the
   Goose runtime's file calls to it. Included by mg_prefix.h. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>

#define MG_FS_PATH 256      /* longest path in the tree, with its NUL */

/* Written by `microgoose build` (mg_fs_image.c): the --data files and the
   --stdin contents, in flash. */
typedef struct { const char *path; const uint8_t *data; size_t len; } mg_fs_file_t;
extern const mg_fs_file_t mg_fs_image[];
extern const int mg_fs_image_count;
extern const uint8_t *const mg_fs_stdin;     /* NULL: no --stdin */
extern const size_t mg_fs_stdin_len;

typedef struct mgfs_dir mgfs_dir_t;
int mgfs_init(void);                         /* the embedded files; their count */
void mgfs_attach_stdin(void);                /* after mounting */
int mgfs_open(const char *path, int flags);
int mgfs_close(int fd);
ssize_t mgfs_read(int fd, void *dst, size_t size);
ssize_t mgfs_write(int fd, const void *src, size_t size);
off_t mgfs_lseek(int fd, off_t off, int whence);
int mgfs_fstat(int fd, struct stat *st);
int mgfs_stat(const char *path, struct stat *st);
int mgfs_unlink(const char *path);
int mgfs_rename(const char *from, const char *to);
int mgfs_mkdir(const char *path);
int mgfs_rmdir(const char *path);
mgfs_dir_t *mgfs_opendir(const char *path);
struct dirent *mgfs_readdir(mgfs_dir_t *d);
int mgfs_closedir(mgfs_dir_t *d);

int mgfs_fsync(int fd);

/* ---- flash/: the folder that survives a reset ----
   A board with storage (mg_fs_flash.c, on LittleFS) mounts it as the
   folder MGFS_FLASH_DIR of the tree; everything else stays in RAM. The
   backend gets paths relative to that folder ("" for the folder itself)
   and fails with -1 and errno, as the mgfs_* calls do. */
#define MGFS_FLASH_DIR "flash"
typedef struct {
    int (*open)(const char *rel, int flags, void **file);
    int (*close)(void *file);
    ssize_t (*read)(void *file, void *dst, size_t size);
    ssize_t (*write)(void *file, const void *src, size_t size);
    off_t (*lseek)(void *file, off_t off, int whence);
    int (*fstat)(void *file, struct stat *st);
    int (*sync)(void *file);
    int (*stat)(const char *rel, struct stat *st);
    int (*unlink)(const char *rel);
    int (*rename)(const char *from, const char *to);
    int (*mkdir)(const char *rel);
    int (*rmdir)(const char *rel);
    /* Each name directly in folder rel, to add(); 0, or -1 and errno. */
    int (*list)(const char *rel, void (*add)(void *ctx, const char *name, int is_dir), void *ctx);
} mgfs_backend_t;
void mgfs_attach_backend(const mgfs_backend_t *b);    /* NULL detaches it */
void mgfs_lock(void);                                 /* the tree's lock, for the backend */
void mgfs_unlock(void);

/* The storage under flash/: a flash region the backend reads, programs and
   erases in blocks. Offsets are from the region's start. 0 or -1. */
typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint32_t off, void *dst, size_t size);
    int (*prog)(void *ctx, uint32_t off, const void *src, size_t size);
    int (*erase)(void *ctx, uint32_t off, size_t size);
    uint32_t block_size, block_count;
} mgfs_flash_dev_t;
/* Mount LittleFS on dev as flash/, formatting it first if it holds none.
   1: mounted, 2: mounted after formatting it, 0: failed. */
int mgfs_flash_mount(const mgfs_flash_dev_t *dev);
void mgfs_flash_unmount(void);
/* Bytes used and in all, of a mounted flash/; 0 when there is none. */
int mgfs_flash_usage(size_t *used, size_t *total);

FILE *mg_fopen(const char *path, const char *mode);
int mg_open(const char *path, int flags, ...);
int mg_stat(const char *path, struct stat *st);
int mg_rename(const char *from, const char *to);
int mg_unlink(const char *path);
int mg_mkdir(const char *path, mode_t mode);
int mg_rmdir(const char *path);
DIR *mg_opendir(const char *path);
int mg_fchmod(int fd, mode_t mode);

/* Function-like, so `struct stat st;` and struct fields are untouched. */
#define fopen(p, m) mg_fopen(p, m)
#define open(...) mg_open(__VA_ARGS__)
#define stat(p, s) mg_stat(p, s)
#define rename(a, b) mg_rename(a, b)
#define unlink(p) mg_unlink(p)
#define mkdir(p, m) mg_mkdir(p, m)
#define rmdir(p) mg_rmdir(p)
#define opendir(p) mg_opendir(p)
#define fchmod(fd, m) mg_fchmod(fd, m)
