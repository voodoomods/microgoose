// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: a small RAM filesystem for Goose's file functions.

   read_file, write_file, list_dir and the rest work on a board as they do on
   a PC, against a tree that lives in RAM. It starts out holding the files
   given to `microgoose build --data`, which stay in flash until something
   writes to them (copy on write). What a program writes is lost on reset,
   except under flash/: on a board with storage, mg_fs_flash.c keeps that
   folder in LittleFS (see mgfs_attach_backend).

   Paths are relative to the root of that tree. mg_prefix.h points the
   runtime's fopen/open/stat/... at the mg_* functions below, which hand
   them to this tree: on ESP-IDF through a VFS mounted at /mg, on bare metal
   through newlib's syscalls (see mg_h7.c). A program can also name files
   as /mg/... itself. /dev/... paths are left alone.

   stdin can be given too (`--stdin FILE`); it is read from the tree, so
   read_line and read_stdin see it as if it were piped in. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>

#include "mg_fs.h"

#undef fopen
#undef open
#undef stat
#undef rename
#undef unlink
#undef mkdir
#undef rmdir
#undef opendir
#undef fchmod

#ifdef MG_BAREMETAL
#define LOCK()
#define UNLOCK()
#else
#include <pthread.h>
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&s_lock)
#define UNLOCK() pthread_mutex_unlock(&s_lock)
#endif

#define MG_FS_PREFIX "/mg"
#define STDIN_NAME ".mg-stdin"

typedef struct node {
    struct node *next;
    char *path;              /* normalized: "a/b.txt", never a leading or trailing '/' */
    const uint8_t *ro;       /* embedded contents, until the first write */
    uint8_t *data;
    size_t len, cap;
    int refs;                /* open descriptors */
    uint8_t dir, hidden, gone;
} node;

static node *s_nodes;

#define MAX_FDS 16
/* ext: a descriptor in flash/, and bh the backend's file (NULL for a
   folder). Otherwise n is the node (NULL for an implicit folder). */
static struct { node *n; size_t pos; int flags; void *bh; uint8_t ext; } s_fd[MAX_FDS];

static const mgfs_backend_t *s_be;

void mgfs_attach_backend(const mgfs_backend_t *b) { s_be = b; }
void mgfs_lock(void) { LOCK(); }
void mgfs_unlock(void) { UNLOCK(); }

/* The path inside flash/ ("" for flash/ itself), or NULL for one in RAM. */
static const char *ext_rel(const char *norm) {
    static const size_t k = sizeof MGFS_FLASH_DIR - 1;
    if (!s_be || strncmp(norm, MGFS_FLASH_DIR, k) != 0) return NULL;
    if (norm[k] == 0) return norm + k;
    return norm[k] == '/' ? norm + k + 1 : NULL;
}

/* ---- paths ------------------------------------------------------------- */

/* path -> "a/b" in out (MG_FS_PATH bytes), resolving "." and "..", dropping
   a leading /mg. 0 where it does not fit or climbs above the root. */
static int normalize(const char *path, char *out) {
    if (strncmp(path, MG_FS_PREFIX, 3) == 0 && (path[3] == 0 || path[3] == '/')) path += 3;
    size_t n = 0;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t k = (size_t)(p - s);
        if (k == 0 || (k == 1 && s[0] == '.')) continue;
        if (k == 2 && s[0] == '.' && s[1] == '.') {
            if (n == 0) return 0;
            while (n > 0 && out[n - 1] != '/') n--;
            if (n > 0) n--;
            continue;
        }
        if (n + (n ? 1 : 0) + k + 1 > MG_FS_PATH) return 0;
        if (n) out[n++] = '/';
        memcpy(out + n, s, k);
        n += k;
    }
    out[n] = 0;
    return 1;
}

static node *find(const char *norm) {
    for (node *n = s_nodes; n; n = n->next)
        if (!n->gone && strcmp(n->path, norm) == 0) return n;
    return NULL;
}

