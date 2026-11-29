// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: SFTP (version 3, draft-ietf-secsh-filexfer-02, the one
   OpenSSH speaks) over the board's file tree; see mg_ssh.h.

   `/` is the root of the tree the Goose program sees, so a file put at
   /data/x.txt is read_file("data/x.txt") to the program.

   Memory stays small: the server announces OpenSSH's limits@openssh.com
   (requests and replies of max_io bytes of data at most), and answers a
   request only when there is room for its reply. Requests wait in `in`
   until then, and the client gets more window only as they are answered. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>

#include "mg_ssh.h"
#include "mg_fs.h"

/* Sizes follow the channel's window (W): data per READ or WRITE, max_io,
   is W/2 up to 8192; the largest request taken is max_io + 1024; `in`
   holds W + 4 (all the client may send unanswered); a reply is at most
   max_io + 64, or a READDIR batch of OUT_SLACK less than `out`. */
#define MAX_IO_TOP 8192
#define OUT_SLACK 1024
#define HANDLES 8

enum {
    FXP_INIT = 1, FXP_VERSION, FXP_OPEN, FXP_CLOSE, FXP_READ, FXP_WRITE, FXP_LSTAT, FXP_FSTAT,
    FXP_SETSTAT, FXP_FSETSTAT, FXP_OPENDIR, FXP_READDIR, FXP_REMOVE, FXP_MKDIR, FXP_RMDIR,
    FXP_REALPATH, FXP_STAT, FXP_RENAME, FXP_READLINK, FXP_SYMLINK,
    FXP_STATUS = 101, FXP_HANDLE, FXP_DATA, FXP_NAME, FXP_ATTRS,
    FXP_EXTENDED = 200, FXP_EXTENDED_REPLY,
};
enum { FX_OK, FX_EOF, FX_NO_SUCH_FILE, FX_PERMISSION_DENIED, FX_FAILURE, FX_BAD_MESSAGE,
       FX_OP_UNSUPPORTED = 8 };
enum { A_SIZE = 1, A_UIDGID = 2, A_PERMISSIONS = 4, A_ACMODTIME = 8, A_EXTENDED = 0x80000000u };
enum { PF_READ = 1, PF_WRITE = 2, PF_APPEND = 4, PF_CREAT = 8, PF_TRUNC = 0x10, PF_EXCL = 0x20 };

typedef struct {
    int used, is_dir, fd;
    mgfs_dir_t *dir;
    char path[MG_FS_PATH];
} handle_t;

typedef struct {
    mg_ssh_chan *ch;
    uint8_t *in;
    size_t in_len;
    size_t skip;                           /* bytes left of a request too big to take */
    size_t in_cap, max_io, max_req, out_cap;
    handle_t h[HANDLES];
    uint8_t *out;                          /* out_cap: any one reply */
} sftp_t;

