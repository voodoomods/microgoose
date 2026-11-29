// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: a small SSH-2 server (mg_ssh.c), its shell (mg_ssh_shell.c)
   and SFTP (mg_sftp.c).

   The core is plain C with no ESP-IDF in it: whoever runs it hands over a
   connection (read and write functions) and a configuration (the host key,
   the keys allowed to log in, a source of random bytes, and the services
   the shell offers). mg_ssh_esp.c runs it on the board, one task per
   connection; tests/ssh_host.c runs it on a PC, where the test suite drives
   it with OpenSSH's own ssh and sftp.

   Only modern algorithms, the ones OpenSSH prefers anyway:
     key exchange  curve25519-sha256 (with OpenSSH's strict key exchange)
     host key      ssh-ed25519
     cipher        chacha20-poly1305@openssh.com
     login         publickey, ssh-ed25519 keys only
   The primitives are Monocypher's (third_party/monocypher). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* Where the core, the shell and SFTP get their buffers (free() returns
   them). On the board, mg_ssh_esp.c puts them in PSRAM when there is some,
   to leave internal RAM to WiFi and the program. */
#ifdef ESP_PLATFORM
void *mg_ssh_malloc(size_t n);
void *mg_ssh_calloc(size_t k, size_t n);
void *mg_ssh_realloc(void *p, size_t n);
#else
#define mg_ssh_malloc malloc
#define mg_ssh_calloc calloc
#define mg_ssh_realloc realloc
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the connection ---- */
typedef struct {
    void *ctx;
    /* Up to n bytes: how many came, 0 when the peer closed, -1 on an error,
       -2 when nothing came in timeout_ms. */
    int (*read)(void *ctx, void *buf, size_t n, int timeout_ms);
    /* All n bytes, or -1. */
    int (*write)(void *ctx, const void *buf, size_t n);
} mg_ssh_io;

/* ---- what the shell can do, beyond files (all optional) ---- */
typedef struct {
    /* Appends a description of the board ("program", "chip", ...), one
       "name: value" line each. */
    void (*info)(void (*line)(void *ctx, const char *text), void *ctx);
    /* The console history: copies what follows *pos (at most max bytes)
       and moves *pos on. Skips ahead if *pos fell out of the history. */
    size_t (*console)(uint32_t *pos, char *buf, size_t max);
    uint32_t (*console_start)(void);   /* the oldest position still kept */
    void (*restart)(void);             /* restart the board (soon, not now) */
} mg_ssh_services;

typedef struct {
    uint8_t host_secret[64];           /* Ed25519, Monocypher's layout */
    uint8_t host_public[32];
    const uint8_t (*keys)[32];         /* Ed25519 public keys that may log in */
    int nkeys;
    void (*random)(void *buf, size_t n);
    uint32_t (*millis)(void);          /* a clock: milliseconds since anything */
    void (*log)(const char *msg);      /* one line, no newline; may be NULL */
    mg_ssh_services services;
    /* The channel's window: input the client may send that is not dealt
       with yet, and the output an app may queue. 0: MG_SSH_WINDOW. A
       connection needs about 4 times this in memory. */
    uint32_t window;
    uint32_t max_packet;               /* largest channel data packet; 0: MG_SSH_MAX_PACKET */
} mg_ssh_config;

/* Serve one connection until it ends. 0 after a clean end, -1 otherwise. */
int mg_ssh_serve(const mg_ssh_config *cfg, const mg_ssh_io *io);

/* OpenSSH's fingerprint of an Ed25519 public key: "SHA256:" and 43
   characters of base64. out holds at least 51 bytes. */
void mg_ssh_fingerprint(const uint8_t pub[32], char *out);

/* The host key from 32 random bytes (seed is wiped). */
void mg_ssh_host_key(uint8_t seed[32], uint8_t secret[64], uint8_t pub[32]);

/* SHA-256, as the core uses it (exported for the tests). */
void mg_ssh_sha256(const void *data, size_t len, uint8_t out[32]);

/* ---- for the shell and SFTP: one channel's side of the core ---- */
typedef struct mg_ssh_chan mg_ssh_chan;

#define MG_SSH_WINDOW (16 * 1024)
#define MG_SSH_MAX_PACKET 8192

/* The client may send this much input that is not yet dealt with
   (mg_ssh_consumed): an app that holds input back needs this much room.
   It is also how much output mg_ssh_out queues. */
uint32_t mg_ssh_window(mg_ssh_chan *ch);

/* Queue output: returns how many bytes fit (the rest the caller keeps). */
size_t mg_ssh_out(mg_ssh_chan *ch, const void *data, size_t len);
size_t mg_ssh_out_room(mg_ssh_chan *ch);
/* Input up to n bytes is dealt with: the client may send that much more. */
void mg_ssh_consumed(mg_ssh_chan *ch, size_t n);
/* End the channel with this exit status, once the queued output is sent. */
void mg_ssh_exit(mg_ssh_chan *ch, int status);
const mg_ssh_services *mg_ssh_services_of(mg_ssh_chan *ch);

/* What runs on a channel: the shell (interactive or one command) or SFTP.
   start returns its state, or NULL to refuse. input gets every byte the
   client sends; it calls mg_ssh_consumed as it gets through them. tick runs
   about every 50 ms and whenever output space frees up. */
typedef struct {
    void *(*start)(mg_ssh_chan *ch, const char *command, int pty);
    void (*input)(void *st, const uint8_t *data, size_t len);
    void (*eof)(void *st);
    void (*tick)(void *st);
    void (*end)(void *st);
} mg_ssh_app;

extern const mg_ssh_app mg_ssh_shell_app;    /* mg_ssh_shell.c: command NULL for a shell */
extern const mg_ssh_app mg_sftp_app;         /* mg_sftp.c */

#ifdef __cplusplus
}
#endif