/* Is norm a directory: the root, one made with mkdir, or one a file is in. */
static int is_dir(const char *norm) {
    if (!norm[0]) return 1;
    size_t k = strlen(norm);
    for (node *n = s_nodes; n; n = n->next) {
        if (n->gone) continue;
        if (n->dir && strcmp(n->path, norm) == 0) return 1;
        if (strncmp(n->path, norm, k) == 0 && n->path[k] == '/') return 1;
    }
    return 0;
}

static int parent_is_dir(const char *norm) {
    const char *slash = strrchr(norm, '/');
    if (!slash) return 1;
    char parent[MG_FS_PATH];
    memcpy(parent, norm, (size_t)(slash - norm));
    parent[slash - norm] = 0;
    return is_dir(parent);
}

static node *add(const char *norm, int dir) {
    node *n = calloc(1, sizeof *n);
    char *p = n ? strdup(norm) : NULL;
    if (!p) { free(n); errno = ENOSPC; return NULL; }
    n->path = p;
    n->dir = (uint8_t)dir;
    n->next = s_nodes;
    s_nodes = n;
    return n;
}

static void drop(node *n) {
    n->gone = 1;
    if (n->refs) return;
    for (node **pp = &s_nodes; *pp; pp = &(*pp)->next)
        if (*pp == n) { *pp = n->next; break; }
    free(n->data);
    free(n->path);
    free(n);
}

/* ---- the filesystem operations ----------------------------------------- */