/* ---- encoding ---- */
typedef struct {
    uint8_t *p;
    size_t len, cap;
} ob;
static void o_bytes(ob *b, const void *d, size_t n) {
    if (b->len + n > b->cap) n = 0;        /* cannot happen: replies are sized to fit */
    memcpy(b->p + b->len, d, n);
    b->len += n;
}
static void o_u8(ob *b, uint8_t v) { o_bytes(b, &v, 1); }
static void o_u32(ob *b, uint32_t v) {
    uint8_t x[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    o_bytes(b, x, 4);
}
static void o_u64(ob *b, uint64_t v) {
    o_u32(b, (uint32_t)(v >> 32));
    o_u32(b, (uint32_t)v);
}
static void o_str(ob *b, const void *d, size_t n) {
    o_u32(b, (uint32_t)n);
    o_bytes(b, d, n);
}
static void o_cstr(ob *b, const char *s) { o_str(b, s, strlen(s)); }

typedef struct {
    const uint8_t *p;
    size_t len, at;
    int err;
} ib;
static const uint8_t *i_bytes(ib *r, size_t n) {
    if (r->err || r->len - r->at < n) {
        r->err = 1;
        return NULL;
    }
    r->at += n;
    return r->p + r->at - n;
}
static uint32_t i_u32(ib *r) {
    const uint8_t *p = i_bytes(r, 4);
    return p ? (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3] : 0;
}
static uint64_t i_u64(ib *r) {
    uint64_t hi = i_u32(r);
    return hi << 32 | i_u32(r);
}
static const uint8_t *i_str(ib *r, size_t *n) {
    *n = i_u32(r);
    const uint8_t *p = i_bytes(r, *n);
    if (!p) *n = 0;
    return p;
}
static void i_attrs(ib *r) {                /* read past ATTRS; what they say is ignored */
    uint32_t f = i_u32(r);
    if (f & A_SIZE) i_u64(r);
    if (f & A_UIDGID) i_u64(r);
    if (f & A_PERMISSIONS) i_u32(r);
    if (f & A_ACMODTIME) i_u64(r);
    if (f & A_EXTENDED) {
        uint32_t k = i_u32(r);
        for (uint32_t j = 0; j < k && !r->err; j++) {
            size_t n;
            i_str(r, &n);
            i_str(r, &n);
        }
    }
}

/* An SFTP path as a path in the tree: "/a/./b/../c" -> "a/c", "/" -> "".
   0 if it does not fit. Paths climbing above / stay at /. */
static int tree_path(const uint8_t *p, size_t n, char out[MG_FS_PATH]) {
    size_t o = 0, i = 0;
    while (i < n) {
        while (i < n && p[i] == '/') i++;
        size_t s = i;
        while (i < n && p[i] != '/') i++;
        size_t k = i - s;
        if (!k || (k == 1 && p[s] == '.')) continue;
        if (k == 2 && p[s] == '.' && p[s + 1] == '.') {
            while (o && out[o - 1] != '/') o--;
            if (o) o--;
            continue;
        }
        if (memchr(p + s, 0, k)) return 0;
        if (o + (o ? 1 : 0) + k >= MG_FS_PATH) return 0;
        if (o) out[o++] = '/';
        memcpy(out + o, p + s, k);
        o += k;
    }
    out[o] = 0;
    return 1;
}

/* ---- replies ---- */
static void reply(sftp_t *s, ob *b) {
    uint8_t *p = b->p - 4;                  /* the length goes in front */
    size_t n = b->len;
    p[0] = (uint8_t)(n >> 24);
    p[1] = (uint8_t)(n >> 16);
    p[2] = (uint8_t)(n >> 8);
    p[3] = (uint8_t)n;
    mg_ssh_out(s->ch, p, n + 4);           /* fits: we waited for the room */
}
static ob begin(sftp_t *s, uint8_t type, uint32_t id) {
    ob b = { s->out + 4, 0, s->out_cap - 4 };
    o_u8(&b, type);
    if (type != FXP_VERSION) o_u32(&b, id);
    return b;
}
static void status(sftp_t *s, uint32_t id, uint32_t code, const char *msg) {
    ob b = begin(s, FXP_STATUS, id);
    o_u32(&b, code);
    o_cstr(&b, msg);
    o_cstr(&b, "");
    reply(s, &b);
}
static void status_errno(sftp_t *s, uint32_t id) {
    int e = errno;
    uint32_t code = e == ENOENT || e == ENOTDIR ? FX_NO_SUCH_FILE
                    : e == EACCES || e == EPERM ? FX_PERMISSION_DENIED
                                                : FX_FAILURE;
    status(s, id, code, strerror(e));
}
static void o_attrs(ob *b, const struct stat *st) {
    o_u32(b, A_SIZE | A_UIDGID | A_PERMISSIONS | A_ACMODTIME);
    o_u64(b, S_ISDIR(st->st_mode) ? 0 : (uint64_t)st->st_size);
    o_u32(b, 0);
    o_u32(b, 0);
    o_u32(b, S_ISDIR(st->st_mode) ? 040755 : 0100644);
    o_u32(b, (uint32_t)st->st_mtime);
    o_u32(b, (uint32_t)st->st_mtime);
}
static void o_longname(ob *b, const char *name, const struct stat *st) {
    char l[MG_FS_PATH + 64];
    snprintf(l, sizeof l, "%s 1 0 0 %10lu Jan  1  1970 %s",
             S_ISDIR(st->st_mode) ? "drwxr-xr-x" : "-rw-r--r--",
             S_ISDIR(st->st_mode) ? 0UL : (unsigned long)st->st_size, name);
    o_cstr(b, l);
}

static handle_t *handle_of(sftp_t *s, ib *r) {
    size_t n;
    const uint8_t *p = i_str(r, &n);
    if (!p || n != 4) return NULL;
    uint32_t k = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    return k < HANDLES && s->h[k].used ? &s->h[k] : NULL;
}
static handle_t *new_handle(sftp_t *s) {
    for (int k = 0; k < HANDLES; k++)
        if (!s->h[k].used) {
            memset(&s->h[k], 0, sizeof s->h[k]);
            s->h[k].used = 1;
            s->h[k].fd = -1;
            return &s->h[k];
        }
    return NULL;
}
static void send_handle(sftp_t *s, uint32_t id, handle_t *h) {
    ob b = begin(s, FXP_HANDLE, id);
    uint32_t k = (uint32_t)(h - s->h);
    uint8_t x[4] = { 0, 0, 0, (uint8_t)k };
    o_str(&b, x, 4);
    reply(s, &b);
}
static void close_handle(handle_t *h) {
    if (h->is_dir && h->dir) mgfs_closedir(h->dir);
    if (!h->is_dir && h->fd >= 0) mgfs_close(h->fd);
    h->used = 0;
}

/* ---- requests ---- */
static void on_open(sftp_t *s, uint32_t id, ib *r) {
    size_t n;
    const uint8_t *p = i_str(r, &n);
    uint32_t pf = i_u32(r);
    i_attrs(r);
    char path[MG_FS_PATH];
    if (r->err || !tree_path(p, n, path)) {
        status(s, id, FX_BAD_MESSAGE, "bad request");
        return;
    }
    int fl = (pf & PF_READ) && (pf & PF_WRITE) ? O_RDWR : (pf & PF_WRITE) ? O_WRONLY : O_RDONLY;
    if (pf & PF_APPEND) fl |= O_APPEND;
    if (pf & PF_CREAT) fl |= O_CREAT;
    if (pf & PF_TRUNC) fl |= O_TRUNC;
    if (pf & PF_EXCL) fl |= O_EXCL;
    handle_t *h = new_handle(s);
    if (!h) {
        status(s, id, FX_FAILURE, "too many open files");
        return;
    }
    h->fd = mgfs_open(path, fl);
    if (h->fd < 0) {
        status_errno(s, id);
        h->used = 0;
        return;
    }
    send_handle(s, id, h);
}

static void on_opendir(sftp_t *s, uint32_t id, ib *r) {
    size_t n;
    const uint8_t *p = i_str(r, &n);
    char path[MG_FS_PATH];
    if (r->err || !tree_path(p, n, path)) {
        status(s, id, FX_BAD_MESSAGE, "bad request");
        return;
    }
    handle_t *h = new_handle(s);
    if (!h) {
        status(s, id, FX_FAILURE, "too many open folders");
        return;
    }
    h->is_dir = 1;
    snprintf(h->path, sizeof h->path, "%s", path);
    h->dir = mgfs_opendir(path);
    if (!h->dir) {
        status_errno(s, id);
        h->used = 0;
        return;
    }
    send_handle(s, id, h);
}

static void on_readdir(sftp_t *s, uint32_t id, handle_t *h) {
    ob b = begin(s, FXP_NAME, id);
    size_t count_at = b.len;
    o_u32(&b, 0);
    uint32_t count = 0;
    while (count < 32 && b.len + OUT_SLACK < b.cap) {   /* an entry takes < OUT_SLACK */
        struct dirent *e = mgfs_readdir(h->dir);
        if (!e) break;
        char full[MG_FS_PATH];
        struct stat st;
        if (snprintf(full, sizeof full, "%s%s%s", h->path, h->path[0] ? "/" : "", e->d_name) >=
                (int)sizeof full ||
            mgfs_stat(full, &st))
            continue;
        o_cstr(&b, e->d_name);
        o_longname(&b, e->d_name, &st);
        o_attrs(&b, &st);
        count++;
    }
    if (!count) {
        status(s, id, FX_EOF, "end of folder");
        return;
    }
    uint8_t *c = b.p + count_at;
    c[0] = (uint8_t)(count >> 24);
    c[1] = (uint8_t)(count >> 16);
    c[2] = (uint8_t)(count >> 8);
    c[3] = (uint8_t)count;
    reply(s, &b);
}

static void on_path(sftp_t *s, uint8_t type, uint32_t id, ib *r) {
    size_t n;
    const uint8_t *p = i_str(r, &n);
    char path[MG_FS_PATH];
    if (!p && type != FXP_REALPATH) r->err = 1;
    if (r->err || !tree_path(p ? p : (const uint8_t *)"", n, path)) {
        status(s, id, FX_BAD_MESSAGE, "bad request");
        return;
    }
    struct stat st;
    switch (type) {
    case FXP_REALPATH: {
        ob b = begin(s, FXP_NAME, id);
        o_u32(&b, 1);
        char full[MG_FS_PATH + 1];
        snprintf(full, sizeof full, "/%s", path);
        o_cstr(&b, full);
        o_cstr(&b, full);
        o_u32(&b, 0);
        reply(s, &b);
        return;
    }
    case FXP_STAT:
    case FXP_LSTAT:
        if (path[0] == 0) {                  /* the root is always a folder */
            memset(&st, 0, sizeof st);
            st.st_mode = S_IFDIR;
        } else if (mgfs_stat(path, &st)) {
            status_errno(s, id);
            return;
        }
        {
            ob b = begin(s, FXP_ATTRS, id);
            o_attrs(&b, &st);
            reply(s, &b);
        }
        return;
    case FXP_REMOVE:
        if (mgfs_unlink(path)) status_errno(s, id);
        else status(s, id, FX_OK, "");
        return;
    case FXP_MKDIR:
        i_attrs(r);
        if (mgfs_mkdir(path)) status_errno(s, id);
        else status(s, id, FX_OK, "");
        return;
    case FXP_RMDIR:
        if (mgfs_rmdir(path)) status_errno(s, id);
        else status(s, id, FX_OK, "");
        return;
    case FXP_SETSTAT:
        status(s, id, FX_OK, "");           /* no owners, modes or times to set */
        return;
    case FXP_RENAME: {
        size_t n2;
        const uint8_t *p2 = i_str(r, &n2);
        char to[MG_FS_PATH];
        if (r->err || !tree_path(p2, n2, to)) {
            status(s, id, FX_BAD_MESSAGE, "bad request");
            return;
        }
        if (mgfs_stat(to, &st) == 0) {      /* SFTP's rename does not replace */
            status(s, id, FX_FAILURE, "the target exists");
            return;
        }
        if (mgfs_rename(path, to)) status_errno(s, id);
        else status(s, id, FX_OK, "");
        return;
    }
    }
}

static void on_extended(sftp_t *s, uint32_t id, ib *r) {
    size_t n;
    const uint8_t *name = i_str(r, &n);
    if (name && n == 18 && !memcmp(name, "limits@openssh.com", 18)) {
        ob b = begin(s, FXP_EXTENDED_REPLY, id);
        o_u64(&b, s->max_req);
        o_u64(&b, s->max_io);
        o_u64(&b, s->max_io);
        o_u64(&b, HANDLES);
        reply(s, &b);
        return;
    }
    status(s, id, FX_OP_UNSUPPORTED, "not supported");
}

/* One complete request (its 4-byte length is gone). */
static void handle_request(sftp_t *s, const uint8_t *p, size_t n) {
    ib r = { p, n, 0, 0 };
    const uint8_t *tp = i_bytes(&r, 1);
    uint8_t type = tp ? *tp : 0;
    if (type == FXP_INIT) {
        ob b = begin(s, FXP_VERSION, 0);
        o_u32(&b, 3);
        o_cstr(&b, "limits@openssh.com");
        o_cstr(&b, "1");
        reply(s, &b);
        return;
    }
    uint32_t id = i_u32(&r);
    if (r.err) return;
    handle_t *h;
    switch (type) {
    case FXP_OPEN:
        on_open(s, id, &r);
        return;
    case FXP_OPENDIR:
        on_opendir(s, id, &r);
        return;
    case FXP_CLOSE:
        if ((h = handle_of(s, &r))) {
            close_handle(h);
            status(s, id, FX_OK, "");
        } else {
            status(s, id, FX_FAILURE, "no such handle");
        }
        return;
    case FXP_READ: {
        h = handle_of(s, &r);
        uint64_t off = i_u64(&r);
        uint32_t len = i_u32(&r);
        if (!h || h->is_dir || r.err) {
            status(s, id, FX_FAILURE, "no such handle");
            return;
        }
        if (len > s->max_io) len = (uint32_t)s->max_io;
        ob b = begin(s, FXP_DATA, id);
        size_t at = b.len;
        o_u32(&b, 0);
        ssize_t got = -1;
        if (mgfs_lseek(h->fd, (off_t)off, SEEK_SET) >= 0) got = mgfs_read(h->fd, b.p + b.len, len);
        if (got < 0) {
            status_errno(s, id);
            return;
        }
        if (got == 0) {
            status(s, id, FX_EOF, "end of file");
            return;
        }
        b.len += (size_t)got;
        uint8_t *c = b.p + at;
        c[0] = (uint8_t)((size_t)got >> 24);
        c[1] = (uint8_t)((size_t)got >> 16);
        c[2] = (uint8_t)((size_t)got >> 8);
        c[3] = (uint8_t)got;
        reply(s, &b);
        return;
    }
    case FXP_WRITE: {
        h = handle_of(s, &r);
        uint64_t off = i_u64(&r);
        size_t dn;
        const uint8_t *d = i_str(&r, &dn);
        if (!h || h->is_dir || r.err) {
            status(s, id, FX_FAILURE, "no such handle");
            return;
        }
        if (mgfs_lseek(h->fd, (off_t)off, SEEK_SET) < 0 ||
            mgfs_write(h->fd, d, dn) != (ssize_t)dn) {
            if (!errno) errno = ENOSPC;
            status_errno(s, id);
            return;
        }
        status(s, id, FX_OK, "");
        return;
    }
    case FXP_FSTAT: {
        h = handle_of(s, &r);
        struct stat st;
        if (!h || (h->is_dir ? mgfs_stat(h->path, &st) : mgfs_fstat(h->fd, &st))) {
            status(s, id, FX_FAILURE, "no such handle");
            return;
        }
        ob b = begin(s, FXP_ATTRS, id);
        o_attrs(&b, &st);
        reply(s, &b);
        return;
    }
    case FXP_FSETSTAT:
        status(s, id, handle_of(s, &r) ? FX_OK : FX_FAILURE, "");
        return;
    case FXP_READDIR:
        h = handle_of(s, &r);
        if (!h || !h->is_dir) status(s, id, FX_FAILURE, "no such handle");
        else on_readdir(s, id, h);
        return;
    case FXP_REALPATH:
    case FXP_STAT:
    case FXP_LSTAT:
    case FXP_REMOVE:
    case FXP_MKDIR:
    case FXP_RMDIR:
    case FXP_SETSTAT:
    case FXP_RENAME:
        on_path(s, type, id, &r);
        return;
    case FXP_EXTENDED:
        on_extended(s, id, &r);
        return;
    default:
        status(s, id, FX_OP_UNSUPPORTED, "not supported on this board");
        return;
    }
}

/* Answer the requests that are in, while there is room for the replies. */
static void work(sftp_t *s) {
    size_t at = 0;
    while (s->in_len - at >= 4 && mg_ssh_out_room(s->ch) >= s->out_cap) {
        const uint8_t *p = s->in + at;
        size_t n = (size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3];
        if (n > s->max_req) {                /* too big: refuse it, and skip it as it comes */
            if (s->in_len - at < 9) break;
            uint32_t id = (uint32_t)p[5] << 24 | (uint32_t)p[6] << 16 | (uint32_t)p[7] << 8 | p[8];
            status(s, id, FX_FAILURE, "request too big for this board");
            size_t have = s->in_len - at - 4;
            size_t k = have < n ? have : n;
            mg_ssh_consumed(s->ch, 4 + k);
            at += 4 + k;
            s->skip = n - k;
            break;
        }
        if (s->in_len - at - 4 < n) break;
        handle_request(s, p + 4, n);
        mg_ssh_consumed(s->ch, 4 + n);
        at += 4 + n;
    }
    memmove(s->in, s->in + at, s->in_len - at);
    s->in_len -= at;
}

static void *app_start(mg_ssh_chan *ch, const char *command, int pty) {
    (void)command;
    (void)pty;
    sftp_t *s = mg_ssh_calloc(1, sizeof *s);
    if (!s) return NULL;
    size_t w = mg_ssh_window(ch);
    s->max_io = w / 2 < MAX_IO_TOP ? w / 2 : MAX_IO_TOP;
    s->max_req = s->max_io + 1024;
    s->in_cap = w + 4;
    s->out_cap = s->max_io + 64 + OUT_SLACK;
    if (s->out_cap > w) s->out_cap = w;    /* a window under 4 KB is too small to be useful */
    s->in = mg_ssh_malloc(s->in_cap);
    s->out = mg_ssh_malloc(s->out_cap);
    if (!s->in || !s->out) {
        free(s->in);
        free(s->out);
        free(s);
        return NULL;
    }
    s->ch = ch;
    return s;
}

static void app_input(void *st, const uint8_t *d, size_t len) {
    sftp_t *s = st;
    while (len) {
        if (s->skip) {
            size_t k = len < s->skip ? len : s->skip;
            s->skip -= k;
            mg_ssh_consumed(s->ch, k);
            d += k;
            len -= k;
            continue;
        }
        size_t room = s->in_cap - s->in_len;
        size_t k = len < room ? len : room;
        memcpy(s->in + s->in_len, d, k);
        s->in_len += k;
        d += k;
        len -= k;
        work(s);
        if (k == 0 && s->in_len == s->in_cap) {
            /* Full and nothing could be answered: the window keeps this from
               happening, so the client is not following it. */
            mg_ssh_exit(s->ch, 1);
            return;
        }
    }
}

static void app_eof(void *st) {
    sftp_t *s = st;
    mg_ssh_exit(s->ch, 0);
}

static void app_tick(void *st) { work(st); }

static void app_end(void *st) {
    sftp_t *s = st;
    for (int k = 0; k < HANDLES; k++)
        if (s->h[k].used) close_handle(&s->h[k]);
    free(s->in);
    free(s->out);
    free(s);
}

const mg_ssh_app mg_sftp_app = { app_start, app_input, app_eof, app_tick, app_end };
