// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the shell an SSH login gets (see mg_ssh.h).

   `ssh board` gives a prompt with a few commands; `ssh board CMD` runs one
   and exits with its status. Files are the board's file tree, the same one
   the Goose program's read_file and write_file see. `log` shows the
   console (from boot, as the network console does) and follows it.

   With a terminal (a pty) the shell echoes and edits the line itself and
   ends lines with CR LF; without one it reads plain lines. Long output
   (cat, log) is produced as fast as the client takes it, never all at once. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>

#include "mg_ssh.h"
#include "mg_fs.h"

#define LINE_MAX_ 255
#define PENDING_MAX (32 * 1024)

enum { JOB_NONE, JOB_CAT, JOB_LOG };

typedef struct {
    mg_ssh_chan *ch;
    const mg_ssh_services *sv;
    int pty, oneshot, esc, status, exit_when_flushed, eof;
    char line[LINE_MAX_ + 1];
    size_t n;
    char *pend;                   /* output not yet queued */
    size_t pend_len;
    int job, fd;
    uint32_t log_pos;
    uint8_t inq[1024];            /* typed while a command ran: for after it */
    size_t inq_len;
    uint8_t last;                 /* the byte before, for CR LF */
} shell_t;

static void flush(shell_t *s) {
    if (!s->pend_len) return;
    size_t k = mg_ssh_out(s->ch, s->pend, s->pend_len);
    memmove(s->pend, s->pend + k, s->pend_len - k);
    s->pend_len -= k;
}

/* Output, with CR LF line ends for a terminal. */
static void put(shell_t *s, const char *t, size_t n) {
    size_t want = s->pend_len + 2 * n;
    if (want > PENDING_MAX) return;              /* the client is not reading: drop it */
    char *g = mg_ssh_realloc(s->pend, want ? want : 1);
    if (!g) return;
    s->pend = g;
    for (size_t i = 0; i < n; i++) {
        if (s->pty && t[i] == '\n' && (i == 0 || t[i - 1] != '\r')) s->pend[s->pend_len++] = '\r';
        s->pend[s->pend_len++] = t[i];
    }
    flush(s);
}
static void puts_(shell_t *s, const char *t) { put(s, t, strlen(t)); }
static void putf(shell_t *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void putf(shell_t *s, const char *fmt, ...) {
    char b[320];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    if (n > 0) put(s, b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1);
}

static void prompt(shell_t *s) {
    if (s->pty) puts_(s, "microgoose> ");
}

/* The command ended: show the prompt, or (one command) exit. A shell whose
   input ended exits from tick, once the lines queued up have run. */
static void done(shell_t *s, int status) {
    s->status = status;
    if (s->oneshot) s->exit_when_flushed = 1;
    else prompt(s);
}

/* ---- commands ---- */
static void info_line(void *ctx, const char *text) {
    shell_t *s = ctx;
    putf(s, "%s\n", text);
}

static int cmd_ls(shell_t *s, const char *path) {
    mgfs_dir_t *d = mgfs_opendir(path);
    if (!d) {
        putf(s, "ls: %s: %s\n", path[0] ? path : "/", strerror(errno));
        return 1;
    }
    struct dirent *e;
    while ((e = mgfs_readdir(d))) {
        char full[MG_FS_PATH];
        if (snprintf(full, sizeof full, "%s%s%s", path, path[0] ? "/" : "", e->d_name) >=
            (int)sizeof full)
            continue;                                 /* a path too long for the tree */
        struct stat st;
        if (mgfs_stat(full, &st) == 0 && S_ISDIR(st.st_mode)) putf(s, "%10s  %s/\n", "", e->d_name);
        else putf(s, "%10ld  %s\n", mgfs_stat(full, &st) == 0 ? (long)st.st_size : 0L, e->d_name);
    }
    mgfs_closedir(d);
    return 0;
}

static int fail(shell_t *s, const char *what, const char *path) {
    putf(s, "%s: %s: %s\n", what, path, strerror(errno));
    return 1;
}

static void help(shell_t *s) {
    puts_(s, "commands:\n"
             "  ls [DIR]        list a folder of the board's files\n"
             "  cat FILE        show a file\n"
             "  rm FILE         delete a file\n"
             "  mkdir DIR       make a folder\n"
             "  rmdir DIR       delete an empty folder\n"
             "  mv FROM TO      rename\n"
             "  info            what the board runs\n"
             "  log             the console since boot, then as it comes (Ctrl-C stops)\n"
             "  restart         restart the board\n"
             "  exit            log out\n"
             "files are the ones the program's read_file sees; copy them with sftp\n");
}

/* Split on spaces; "double quotes" keep spaces. Up to 4 words. */
static int words(char *line, char *w[4]) {
    int n = 0;
    char *p = line;
    while (*p && n < 4) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            w[n++] = ++p;
            while (*p && *p != '"') p++;
        } else {
            w[n++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
        }
        if (*p) *p++ = 0;
    }
    return n;
}

