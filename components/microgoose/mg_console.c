// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the console over the network. Everything the board prints
   (stdout, stderr, ESP-IDF's log) still goes to the UART, and also into a
   ring buffer that TCP clients on port MG_CONSOLE_PORT read: a client that
   connects late first gets what was printed since boot (as much as the ring
   holds), then the rest as it happens. `microgoose run --ota` reads it.

   The program never waits for the network: a write is a copy into the ring;
   a task of its own sends to the clients, and drops one that stops reading. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_vfs.h"

#include "mg_net.h"

#undef open        /* mg_fs.h points open() at the file tree; this wants the real one */

extern int mg_console_fd;                                /* mg_fs_vfs.c */
extern void (*mg_console_hook)(const void *data, size_t len);

extern void (*mg_crash_hook)(const char *msg);           /* mg_fs_vfs.c; mg_main.c calls it */

#define MAX_CLIENTS 3
#define CHUNK 1024
#define RING 8192
#define KEEP_MAGIC 0x4d47434eu       /* "MGCN" */

/* The history lives in RAM a crash reset leaves alone: after a crash the
   console still has the run that crashed, and a note of how it ended. Any
   other reset (power, a restart for an update) starts it over, with a new
   run id. */
typedef struct {
    uint32_t magic, run, check;
    uint32_t w;                      /* bytes written in this run (wraps at 4 GB; fine) */
    char data[RING];
} kept_t;
static __NOINIT_ATTR kept_t s_k;

static char *s_ring;
static const size_t s_size = RING;
#define s_w (s_k.w)
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_task;

/* From the panic handler: no locks (the other core is stopped), no waiting. */
static void note_crash(const char *msg) {
    for (const char *p = msg; *p; p++) s_ring[s_w++ % s_size] = *p;
}

static void tee(const void *d, size_t n) {
    const char *p = d;
    if (!s_ring || !n) return;
    taskENTER_CRITICAL(&s_mux);
    if (n > s_size) {                /* only the tail fits */
        s_w += (uint32_t)(n - s_size);
        p += n - s_size;
        n = s_size;
    }
    size_t at = s_w % s_size, first = n < s_size - at ? n : s_size - at;
    memcpy(s_ring + at, p, first);
    memcpy(s_ring, p + first, n - first);
    s_w += (uint32_t)n;
    taskEXIT_CRITICAL(&s_mux);
    if (s_task) xTaskNotifyGive(s_task);
}

/* stdout's new device: the UART, and the ring. */
static int o_open(void *c, const char *p, int flags, int mode) {
    (void)c; (void)p; (void)flags; (void)mode;
    return 0;
}
static int o_close(void *c, int fd) { (void)c; (void)fd; return 0; }
static int o_fstat(void *c, int fd, struct stat *st) {
    (void)c; (void)fd;
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFCHR;
    return 0;
}
static ssize_t o_write(void *c, int fd, const void *d, size_t n) {
    (void)c; (void)fd;
    write(mg_console_fd, d, n);
    tee(d, n);
    return (ssize_t)n;
}

int mg_console_start(void) {
    if (s_ring) return 1;
    esp_reset_reason_t why = esp_reset_reason();
    int crashed = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT ||
                  why == ESP_RST_WDT;
    if (!crashed || s_k.magic != KEEP_MAGIC || s_k.check != (s_k.run ^ 0xa5a5a5a5u)) {
        s_k.run = esp_random();
        s_k.check = s_k.run ^ 0xa5a5a5a5u;
        s_k.w = 0;
        s_k.magic = KEEP_MAGIC;
    }
    s_ring = s_k.data;
    if (crashed && s_w) {
        static const char again[] = "[microgoose] the board restarted after the crash\n";
        tee(again, sizeof again - 1);
    }
    mg_crash_hook = note_crash;
    /* The UART gets an fd of its own: reopening stdout closes fd 1. */
    int uart = open("/dev/console", O_WRONLY);
    if (uart < 0) return 0;
    static const esp_vfs_t vfs = {
        .flags = ESP_VFS_FLAG_CONTEXT_PTR,
        .open_p = o_open, .close_p = o_close, .write_p = o_write, .fstat_p = o_fstat,
    };
    if (esp_vfs_register("/dev/mgout", &vfs, NULL) != ESP_OK) return 0;
    fflush(stdout);
    mg_console_fd = uart;
    mg_console_hook = tee;
    if (!freopen("/dev/mgout", "w", stdout)) {
        mg_console_fd = STDOUT_FILENO;
        return 0;
    }
    setvbuf(stdout, NULL, _IOLBF, 256);
    return 1;
}

/* Copy what reader `pos` hasn't had yet (at most max) out of the ring. */
size_t mg_console_take(uint32_t *pos, char *buf, size_t max) {
    if (!s_ring) return 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_w - *pos > s_size) *pos = s_w - (uint32_t)s_size;   /* it fell behind: skip ahead */
    size_t n = s_w - *pos;
    if (n > max) n = max;
    size_t at = *pos % s_size, first = n < s_size - at ? n : s_size - at;
    memcpy(buf, s_ring + at, first);
    memcpy(buf + first, s_ring, n - first);
    *pos += (uint32_t)n;
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

/* Where a reader that wants everything since boot starts. */
uint32_t mg_console_oldest(void) {
    taskENTER_CRITICAL(&s_mux);
    uint32_t p = s_w > s_size ? s_w - (uint32_t)s_size : 0;
    taskEXIT_CRITICAL(&s_mux);
    return p;
}

static size_t take(uint32_t *pos, char *buf) { return mg_console_take(pos, buf, CHUNK); }

static void console_task(void *arg) {
    int lst = (int)(intptr_t)arg;
    int cli[MAX_CLIENTS];
    uint32_t pos[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) cli[i] = -1;
    static char buf[CHUNK];
    for (;;) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(lst, &rd);
        int top = lst;
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (cli[i] >= 0) {
                FD_SET(cli[i], &rd);
                if (cli[i] > top) top = cli[i];
            }
        struct timeval tv = { 0, 0 };
        if (select(top + 1, &rd, NULL, NULL, &tv) > 0) {
            if (FD_ISSET(lst, &rd)) {
                int c = accept(lst, NULL, NULL);
                int slot = -1;
                for (int i = 0; i < MAX_CLIENTS && c >= 0; i++)
                    if (cli[i] < 0) { slot = i; break; }
                if (slot < 0) {
                    if (c >= 0) close(c);
                } else {
                    struct timeval st = { 2, 0 };
                    int one = 1;
                    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof st);
                    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                    cli[slot] = c;
                    pos[slot] = mg_console_oldest();                     /* from boot */
                    /* Which run, and where in it this starts: a client that
                       reconnects (after a crash) skips what it has seen. */
                    char hdr[64];
                    int hn = snprintf(hdr, sizeof hdr, "[microgoose console] run=%08lx from=%lu\n",
                                      (unsigned long)s_k.run, (unsigned long)pos[slot]);
                    if (send(c, hdr, (size_t)hn, 0) != hn) {
                        close(c);
                        cli[slot] = -1;
                    }
                }
            }
            for (int i = 0; i < MAX_CLIENTS; i++) {  /* a client closing, or typing */
                if (cli[i] < 0 || !FD_ISSET(cli[i], &rd)) continue;
                char junk[64];
                if (recv(cli[i], junk, sizeof junk, MSG_DONTWAIT) <= 0) {
                    close(cli[i]);
                    cli[i] = -1;
                }
            }
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            while (cli[i] >= 0) {
                size_t n = take(&pos[i], buf);
                if (!n) break;
                if (send(cli[i], buf, n, 0) != (ssize_t)n) {   /* gone, or not reading */
                    close(cli[i]);
                    cli[i] = -1;
                }
            }
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
    }
}

int mg_console_serve(int port) {
    if (!s_ring || s_task) return s_task != NULL;
    int lst = socket(AF_INET, SOCK_STREAM, 0);
    if (lst < 0) return 0;
    int one = 1;
    setsockopt(lst, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (bind(lst, (struct sockaddr *)&a, sizeof a) < 0 || listen(lst, 2) < 0) {
        close(lst);
        return 0;
    }
    /* Core 0, beside the WiFi and lwIP tasks; the program runs on core 1. */
    return xTaskCreatePinnedToCore(console_task, "mg_console", 4096, (void *)(intptr_t)lst, 4,
                                   &s_task, 0) == pdPASS;
}