int mgfs_open(const char *path, int flags) {
    char p[MG_FS_PATH];
    if (!normalize(path, p)) { errno = ENAMETOOLONG; return -1; }
    LOCK();
    int fd = -1;
    int acc = flags & O_ACCMODE;
    const char *rel = ext_rel(p);
    if (rel) {
        for (int i = 0; i < MAX_FDS; i++) {
            if (s_fd[i].flags == 0) { fd = i; break; }
        }
        if (fd < 0) { errno = EMFILE; goto out; }
        void *h = NULL;
        struct stat st;
        if (s_be->stat(rel, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (acc != O_RDONLY) { errno = EISDIR; fd = -1; goto out; }
        } else if (s_be->open(rel, flags, &h)) {
            fd = -1;
            goto out;
        }
        s_fd[fd].n = NULL;
        s_fd[fd].bh = h;
        s_fd[fd].ext = 1;
        s_fd[fd].pos = 0;
        s_fd[fd].flags = flags | 0x40000000;
        goto out;
    }
    node *n = find(p);
    if (!n && is_dir(p)) {
        if (acc != O_RDONLY) { errno = EISDIR; goto out; }
    } else if (!n) {
        if (!(flags & O_CREAT)) { errno = ENOENT; goto out; }
        if (!parent_is_dir(p)) { errno = ENOENT; goto out; }
        if (!(n = add(p, 0))) goto out;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
        errno = EEXIST; goto out;
    } else if (n->dir && acc != O_RDONLY) {
        errno = EISDIR; goto out;
    }
    for (int i = 0; i < MAX_FDS; i++) {
        if (s_fd[i].flags == 0) { fd = i; break; }
    }
    if (fd < 0) { errno = EMFILE; goto out; }
    if (n && (flags & O_TRUNC) && acc != O_RDONLY) {
        n->ro = NULL;
        n->len = 0;
    }
    s_fd[fd].n = n;                 /* NULL: an implicit directory */
    s_fd[fd].bh = NULL;
    s_fd[fd].ext = 0;
    s_fd[fd].pos = 0;
    s_fd[fd].flags = flags | 0x40000000;    /* never 0 while open */
    if (n) n->refs++;
out:
    UNLOCK();
    return fd;
}

#define FD_OK(fd) ((fd) >= 0 && (fd) < MAX_FDS && s_fd[fd].flags)

int mgfs_close(int fd) {
    LOCK();
    if (!FD_OK(fd)) { UNLOCK(); errno = EBADF; return -1; }
    node *n = s_fd[fd].n;
    int r = 0;
    if (s_fd[fd].ext && s_fd[fd].bh && s_be) r = s_be->close(s_fd[fd].bh);
    s_fd[fd].flags = 0;
    s_fd[fd].n = NULL;
    s_fd[fd].bh = NULL;
    s_fd[fd].ext = 0;
    if (n && --n->refs == 0 && n->gone) drop(n);
    UNLOCK();
    return r;
}

/* The backend file of a descriptor in flash/; NULL and EISDIR for a folder. */
static void *ext_file(int fd) {
    if (!s_fd[fd].bh) { errno = EISDIR; return NULL; }
    return s_fd[fd].bh;
}

int mgfs_fsync(int fd) {
    LOCK();
    int r = 0;
    if (!FD_OK(fd)) { errno = EBADF; r = -1; }
    else if (s_fd[fd].ext && s_fd[fd].bh) r = s_be->sync(s_fd[fd].bh);
    UNLOCK();
    return r;
}

ssize_t mgfs_read(int fd, void *dst, size_t size) {
    LOCK();
    if (!FD_OK(fd) || (s_fd[fd].flags & O_ACCMODE) == O_WRONLY) {
        UNLOCK(); errno = EBADF; return -1;
    }
    if (s_fd[fd].ext) {
        void *f = ext_file(fd);
        ssize_t r = f ? s_be->read(f, dst, size) : -1;
        UNLOCK();
        return r;
    }
    node *n = s_fd[fd].n;
    if (!n || n->dir) { UNLOCK(); errno = EISDIR; return -1; }
    size_t pos = s_fd[fd].pos, k = pos < n->len ? n->len - pos : 0;
    if (k > size) k = size;
    memcpy(dst, (n->ro ? n->ro : n->data) + pos, k);
    s_fd[fd].pos = pos + k;
    UNLOCK();
    return (ssize_t)k;
}

/* Room for want bytes, copying embedded contents out of flash first. */
static int reserve(node *n, size_t want) {
    if (n->ro) {
        size_t cap = want > n->len ? want : n->len;
        uint8_t *d = malloc(cap ? cap : 1);
        if (!d) return 0;
        memcpy(d, n->ro, n->len);
        n->ro = NULL;
        free(n->data);
        n->data = d;
        n->cap = cap;
    }
    if (want <= n->cap) return 1;
    size_t cap = n->cap ? n->cap : 256;
    while (cap < want) cap *= 2;
    uint8_t *d = realloc(n->data, cap);
    if (!d) return 0;
    n->data = d;
    n->cap = cap;
    return 1;
}

ssize_t mgfs_write(int fd, const void *src, size_t size) {
    LOCK();
    if (!FD_OK(fd) || (s_fd[fd].flags & O_ACCMODE) == O_RDONLY) {
        UNLOCK(); errno = EBADF; return -1;
    }
    if (s_fd[fd].ext) {
        void *f = ext_file(fd);
        ssize_t r = f ? s_be->write(f, src, size) : -1;
        UNLOCK();
        return r;
    }
    node *n = s_fd[fd].n;
    size_t pos = (s_fd[fd].flags & O_APPEND) ? n->len : s_fd[fd].pos;
    if (!reserve(n, pos + size)) { UNLOCK(); errno = ENOSPC; return -1; }
    if (pos > n->len) memset(n->data + n->len, 0, pos - n->len);
    memcpy(n->data + pos, src, size);
    if (pos + size > n->len) n->len = pos + size;
    s_fd[fd].pos = pos + size;
    UNLOCK();
    return (ssize_t)size;
}

off_t mgfs_lseek(int fd, off_t off, int whence) {
    LOCK();
    if (!FD_OK(fd)) { UNLOCK(); errno = EBADF; return -1; }
    if (s_fd[fd].ext) {
        off_t r = 0;                      /* a folder: nothing to move through */
        if (s_fd[fd].bh) r = s_be->lseek(s_fd[fd].bh, off, whence);
        UNLOCK();
        return r;
    }
    node *n = s_fd[fd].n;
    off_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (off_t)s_fd[fd].pos
               : n ? (off_t)n->len : 0;
    off_t to = base + off;
    if (to < 0) { UNLOCK(); errno = EINVAL; return -1; }
    s_fd[fd].pos = (size_t)to;
    UNLOCK();
    return to;
}

static void fill_stat(node *n, struct stat *st) {
    memset(st, 0, sizeof *st);
    if (!n || n->dir) {
        st->st_mode = S_IFDIR | 0755;
    } else {
        st->st_mode = S_IFREG | 0644;
        st->st_size = (off_t)n->len;
    }
    st->st_nlink = 1;
}

int mgfs_fstat(int fd, struct stat *st) {
    LOCK();
    if (!FD_OK(fd)) { UNLOCK(); errno = EBADF; return -1; }
    int r = 0;
    if (s_fd[fd].ext && s_fd[fd].bh) r = s_be->fstat(s_fd[fd].bh, st);
    else fill_stat(s_fd[fd].n, st);      /* a node, or a folder */
    UNLOCK();
    return r;
}

int mgfs_stat(const char *path, struct stat *st) {
    char p[MG_FS_PATH];
    if (!normalize(path, p)) { errno = ENAMETOOLONG; return -1; }
    LOCK();
    const char *rel = ext_rel(p);
    if (rel) {
        int r = s_be->stat(rel, st);
        UNLOCK();
        return r;
    }
    node *n = find(p);
    int ok = n || is_dir(p);
    if (ok) fill_stat(n, st);
    UNLOCK();
    if (!ok) { errno = ENOENT; return -1; }
    return 0;
}

int mgfs_unlink(const char *path) {
    char p[MG_FS_PATH];
    if (!normalize(path, p)) { errno = ENAMETOOLONG; return -1; }
    LOCK();
    const char *rel = ext_rel(p);
    if (rel) {
        int r = s_be->unlink(rel);
        UNLOCK();
        return r;
    }
    node *n = find(p);
    int r = 0;
    if (!n) { errno = is_dir(p) ? EISDIR : ENOENT; r = -1; }
    else if (n->dir) { errno = EISDIR; r = -1; }
    else drop(n);
    UNLOCK();
    return r;
}

/* A file from RAM into flash/ or back: copied, then the original removed.
   Folders don't move across. */
static int move_across(const char *f, const char *t) {
    struct stat st;
    if (mgfs_stat(f, &st)) return -1;
    if (S_ISDIR(st.st_mode)) { errno = EXDEV; return -1; }
    if (mgfs_stat(t, &st) == 0 && S_ISDIR(st.st_mode)) { errno = EISDIR; return -1; }
    int in = mgfs_open(f, O_RDONLY);
    if (in < 0) return -1;
    int out = mgfs_open(t, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0) { mgfs_close(in); return -1; }
    char buf[512];
    ssize_t k;
    int ok = 1;
    while ((k = mgfs_read(in, buf, sizeof buf)) > 0)
        if (mgfs_write(out, buf, (size_t)k) != k) { ok = 0; break; }
    if (k < 0) ok = 0;
    mgfs_close(in);
    if (mgfs_close(out)) ok = 0;
    if (!ok) {
        int e = errno;
        mgfs_unlink(t);
        errno = e;
        return -1;
    }
    return mgfs_unlink(f);
}

int mgfs_rename(const char *from, const char *to) {
    char f[MG_FS_PATH], t[MG_FS_PATH];
    if (!normalize(from, f) || !normalize(to, t)) { errno = ENAMETOOLONG; return -1; }
    LOCK();
    int r = -1;
    const char *fr = ext_rel(f), *tr = ext_rel(t);
    if (fr && tr) {
        r = s_be->rename(fr, tr);
        goto out;
    }
    if (fr && !fr[0]) { errno = EBUSY; goto out; }          /* flash/ itself stays */
    if (tr && !tr[0]) { errno = EEXIST; goto out; }
    if (fr || tr) {
        UNLOCK();
        return move_across(f, t);
    }
    node *src = find(f);
    if (!src && !is_dir(f)) { errno = ENOENT; goto out; }
    if (!parent_is_dir(t)) { errno = ENOENT; goto out; }
    if (strcmp(f, t) == 0) { r = 0; goto out; }
    if (src && !src->dir) {
        node *dst = find(t);
        if (dst && dst->dir) { errno = EISDIR; goto out; }
        if (is_dir(t)) { errno = EISDIR; goto out; }
        char *np = strdup(t);
        if (!np) { errno = ENOSPC; goto out; }
        if (dst) drop(dst);
        free(src->path);
        src->path = np;
        r = 0;
        goto out;
    }
    /* A directory: everything under it moves. The target must not exist
       (or be an empty directory, which is the same thing here). */
    size_t fk = strlen(f), tk = strlen(t);
    if (strncmp(t, f, fk) == 0 && t[fk] == '/') { errno = EINVAL; goto out; }
    if (find(t) && !find(t)->dir) { errno = ENOTDIR; goto out; }
    for (node *n = s_nodes; n; n = n->next) {
        if (n->gone) continue;
        if (strncmp(n->path, t, tk) == 0 && n->path[tk] == '/') { errno = ENOTEMPTY; goto out; }
    }
    if (find(t)) drop(find(t));
    for (node *n = s_nodes; n; n = n->next) {
        if (n->gone) continue;
        int self = strcmp(n->path, f) == 0;
        if (!self && !(strncmp(n->path, f, fk) == 0 && n->path[fk] == '/')) continue;
        size_t rest = strlen(n->path) - fk;
        if (tk + rest + 1 > MG_FS_PATH) { errno = ENAMETOOLONG; goto out; }
        char *np = malloc(tk + rest + 1);
        if (!np) { errno = ENOSPC; goto out; }
        memcpy(np, t, tk);
        memcpy(np + tk, n->path + fk, rest + 1);
        free(n->path);
        n->path = np;
    }
    r = 0;
out:
    UNLOCK();
    return r;
}

int mgfs_mkdir(const char *path) {
    char p[MG_FS_PATH];
    if (!normalize(path, p)) { errno = ENAMETOOLONG; return -1; }
    LOCK();
    int r = -1;
    const char *rel = ext_rel(p);
    if (rel) r = s_be->mkdir(rel);
    else if (find(p) || is_dir(p)) errno = EEXIST;
    else if (!parent_is_dir(p)) errno = ENOENT;
    else if (add(p, 1)) r = 0;
    UNLOCK();
    return r;
}

int mgfs_rmdir(const char *path) {
    char p[MG_FS_PATH];
    if (!normalize(path, p)) { errno = ENAMETOOLONG; return -1; }
    LOCK();
    int r = -1;
    const char *rel = ext_rel(p);
    if (rel) {
        r = s_be->rmdir(rel);
        goto out;
    }
    node *n = find(p);
    size_t k = strlen(p);
    if (!p[0]) { errno = EBUSY; goto out; }
    if (n && !n->dir) { errno = ENOTDIR; goto out; }
    if (!is_dir(p)) { errno = ENOENT; goto out; }
    for (node *c = s_nodes; c; c = c->next) {
        if (!c->gone && strncmp(c->path, p, k) == 0 && c->path[k] == '/') {
            errno = ENOTEMPTY; goto out;
        }
    }
    if (n) drop(n);
    r = 0;
out:
    UNLOCK();
    return r;
}

/* A listing: the names of what is directly in a directory, taken at open. */
struct mgfs_dir {
    char **names;
    unsigned char *types;    /* 1: a directory */
    size_t count, next, cap;            /* cap: for a listing of flash/ */
    struct dirent ent;
};

static int has_name(mgfs_dir_t *d, const char *s, size_t k) {
    for (size_t i = 0; i < d->count; i++)
        if (strlen(d->names[i]) == k && memcmp(d->names[i], s, k) == 0) return 1;
    return 0;
}

/* A name for a listing being made; it grows as needed. */
static void list_add(void *ctx, const char *name, int dir) {
    mgfs_dir_t *d = ctx;
    if (d->count == d->cap) {
        size_t cap = d->cap ? 2 * d->cap : 16;
        char **nn = realloc(d->names, cap * sizeof *nn);
        if (!nn) return;
        d->names = nn;
        unsigned char *nt = realloc(d->types, cap);
        if (!nt) return;
        d->types = nt;
        d->cap = cap;
    }
    char *copy = strdup(name);
    if (!copy) return;
    d->types[d->count] = (unsigned char)(dir != 0);
    d->names[d->count++] = copy;
}

static mgfs_dir_t *ext_opendir(const char *rel) {
    mgfs_dir_t *d = calloc(1, sizeof *d);
    if (!d) { errno = ENOMEM; return NULL; }
    if (s_be->list(rel, list_add, d)) {
        int e = errno;
        mgfs_closedir(d);
        errno = e;
        return NULL;
    }
    return d;
}

mgfs_dir_t *mgfs_opendir(const char *path) {
    char p[MG_FS_PATH];
    if (!normalize(path, p)) { errno = ENAMETOOLONG; return NULL; }
    LOCK();
    mgfs_dir_t *d = NULL;
    const char *rel = ext_rel(p);
    if (rel) {
        d = ext_opendir(rel);
        goto out;
    }
    node *self = find(p);
    if (self && !self->dir) { errno = ENOTDIR; goto out; }
    if (!is_dir(p)) { errno = ENOENT; goto out; }
    size_t total = 1;                      /* and flash/, in the root */
    for (node *n = s_nodes; n; n = n->next) total++;
    d = calloc(1, sizeof *d);
    if (!d || !(d->names = calloc(total + 1, sizeof *d->names)) ||
        !(d->types = calloc(total + 1, 1))) {
        if (d) { free(d->names); free(d); }
        d = NULL;
        errno = ENOMEM;
        goto out;
    }
    size_t k = strlen(p);
    for (node *n = s_nodes; n; n = n->next) {
        if (n->gone || n->hidden) continue;
        const char *rest;
        if (!k) rest = n->path;
        else if (strncmp(n->path, p, k) == 0 && n->path[k] == '/') rest = n->path + k + 1;
        else continue;
        const char *slash = strchr(rest, '/');
        size_t len = slash ? (size_t)(slash - rest) : strlen(rest);
        if (!len || has_name(d, rest, len)) continue;
        char *name = malloc(len + 1);
        if (!name) continue;
        memcpy(name, rest, len);
        name[len] = 0;
        d->types[d->count] = (slash || n->dir) ? 1 : 0;
        d->names[d->count++] = name;
    }
    char *fl = (!k && s_be && !has_name(d, MGFS_FLASH_DIR, sizeof MGFS_FLASH_DIR - 1))
               ? strdup(MGFS_FLASH_DIR) : NULL;
    if (fl) {
        d->types[d->count] = 1;
        d->names[d->count++] = fl;
    }
out:
    UNLOCK();
    return d;
}

struct dirent *mgfs_readdir(mgfs_dir_t *d) {
    if (d->next >= d->count) return NULL;
    memset(&d->ent, 0, sizeof d->ent);
    strncpy(d->ent.d_name, d->names[d->next], sizeof d->ent.d_name - 1);
#ifdef DT_DIR
    d->ent.d_type = d->types[d->next] ? DT_DIR : DT_REG;
#endif
    d->next++;
    return &d->ent;
}

int mgfs_closedir(mgfs_dir_t *d) {
    for (size_t i = 0; i < d->count; i++) free(d->names[i]);
    free(d->names);
    free(d->types);
    free(d);
    return 0;
}

/* ---- what the build embedded, and stdin --------------------------------- */

static void seed(const char *path, const uint8_t *data, size_t len, int hidden) {
    char p[MG_FS_PATH];
    if (!normalize(path, p) || !p[0]) return;
    node *n = find(p);
    if (!n && !(n = add(p, 0))) return;
    n->ro = data;
    n->len = len;
    n->hidden = (uint8_t)hidden;
}

int mgfs_init(void) {
    for (int i = 0; i < mg_fs_image_count; i++)
        seed(mg_fs_image[i].path, mg_fs_image[i].data, mg_fs_image[i].len, 0);
    if (mg_fs_stdin) seed(STDIN_NAME, mg_fs_stdin, mg_fs_stdin_len, 1);
    return mg_fs_image_count;
}

/* After the platform mounted the tree: stdin from the embedded copy. */
void mgfs_attach_stdin(void) {
    if (mg_fs_stdin && !freopen(MG_FS_PREFIX "/" STDIN_NAME, "r", stdin))
        fputs("[microgoose] could not attach the embedded stdin\n", stdout);
}

/* ---- what mg_prefix.h points the runtime at ------------------------------ */

/* Every path but /dev/... goes to the tree, as /mg/<path> (where the ESP-IDF
   VFS has it mounted; the bare-metal syscalls take the same spelling). */
static const char *route(const char *path, char *buf) {
    if (strncmp(path, "/dev/", 5) == 0) return path;
    if (strncmp(path, MG_FS_PREFIX, 3) == 0 && (path[3] == 0 || path[3] == '/')) return path;
    size_t k = strlen(path);
    if (k + 5 > MG_FS_PATH + 4) { errno = ENAMETOOLONG; return NULL; }
    memcpy(buf, MG_FS_PREFIX "/", 4);
    memcpy(buf + 4, path, k + 1);
    return buf;
}

#define ROUTE(var, path, fail)                       \
    char var##_buf[MG_FS_PATH + 8];                  \
    const char *var = route(path, var##_buf);        \
    if (!var) return fail

FILE *mg_fopen(const char *path, const char *mode) {
    ROUTE(p, path, NULL);
    return fopen(p, mode);
}

int mg_open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    int mode = (flags & O_CREAT) ? va_arg(ap, int) : 0;
    va_end(ap);
    ROUTE(p, path, -1);
    return open(p, flags, mode);
}

#ifdef MG_BAREMETAL
/* No VFS: the path calls go straight to the tree. */
int mg_stat(const char *path, struct stat *st) { ROUTE(p, path, -1); return mgfs_stat(p, st); }
int mg_rename(const char *a, const char *b) {
    ROUTE(p, a, -1);
    ROUTE(q, b, -1);
    return mgfs_rename(p, q);
}
int mg_unlink(const char *path) { ROUTE(p, path, -1); return mgfs_unlink(p); }
int mg_mkdir(const char *path, mode_t m) { (void)m; ROUTE(p, path, -1); return mgfs_mkdir(p); }
int mg_rmdir(const char *path) { ROUTE(p, path, -1); return mgfs_rmdir(p); }
DIR *mg_opendir(const char *path) { ROUTE(p, path, NULL); return (DIR *)mgfs_opendir(p); }
struct dirent *readdir(DIR *d) { return mgfs_readdir((mgfs_dir_t *)d); }
int closedir(DIR *d) { return mgfs_closedir((mgfs_dir_t *)d); }
#else
int mg_stat(const char *path, struct stat *st) { ROUTE(p, path, -1); return stat(p, st); }
int mg_rename(const char *a, const char *b) {
    ROUTE(p, a, -1);
    ROUTE(q, b, -1);
    return rename(p, q);
}
int mg_unlink(const char *path) { ROUTE(p, path, -1); return unlink(p); }
int mg_mkdir(const char *path, mode_t m) { ROUTE(p, path, -1); return mkdir(p, m); }
int mg_rmdir(const char *path) { ROUTE(p, path, -1); return rmdir(p); }
DIR *mg_opendir(const char *path) { ROUTE(p, path, NULL); return opendir(p); }
#endif

/* The tree has no permissions to change. */
int mg_fchmod(int fd, mode_t mode) { (void)fd; (void)mode; return 0; }