static void run(shell_t *s, char *line) {
    char *w[4] = { 0 };
    int n = words(line, w);
    if (!n) {
        done(s, 0);
        return;
    }
    const char *a = n > 1 ? w[1] : "", *b = n > 2 ? w[2] : "";
    const char *c = w[0];
    int st = 0;
    if (!strcmp(c, "help") || !strcmp(c, "?")) {
        help(s);
    } else if (!strcmp(c, "ls")) {
        st = cmd_ls(s, a);
    } else if (!strcmp(c, "cat") && a[0]) {
        s->fd = mgfs_open(a, O_RDONLY);
        if (s->fd < 0) {
            st = fail(s, "cat", a);
        } else {
            s->job = JOB_CAT;
            return;                          /* tick streams it */
        }
    } else if (!strcmp(c, "rm") && a[0]) {
        if (mgfs_unlink(a)) st = fail(s, "rm", a);
    } else if (!strcmp(c, "mkdir") && a[0]) {
        if (mgfs_mkdir(a)) st = fail(s, "mkdir", a);
    } else if (!strcmp(c, "rmdir") && a[0]) {
        if (mgfs_rmdir(a)) st = fail(s, "rmdir", a);
    } else if (!strcmp(c, "mv") && a[0] && b[0]) {
        if (mgfs_rename(a, b)) st = fail(s, "mv", a);
    } else if (!strcmp(c, "info")) {
        if (s->sv->info) s->sv->info(info_line, s);
    } else if (!strcmp(c, "log")) {
        if (!s->sv->console) {
            puts_(s, "log: no console on this board\n");
            st = 1;
        } else {
            s->log_pos = s->sv->console_start ? s->sv->console_start() : 0;
            s->job = JOB_LOG;
            return;
        }
    } else if (!strcmp(c, "restart")) {
        if (s->sv->restart) {
            puts_(s, "restarting\n");
            s->sv->restart();
            s->oneshot = 1;
        } else {
            puts_(s, "restart: not here\n");
            st = 1;
        }
    } else if (!strcmp(c, "exit") || !strcmp(c, "logout") || !strcmp(c, "quit")) {
        s->oneshot = 1;
        st = s->status;
    } else {
        putf(s, "%s: no such command (try help)\n", c);
        st = 127;
    }
    done(s, st);
}

static void stop_job(shell_t *s) {
    if (s->job == JOB_CAT) mgfs_close(s->fd);
    s->job = JOB_NONE;
}

/* ---- the app ---- */
static void *app_start(mg_ssh_chan *ch, const char *command, int pty) {
    shell_t *s = mg_ssh_calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ch = ch;
    s->sv = mg_ssh_services_of(ch);
    s->pty = pty;
    s->fd = -1;
    if (command) {
        s->oneshot = 1;
        snprintf(s->line, sizeof s->line, "%s", command);
        run(s, s->line);
        s->line[0] = 0;
    } else {
        if (pty) puts_(s, "MicroGoose on this board. Type help for the commands.\n");
        prompt(s);
    }
    return s;
}

