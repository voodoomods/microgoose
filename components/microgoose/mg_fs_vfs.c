// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose on ESP-IDF: mounts the RAM filesystem (mg_fs.c) at /mg, with
   the "storage" partition as its flash/ folder (mg_fs_flash.c), and
   gives stderr its own console device that shows its text in red, so a
   program's diagnostics and timings can be told from its output. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "esp_partition.h"
#include "esp_vfs.h"

#include "mg_fs.h"

#undef open
#undef stat
#undef rename
#undef unlink
#undef mkdir
#undef rmdir
#undef opendir

static int v_open(void *c, const char *p, int flags, int mode) { (void)c; (void)mode; return mgfs_open(p, flags); }
static int v_close(void *c, int fd) { (void)c; return mgfs_close(fd); }
static ssize_t v_read(void *c, int fd, void *d, size_t n) { (void)c; return mgfs_read(fd, d, n); }
static ssize_t v_write(void *c, int fd, const void *d, size_t n) { (void)c; return mgfs_write(fd, d, n); }
static off_t v_lseek(void *c, int fd, off_t o, int w) { (void)c; return mgfs_lseek(fd, o, w); }
static int v_fstat(void *c, int fd, struct stat *st) { (void)c; return mgfs_fstat(fd, st); }
static int v_stat(void *c, const char *p, struct stat *st) { (void)c; return mgfs_stat(p, st); }
static int v_unlink(void *c, const char *p) { (void)c; return mgfs_unlink(p); }
static int v_rename(void *c, const char *a, const char *b) { (void)c; return mgfs_rename(a, b); }
static int v_mkdir(void *c, const char *p, mode_t m) { (void)c; (void)m; return mgfs_mkdir(p); }
static int v_rmdir(void *c, const char *p) { (void)c; return mgfs_rmdir(p); }
static int v_fsync(void *c, int fd) { (void)c; return mgfs_fsync(fd); }

/* ESP-IDF's DIR must come first: the VFS keeps its own fields in it. */
typedef struct { DIR vfs; mgfs_dir_t *d; } v_dir_t;

static DIR *v_opendir(void *c, const char *p) {
    (void)c;
    v_dir_t *v = calloc(1, sizeof *v);
    if (!v) { errno = ENOMEM; return NULL; }
    if (!(v->d = mgfs_opendir(p))) { free(v); return NULL; }
    return &v->vfs;
}
static struct dirent *v_readdir(void *c, DIR *d) { (void)c; return mgfs_readdir(((v_dir_t *)d)->d); }
static int v_closedir(void *c, DIR *d) {
    (void)c;
    mgfs_closedir(((v_dir_t *)d)->d);
    free(d);
    return 0;
}

/* stderr: each write in red, in one console write so it stays in one piece. */
#define RED "\x1b[31m"
#define RESET "\x1b[0m"
static int e_open(void *c, const char *p, int flags, int mode) { (void)c; (void)p; (void)flags; (void)mode; return 0; }
static int e_close(void *c, int fd) { (void)c; (void)fd; return 0; }
static int e_fstat(void *c, int fd, struct stat *st) {
    (void)c; (void)fd;
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFCHR;
    return 0;
}
/* Where console text goes, and who else sees it: the network console
   (mg_console.c) moves stdout onto a tee, gives the UART its own fd here and
   sets the hook. */
int mg_console_fd = STDOUT_FILENO;
void (*mg_console_hook)(const void *data, size_t len);
/* Set by the network console too: the panic handler leaves a note of the
   crash with it, for after the restart (mg_main.c). */
void (*mg_crash_hook)(const char *msg);

static void out(const void *d, size_t n) {
    write(mg_console_fd, d, n);
    if (mg_console_hook) mg_console_hook(d, n);
}

static ssize_t e_write(void *c, int fd, const void *d, size_t n) {
    (void)c; (void)fd;
    char buf[256];
    size_t pre = sizeof RED - 1, post = sizeof RESET - 1;
    if (n + pre + post <= sizeof buf) {
        memcpy(buf, RED, pre);
        memcpy(buf + pre, d, n);
        memcpy(buf + pre + n, RESET, post);
        out(buf, pre + n + post);
        return (ssize_t)n;
    }
    out(RED, pre);
    out(d, n);
    out(RESET, post);
    return (ssize_t)n;
}

/* ---- flash/: the storage partition ---- */
static int p_read(void *c, uint32_t off, void *dst, size_t n) {
    return esp_partition_read(c, off, dst, n) == ESP_OK ? 0 : -1;
}
static int p_prog(void *c, uint32_t off, const void *src, size_t n) {
    return esp_partition_write(c, off, src, n) == ESP_OK ? 0 : -1;
}
static int p_erase(void *c, uint32_t off, size_t n) {
    return esp_partition_erase_range(c, off, n) == ESP_OK ? 0 : -1;
}

static void mount_flash(void) {
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, "storage");
    if (!part) return;                   /* an older partition table: no flash/ */
    mgfs_flash_dev_t dev = { (void *)part, p_read, p_prog, p_erase, 4096,
                             (uint32_t)(part->size / 4096) };
    int r = mgfs_flash_mount(&dev);
    size_t used = 0, total = 0;
    if (!r)
        printf("[microgoose] flash/ could not be mounted; files there will not keep\n");
    else if (r == 2 && mgfs_flash_usage(&used, &total))
        printf("[microgoose] flash/ is new: %u KB for files that survive a reset\n",
               (unsigned)(total / 1024));
}

void mg_fs_mount(void) {
    static const esp_vfs_t fs = {
        .flags = ESP_VFS_FLAG_CONTEXT_PTR,
        .open_p = v_open, .close_p = v_close, .read_p = v_read, .write_p = v_write,
        .lseek_p = v_lseek, .fstat_p = v_fstat, .stat_p = v_stat, .unlink_p = v_unlink,
        .rename_p = v_rename, .mkdir_p = v_mkdir, .rmdir_p = v_rmdir, .fsync_p = v_fsync,
        .opendir_p = v_opendir, .readdir_p = v_readdir, .closedir_p = v_closedir,
    };
    static const esp_vfs_t err = {
        .flags = ESP_VFS_FLAG_CONTEXT_PTR,
        .open_p = e_open, .close_p = e_close, .write_p = e_write, .fstat_p = e_fstat,
    };
    mgfs_init();
    mount_flash();
    if (esp_vfs_register("/mg", &fs, NULL) != ESP_OK)
        printf("[microgoose] could not mount the file tree at /mg\n");
    mgfs_attach_stdin();
    if (esp_vfs_register("/dev/mgerr", &err, NULL) == ESP_OK &&
        freopen("/dev/mgerr", "w", stderr))
        setvbuf(stderr, NULL, _IOLBF, 256);   /* unbuffered, picolibc writes a byte at a time */
}
