// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose's SSH server (components/microgoose/mg_ssh*.c, mg_sftp.c) on a
   PC, for tests/test_ssh.py: the same code the board runs, over the PC's
   sockets, with the board's file tree (mg_fs.c) in memory.

     ssh_host PORT HOST_SEED_HEX KEY_HEX [KEY_HEX ...]
     ssh_host --sha256       (the core's SHA-256 of 0..299 bytes, one per line)

   SSH_WINDOW and SSH_MAX_PACKET in the environment set the channel sizes
   (as a board without PSRAM has them). SSH_FLASH names a file that stands
   in for the board's storage: the tree gets a flash/ folder kept in it. Prints "ready" once listening, then the server's log, one line each, and
   serves connections one after another until killed. */
#ifdef _WIN32
#define _CRT_RAND_S             /* rand_s, from stdlib.h */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define close_sock closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define close_sock close
#endif

#include "mg_fs.h"
#include "mg_ssh.h"
#undef fopen                    /* the chip file is on the PC, not in the tree */

/* The file tree starts with one file, as if built with --data. */
static const uint8_t hello[] = "hello from the board's files\n";
const mg_fs_file_t mg_fs_image[] = { { "hello.txt", hello, sizeof hello - 1 } };
const int mg_fs_image_count = 1;
const uint8_t *const mg_fs_stdin = NULL;
const size_t mg_fs_stdin_len = 0;

static void randomness(void *buf, size_t n) {
    uint8_t *p = buf;
#ifdef _WIN32
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        rand_s(&v);
        p[i] = (uint8_t)v;
    }
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(p, 1, n, f) != n) abort();
    fclose(f);
#endif
}

static uint32_t millis(void) {
#ifdef _WIN32
    return (uint32_t)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
#endif
}

static void say(const char *msg) {
    printf("%s\n", msg);
    fflush(stdout);
}

/* ---- the board's storage, in a file ---- */
static FILE *s_chip;
static int c_read(void *c, uint32_t off, void *dst, size_t n) {
    (void)c;
    return fseek(s_chip, (long)off, SEEK_SET) || fread(dst, 1, n, s_chip) != n ? -1 : 0;
}
static int c_prog(void *c, uint32_t off, const void *src, size_t n) {
    (void)c;
    if (fseek(s_chip, (long)off, SEEK_SET) || fwrite(src, 1, n, s_chip) != n) return -1;
    return fflush(s_chip) ? -1 : 0;
}
static int c_erase(void *c, uint32_t off, size_t n) {
    static unsigned char ff[4096];
    memset(ff, 0xff, sizeof ff);
    for (size_t at = 0; at < n; at += sizeof ff)
        if (c_prog(c, off + (uint32_t)at, ff, sizeof ff)) return -1;
    return 0;
}

/* ---- the board's services, pretend ---- */
static void info(void (*line)(void *, const char *), void *ctx) {
    line(ctx, "program: ssh_host.c");
    line(ctx, "chip: a PC");
}
static char s_console[4096];
static size_t s_console_len;
static size_t console(uint32_t *pos, char *buf, size_t max) {
    if (*pos > s_console_len) *pos = (uint32_t)s_console_len;
    size_t n = s_console_len - *pos < max ? s_console_len - *pos : max;
    memcpy(buf, s_console + *pos, n);
    *pos += (uint32_t)n;
    return n;
}
static uint32_t console_start(void) { return 0; }
static void restart(void) { say("restart asked for"); }

/* ---- the connection ---- */
static int io_read(void *ctx, void *buf, size_t n, int timeout_ms) {
    sock_t s = *(sock_t *)ctx;
    fd_set r;
    FD_ZERO(&r);
    FD_SET(s, &r);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int k = select((int)s + 1, &r, NULL, NULL, &tv);
    if (k == 0) return -2;
    if (k < 0) return -1;
    int got = recv(s, buf, (int)n, 0);
    return got < 0 ? -1 : got;
}
static int io_write(void *ctx, const void *buf, size_t n) {
    sock_t s = *(sock_t *)ctx;
    size_t at = 0;
    while (at < n) {
        int k = send(s, (const char *)buf + at, (int)(n - at), 0);
        if (k <= 0) return -1;
        at += (size_t)k;
    }
    return (int)n;
}

static int unhex(const char *h, uint8_t *out, size_t n) {
    if (strlen(h) != 2 * n) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(h + 2 * i, "%2x", &v) != 1) return 0;
        out[i] = (uint8_t)v;
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--sha256")) {   /* for test_sha256_matches_hashlib */
        static unsigned char b[300];
        unsigned char h[32];
        for (int i = 0; i < 300; i++) b[i] = (unsigned char)(i * 7 + 1);
        for (int n = 0; n < 300; n++) {
            mg_ssh_sha256(b, (size_t)n, h);
            for (int i = 0; i < 32; i++) printf("%02x", h[i]);
            printf("\n");
        }
        return 0;
    }
    if (argc < 4) {
        fprintf(stderr, "usage: ssh_host PORT HOST_SEED_HEX KEY_HEX...\n");
        return 2;
    }
#ifdef _WIN32
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    static mg_ssh_config cfg;
    uint8_t seed[32];
    if (!unhex(argv[2], seed, 32)) return 2;
    mg_ssh_host_key(seed, cfg.host_secret, cfg.host_public);
    static uint8_t keys[8][32];
    int nk = 0;
    for (int i = 3; i < argc && nk < 8; i++)
        if (unhex(argv[i], keys[nk], 32)) nk++;
    cfg.keys = (const uint8_t(*)[32])keys;
    cfg.nkeys = nk;
    cfg.random = randomness;
    cfg.millis = millis;
    cfg.log = say;
    cfg.services.info = info;
    cfg.services.console = console;
    cfg.services.console_start = console_start;
    cfg.services.restart = restart;
    if (getenv("SSH_WINDOW")) cfg.window = (uint32_t)atoi(getenv("SSH_WINDOW"));
    if (getenv("SSH_MAX_PACKET")) cfg.max_packet = (uint32_t)atoi(getenv("SSH_MAX_PACKET"));
    for (int i = 0; i < 40; i++)
        s_console_len += (size_t)snprintf(s_console + s_console_len,
                                          sizeof s_console - s_console_len,
                                          "console line %d\n", i);
    mgfs_init();
    if (getenv("SSH_FLASH")) {
        s_chip = fopen(getenv("SSH_FLASH"), "r+b");
        if (!s_chip) return 1;
        fseek(s_chip, 0, SEEK_END);
        mgfs_flash_dev_t dev = { NULL, c_read, c_prog, c_erase, 4096,
                                 (uint32_t)(ftell(s_chip) / 4096) };
        if (!mgfs_flash_mount(&dev)) {
            fprintf(stderr, "no flash/\n");
            return 1;
        }
    }

    sock_t l = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)atoi(argv[1]));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 4)) {
        perror("bind");
        return 1;
    }
    char fp[52];
    mg_ssh_fingerprint(cfg.host_public, fp);
    printf("ready %s\n", fp);
    fflush(stdout);
    for (;;) {
        sock_t c = accept(l, NULL, NULL);
        if (c == (sock_t)-1) continue;
        mg_ssh_io io = { &c, io_read, io_write };
        int r = mg_ssh_serve(&cfg, &io);
        printf("connection ended: %s\n", r ? "error" : "clean");
        fflush(stdout);
        close_sock(c);
    }
}