/* One byte of input, with no command running. */
static void feed(shell_t *s, uint8_t k) {
    uint8_t prev = s->last;
    s->last = k;
    if (s->oneshot || s->exit_when_flushed) return;
    if (s->esc) {                             /* skip arrow keys and the like: ESC [ ... letter */
        if (s->esc == 1 && k == '[') s->esc = 2;
        else if (s->esc == 2 && (k < 0x40 || k > 0x7e)) return;
        else s->esc = 0;
        return;
    }
    if (k == 27 && s->pty) {
        s->esc = 1;
    } else if (k == '\r' || k == '\n') {
        if (k == '\n' && prev == '\r') return;  /* CR LF is one line end */
        if (s->pty) puts_(s, "\n");
        s->line[s->n] = 0;
        s->n = 0;
        run(s, s->line);
    } else if (k == 127 || k == 8) {
        if (s->n) {
            s->n--;
            if (s->pty) puts_(s, "\b \b");
        }
    } else if (k == 3) {
        s->n = 0;
        if (s->pty) puts_(s, "^C\n");
        prompt(s);
    } else if (k == 4 && s->n == 0) {
        s->oneshot = 1;
        if (s->pty) puts_(s, "\n");
        s->exit_when_flushed = 1;
    } else if (k == 21) {
        while (s->n) {
            s->n--;
            if (s->pty) puts_(s, "\b \b");
        }
    } else if (k >= 32 && k < 127 && s->n < LINE_MAX_) {
        s->line[s->n++] = (char)k;
        if (s->pty) {
            char c = (char)k;
            put(s, &c, 1);
        }
    }
}

static void app_input(void *st, const uint8_t *d, size_t len) {
    shell_t *s = st;
    mg_ssh_consumed(s->ch, len);
    for (size_t i = 0; i < len; i++) {
        uint8_t k = d[i];
        if (s->job && k == 3) {               /* Ctrl-C stops a running command at once */
            stop_job(s);
            s->inq_len = 0;
            if (s->pty) puts_(s, "^C\n");
            done(s, 130);
        } else if (s->job || s->inq_len) {     /* the rest waits its turn, in order */
            if (s->inq_len < sizeof s->inq) s->inq[s->inq_len++] = k;
        } else {
            feed(s, k);
        }
    }
}

static void app_eof(void *st) {
    shell_t *s = st;
    s->eof = 1;
}

static void app_tick(void *st) {
    shell_t *s = st;
    flush(s);
    if (s->pend_len) return;
    if (s->job) {
        if (mg_ssh_out_room(s->ch) < 1024) return;
        char buf[1024];
        size_t want = s->pty ? sizeof buf / 2 : sizeof buf;   /* CR LF may double it */
        if (s->job == JOB_CAT) {
            ssize_t n = mgfs_read(s->fd, buf, want);
            if (n > 0) {
                put(s, buf, (size_t)n);
            } else {
                stop_job(s);
                done(s, n < 0);
            }
        } else {
            size_t n = s->sv->console(&s->log_pos, buf, want);
            if (n) put(s, buf, n);
        }
        return;
    }
    size_t used = 0;                          /* what came in while the last command ran */
    while (used < s->inq_len && !s->job) feed(s, s->inq[used++]);
    memmove(s->inq, s->inq + used, s->inq_len - used);
    s->inq_len -= used;
    if (s->job || s->inq_len) return;
    if (s->eof && !s->oneshot && !s->exit_when_flushed) {   /* input over: finish, then exit */
        if (s->n) {                           /* a last line without its line end */
            s->line[s->n] = 0;
            s->n = 0;
            run(s, s->line);
            if (s->job) return;
        }
        s->exit_when_flushed = 1;
    }
    if (s->exit_when_flushed && !s->pend_len) mg_ssh_exit(s->ch, s->status);
}

static void app_end(void *st) {
    shell_t *s = st;
    stop_job(s);
    free(s->pend);
    free(s);
}

const mg_ssh_app mg_ssh_shell_app = { app_start, app_input, app_eof, app_tick, app_end };
