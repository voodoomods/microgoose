// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the SSH-2 server's core; see mg_ssh.h.

   One call to mg_ssh_serve runs one connection, start to end, on the
   caller's task:

     1. versions, then the key exchange (RFC 4253, RFC 8731), with OpenSSH's
        strict key exchange: sequence numbers restart at each NEWKEYS, and
        nothing but key exchange messages may come before the first one
        (the Terrapin fix, CVE-2023-48795);
     2. login (RFC 4252): publickey with an ssh-ed25519 key from cfg->keys,
        nothing else; 30 s and 10 tries at most;
     3. one session channel (RFC 4254) running the shell or SFTP, with
        flow control both ways.

   Packets are sealed with chacha20-poly1305@openssh.com (OpenSSH's
   PROTOCOL.chacha20poly1305): the MAC is checked before anything in a
   packet is used. The client may start a new key exchange whenever it
   likes (OpenSSH does so every few hundred MB, or as RekeyLimit says). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mg_ssh.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"

#define VERSION "SSH-2.0-MicroGoose_1.0"

enum {
    MSG_DISCONNECT = 1, MSG_IGNORE = 2, MSG_UNIMPLEMENTED = 3, MSG_DEBUG = 4,
    MSG_SERVICE_REQUEST = 5, MSG_SERVICE_ACCEPT = 6, MSG_KEXINIT = 20, MSG_NEWKEYS = 21,
    MSG_KEX_ECDH_INIT = 30, MSG_KEX_ECDH_REPLY = 31,
    MSG_USERAUTH_REQUEST = 50, MSG_USERAUTH_FAILURE = 51, MSG_USERAUTH_SUCCESS = 52,
    MSG_USERAUTH_PK_OK = 60,
    MSG_GLOBAL_REQUEST = 80, MSG_REQUEST_FAILURE = 82,
    MSG_CHANNEL_OPEN = 90, MSG_CHANNEL_OPEN_CONFIRMATION = 91, MSG_CHANNEL_OPEN_FAILURE = 92,
    MSG_CHANNEL_WINDOW_ADJUST = 93, MSG_CHANNEL_DATA = 94, MSG_CHANNEL_EXTENDED_DATA = 95,
    MSG_CHANNEL_EOF = 96, MSG_CHANNEL_CLOSE = 97, MSG_CHANNEL_REQUEST = 98,
    MSG_CHANNEL_SUCCESS = 99, MSG_CHANNEL_FAILURE = 100,
};
enum {
    DISC_PROTOCOL_ERROR = 2, DISC_KEY_EXCHANGE_FAILED = 3, DISC_MAC_ERROR = 5,
    DISC_SERVICE_NOT_AVAILABLE = 7, DISC_BY_APPLICATION = 11, DISC_NO_MORE_AUTH = 14,
};

#define PKT_MAX 35000             /* the largest packet RFC 4253 says to accept */
#define TX_EXTRA 1024             /* room in a packet we send beyond its channel data */
/* The channel's window (what the client may send before we say more, and
   the output the shell or SFTP may queue) and its largest data packet,
   either way, come from mg_ssh_config. */
#define LOGIN_MS 30000
#define IDLE_WAIT_MS 50
#define PACKET_MS 30000           /* the rest of a packet, once it started */
#define AUTH_TRIES 10

static const char KEX_ALGS[] =
    "curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-s-v00@openssh.com";
static const char HOSTKEY_ALG[] = "ssh-ed25519";
static const char CIPHER[] = "chacha20-poly1305@openssh.com";

/* ======================================================================
   SHA-256 (FIPS 180-4)
   ====================================================================== */
typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} sha256_ctx;

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
    0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
    0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
    0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
    0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
    0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(sha256_ctx *c, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4], f = c->h[5],
             g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) +
                      K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
        h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_init(sha256_ctx *c) {
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

static void sha256_update(sha256_ctx *c, const void *data, size_t len) {
    const uint8_t *p = data;
    c->len += len;
    while (len) {
        size_t k = 64 - c->n < len ? 64 - c->n : len;
        memcpy(c->buf + c->n, p, k);
        c->n += k;
        p += k;
        len -= k;
        if (c->n == 64) {
            sha256_block(c, c->buf);
            c->n = 0;
        }
    }
}

static void sha256_final(sha256_ctx *c, uint8_t out[32]) {
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80, zero = 0;
    sha256_update(c, &pad, 1);
    while (c->n != 56) sha256_update(c, &zero, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(c, l, 8);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(c->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(c->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(c->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)c->h[i];
    }
    crypto_wipe(c, sizeof *c);
}

void mg_ssh_sha256(const void *data, size_t len, uint8_t out[32]) {
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, data, len);
    sha256_final(&c, out);
}

/* ======================================================================
   Wire encoding (RFC 4251 section 5)
   ====================================================================== */
typedef struct {
    uint8_t *p;
    size_t len, cap;
    int err;
} wbuf;

static void w_bytes(wbuf *b, const void *d, size_t n) {
    if (b->err || b->len + n > b->cap) {
        b->err = 1;
        return;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
}
static void w_u8(wbuf *b, uint8_t v) { w_bytes(b, &v, 1); }
static void w_u32(wbuf *b, uint32_t v) {
    uint8_t x[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    w_bytes(b, x, 4);
}
static void w_str(wbuf *b, const void *d, size_t n) {
    w_u32(b, (uint32_t)n);
    w_bytes(b, d, n);
}
static void w_cstr(wbuf *b, const char *s) { w_str(b, s, strlen(s)); }
/* An unsigned big-endian number as an mpint: no leading zero bytes, and
   one zero byte in front if the top bit is set. */
static void w_mpint(wbuf *b, const uint8_t *x, size_t n) {
    while (n && !*x) {
        x++;
        n--;
    }
    int pad = n && (x[0] & 0x80);
    w_u32(b, (uint32_t)(n + pad));
    if (pad) w_u8(b, 0);
    w_bytes(b, x, n);
}

typedef struct {
    const uint8_t *p;
    size_t len, at;
    int err;
} rbuf;

static const uint8_t *r_bytes(rbuf *r, size_t n) {
    if (r->err || r->len - r->at < n) {
        r->err = 1;
        return NULL;
    }
    const uint8_t *p = r->p + r->at;
    r->at += n;
    return p;
}
static uint8_t r_u8(rbuf *r) {
    const uint8_t *p = r_bytes(r, 1);
    return p ? *p : 0;
}
static uint32_t r_u32(rbuf *r) {
    const uint8_t *p = r_bytes(r, 4);
    return p ? (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3] : 0;
}
static const uint8_t *r_str(rbuf *r, size_t *n) {
    *n = r_u32(r);
    const uint8_t *p = r_bytes(r, *n);
    if (!p) *n = 0;
    return p;
}
static int r_is(rbuf *r, const char *s) {        /* the next string equals s */
    size_t n;
    const uint8_t *p = r_str(r, &n);
    return p && n == strlen(s) && !memcmp(p, s, n);
}
/* A string copied out as C text (cut to fit, NULs refused). */
static int r_cstr(rbuf *r, char *out, size_t size) {
    size_t n;
    const uint8_t *p = r_str(r, &n);
    if (!p || memchr(p, 0, n)) return 0;
    if (n >= size) n = size - 1;
    memcpy(out, p, n);
    out[n] = 0;
    return 1;
}

/* Is `name` in the comma-separated list l (n bytes)? */
static int in_list(const uint8_t *l, size_t n, const char *name) {
    size_t k = strlen(name), i = 0;
    while (i <= n) {
        size_t j = i;
        while (j < n && l[j] != ',') j++;
        if (j - i == k && !memcmp(l + i, name, k)) return 1;
        i = j + 1;
    }
    return 0;
}
/* The first name of l that `ours` also has; NULL if none. */
static const char *first_shared(const uint8_t *l, size_t n, const char *const *ours) {
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && l[j] != ',') j++;
        for (const char *const *o = ours; *o; o++)
            if (strlen(*o) == j - i && !memcmp(l + i, *o, j - i)) return *o;
        i = j + 1;
    }
    return NULL;
}

/* ======================================================================
   The connection
   ====================================================================== */
typedef struct {
    uint8_t key[64];              /* K_2 (payload) then K_1 (length) */
    int on;
    uint32_t seq;
} dir_t;

struct conn;
struct mg_ssh_chan {
    struct conn *c;
    int open, started, pty;
    uint32_t peer_id, peer_window, peer_maxpkt;
    uint32_t window;              /* what the client may still send */
    uint32_t consumed;            /* dealt with since the last WINDOW_ADJUST */
    const mg_ssh_app *app;
    void *st;
    uint8_t *out;                 /* cfg window bytes */
    size_t out_len;
    int exiting, exit_status, close_sent, close_got;
};

typedef struct conn {
    const mg_ssh_config *cfg;
    const mg_ssh_io *io;
    dir_t in, out;
    uint8_t session_id[32];
    int kexed, strict, authed, tries, failed;
    char v_c[256];
    uint8_t *rx;                  /* the packet just read */
    size_t rx_cap;
    const uint8_t *msg;           /* its payload */
    size_t msg_len;
    uint32_t win, maxpkt;         /* the channel's window and largest data packet */
    uint8_t *tx;                  /* maxpkt + TX_EXTRA */
    size_t tx_cap;
    uint8_t *kexinit_s;           /* our KEXINIT while a key exchange runs */
    size_t kexinit_s_len;
    uint32_t login_by;
    struct mg_ssh_chan *ch;
} conn;

static void say(conn *c, const char *fmt, ...) {
    if (!c->cfg->log) return;
    char m[160];
    va_list a;
    va_start(a, fmt);
    vsnprintf(m, sizeof m, fmt, a);
    va_end(a);
    c->cfg->log(m);
}

static int put_all(conn *c, const void *d, size_t n) {
    if (c->failed) return -1;
    if (c->io->write(c->io->ctx, d, n) != (int)n) {
        c->failed = 1;
        return -1;
    }
    return 0;
}

/* Exactly n bytes. first_ms applies until the first byte, then PACKET_MS.
   0, -1 (closed, an error, or timed out mid-way), or -2 (nothing came). */
static int get_all(conn *c, uint8_t *d, size_t n, int first_ms) {
    size_t got = 0;
    while (got < n) {
        int r = c->io->read(c->io->ctx, d + got, n - got, got ? PACKET_MS : first_ms);
        if (r == -2 && !got) return -2;
        if (r <= 0) {
            c->failed = 1;
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static void nonce_of(uint32_t seq, uint8_t n[8]) {
    memset(n, 0, 4);
    n[4] = (uint8_t)(seq >> 24);
    n[5] = (uint8_t)(seq >> 16);
    n[6] = (uint8_t)(seq >> 8);
    n[7] = (uint8_t)seq;
}

/* Send one packet: payload p (n bytes), padded, and sealed once keys are on. */
static int send_packet(conn *c, const uint8_t *p, size_t n) {
    size_t head = c->out.on ? 1 : 5;          /* what padding aligns, besides the payload */
    size_t pad = 8 - (head + n) % 8;
    if (pad < 4) pad += 8;
    size_t plen = 1 + n + pad;                /* the packet_length field's value */
    if (4 + plen + 16 > c->tx_cap) return -1;
    uint8_t *t = c->tx;
    t[0] = (uint8_t)(plen >> 24);
    t[1] = (uint8_t)(plen >> 16);
    t[2] = (uint8_t)(plen >> 8);
    t[3] = (uint8_t)plen;
    t[4] = (uint8_t)pad;
    memmove(t + 5, p, n);
    c->cfg->random(t + 5 + n, pad);
    size_t total = 4 + plen;
    if (c->out.on) {
        uint8_t nonce[8], poly[32] = { 0 };
        nonce_of(c->out.seq, nonce);
        crypto_chacha20_djb(poly, poly, 32, c->out.key, nonce, 0);
        crypto_chacha20_djb(t, t, 4, c->out.key + 32, nonce, 0);
        crypto_chacha20_djb(t + 4, t + 4, plen, c->out.key, nonce, 1);
        crypto_poly1305(t + total, t, total, poly);
        crypto_wipe(poly, sizeof poly);
        total += 16;
    }
    c->out.seq++;
    return put_all(c, t, total);
}

/* Build a payload in place in c->tx (after the 5-byte header) and send it. */
static wbuf msg_start(conn *c, uint8_t type) {
    wbuf b = { c->tx + 5, 0, c->tx_cap - 5 - 32, 0 };
    w_u8(&b, type);
    return b;
}
static int msg_send(conn *c, wbuf *b) {
    if (b->err) return -1;
    return send_packet(c, b->p, b->len);
}

static void disconnect(conn *c, uint32_t reason, const char *why) {
    say(c, "ssh: closing the connection: %s", why);
    wbuf b = msg_start(c, MSG_DISCONNECT);
    w_u32(&b, reason);
    w_cstr(&b, why);
    w_cstr(&b, "");
    msg_send(c, &b);
    c->failed = 1;
}

/* Read one packet into c->msg. first_ms: how long to wait for it to start.
   0, -1 (the connection is over), -2 (nothing came). */
static int read_packet(conn *c, int first_ms) {
    uint8_t head[4];
    int r = get_all(c, head, 4, first_ms);
    if (r) return r;
    uint8_t nonce[8], lenb[4];
    memcpy(lenb, head, 4);
    if (c->in.on) {
        nonce_of(c->in.seq, nonce);
        crypto_chacha20_djb(lenb, head, 4, c->in.key + 32, nonce, 0);
    }
    uint32_t plen = (uint32_t)lenb[0] << 24 | (uint32_t)lenb[1] << 16 | (uint32_t)lenb[2] << 8 |
                    lenb[3];
    size_t mac = c->in.on ? 16 : 0;
    if (plen < 8 || plen > PKT_MAX || (c->in.on ? plen : plen + 4) % 8) {
        disconnect(c, DISC_PROTOCOL_ERROR, "bad packet length");
        return -1;
    }
    size_t need = 4 + plen + mac;
    if (need > c->rx_cap) {
        uint8_t *g = mg_ssh_realloc(c->rx, need);
        if (!g) {
            disconnect(c, DISC_BY_APPLICATION, "out of memory");
            return -1;
        }
        c->rx = g;
        c->rx_cap = need;
    }
    memcpy(c->rx, head, 4);
    if (get_all(c, c->rx + 4, plen + mac, PACKET_MS)) return -1;
    if (c->in.on) {
        uint8_t poly[32] = { 0 }, tag[16];
        crypto_chacha20_djb(poly, poly, 32, c->in.key, nonce, 0);
        crypto_poly1305(tag, c->rx, 4 + plen, poly);
        crypto_wipe(poly, sizeof poly);
        if (crypto_verify16(tag, c->rx + 4 + plen)) {
            say(c, "ssh: a packet failed its MAC check");
            c->failed = 1;            /* the stream can't be trusted: just close */
            return -1;
        }
        crypto_chacha20_djb(c->rx + 4, c->rx + 4, plen, c->in.key, nonce, 1);
    }
    c->in.seq++;
    uint8_t pad = c->rx[4];
    if (pad < 4 || (size_t)pad + 1 >= plen) {
        disconnect(c, DISC_PROTOCOL_ERROR, "bad padding");
        return -1;
    }
    c->msg = c->rx + 5;
    c->msg_len = plen - 1 - pad;
    return 0;
}

/* ======================================================================
   Key exchange
   ====================================================================== */
static void h_str(sha256_ctx *h, const void *d, size_t n) {
    uint8_t l[4] = { (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n };
    sha256_update(h, l, 4);
    sha256_update(h, d, n);
}

static size_t host_blob(const uint8_t pub[32], uint8_t out[51]) {
    wbuf b = { out, 0, 51, 0 };
    w_cstr(&b, HOSTKEY_ALG);
    w_str(&b, pub, 32);
    return b.len;
}

void mg_ssh_fingerprint(const uint8_t pub[32], char *out) {
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t blob[51], h[32];
    mg_ssh_sha256(blob, host_blob(pub, blob), h);
    char *o = out + sprintf(out, "SHA256:");
    for (int i = 0; i < 32; i += 3) {             /* base64 without the '=' padding */
        uint32_t v = (uint32_t)h[i] << 16 | (i + 1 < 32 ? (uint32_t)h[i + 1] << 8 : 0) |
                     (i + 2 < 32 ? h[i + 2] : 0);
        *o++ = a[v >> 18 & 63];
        *o++ = a[v >> 12 & 63];
        if (i + 1 < 32) *o++ = a[v >> 6 & 63];
        if (i + 2 < 32) *o++ = a[v & 63];
    }
    *o = 0;
}

void mg_ssh_host_key(uint8_t seed[32], uint8_t secret[64], uint8_t pub[32]) {
    crypto_ed25519_key_pair(secret, pub, seed);   /* wipes seed */
}

/* K_x = HASH(K || H || x || session_id), extended to 64 bytes (RFC 4253 7.2). */
static void derive(const uint8_t *kenc, size_t klen, const uint8_t h[32],
                   const uint8_t sid[32], char x, uint8_t out[64]) {
    sha256_ctx s;
    sha256_init(&s);
    sha256_update(&s, kenc, klen);
    sha256_update(&s, h, 32);
    sha256_update(&s, &x, 1);
    sha256_update(&s, sid, 32);
    sha256_final(&s, out);
    sha256_init(&s);
    sha256_update(&s, kenc, klen);
    sha256_update(&s, h, 32);
    sha256_update(&s, out, 32);
    sha256_final(&s, out + 32);
}

static int send_kexinit(conn *c) {
    uint8_t cookie[16];
    c->cfg->random(cookie, sizeof cookie);
    wbuf b = msg_start(c, MSG_KEXINIT);
    w_bytes(&b, cookie, 16);
    w_cstr(&b, c->kexed ? "curve25519-sha256,curve25519-sha256@libssh.org" : KEX_ALGS);
    w_cstr(&b, HOSTKEY_ALG);
    w_cstr(&b, CIPHER);
    w_cstr(&b, CIPHER);
    w_cstr(&b, "hmac-sha2-256");                   /* unused: the cipher seals packets itself */
    w_cstr(&b, "hmac-sha2-256");
    w_cstr(&b, "none");
    w_cstr(&b, "none");
    w_cstr(&b, "");
    w_cstr(&b, "");
    w_u8(&b, 0);
    w_u32(&b, 0);
    if (b.err) return -1;
    free(c->kexinit_s);
    c->kexinit_s = mg_ssh_malloc(b.len);
    if (!c->kexinit_s) return -1;
    memcpy(c->kexinit_s, b.p, b.len);
    c->kexinit_s_len = b.len;
    return msg_send(c, &b);
}

/* Wait for a key exchange message, skipping what may come between. */
static int next_kex_msg(conn *c, uint8_t want) {
    for (;;) {
        if (read_packet(c, PACKET_MS)) return -1;
        uint8_t t = c->msg_len ? c->msg[0] : 0;
        if (t == want) return 0;
        if (t == MSG_DISCONNECT) return -1;
        if (!c->strict && (t == MSG_IGNORE || t == MSG_DEBUG)) continue;
        disconnect(c, DISC_PROTOCOL_ERROR, "unexpected message during key exchange");
        return -1;
    }
}

/* Run a key exchange. c->msg holds the client's KEXINIT. */
static int key_exchange(conn *c) {
    int ok = -1;
    uint8_t *kexinit_c = mg_ssh_malloc(c->msg_len);
    size_t kexinit_c_len = c->msg_len;
    uint8_t eph[32], q_s[32], shared[32], h[32], kenc[37], sig[64], blob[51];
    if (!kexinit_c) goto out;
    memcpy(kexinit_c, c->msg, c->msg_len);
    if (send_kexinit(c)) goto out;

    rbuf r = { kexinit_c, kexinit_c_len, 0, 0 };
    r_u8(&r);
    r_bytes(&r, 16);
    size_t n[10];
    const uint8_t *l[10];
    for (int i = 0; i < 10; i++) l[i] = r_str(&r, &n[i]);
    int follows = r_u8(&r);
    if (r.err) {
        disconnect(c, DISC_PROTOCOL_ERROR, "bad KEXINIT");
        goto out;
    }
    static const char *const kexes[] = { "curve25519-sha256", "curve25519-sha256@libssh.org",
                                         NULL };
    static const char *const hosts[] = { HOSTKEY_ALG, NULL };
    const char *kex = first_shared(l[0], n[0], kexes);
    if (!kex || !first_shared(l[1], n[1], hosts) || !in_list(l[2], n[2], CIPHER) ||
        !in_list(l[3], n[3], CIPHER) || !in_list(l[6], n[6], "none") ||
        !in_list(l[7], n[7], "none")) {
        disconnect(c, DISC_KEY_EXCHANGE_FAILED,
                   "no common algorithms: this server speaks curve25519-sha256, ssh-ed25519 "
                   "and chacha20-poly1305@openssh.com");
        goto out;
    }
    if (!c->kexed) c->strict = in_list(l[0], n[0], "kex-strict-c-v00@openssh.com");
    if (follows) {                    /* a guessed first packet: dropped unless the guess was ours */
        size_t k0 = 0, h0 = 0;
        while (k0 < n[0] && l[0][k0] != ',') k0++;
        while (h0 < n[1] && l[1][h0] != ',') h0++;
        int right = k0 == strlen(kex) && !memcmp(l[0], kex, k0) && h0 == strlen(HOSTKEY_ALG) &&
                    !memcmp(l[1], HOSTKEY_ALG, h0);
        if (!right && read_packet(c, PACKET_MS)) goto out;
    }

    if (next_kex_msg(c, MSG_KEX_ECDH_INIT)) goto out;
    rbuf e = { c->msg, c->msg_len, 1, 0 };
    size_t qn;
    const uint8_t *q_c = r_str(&e, &qn);
    if (!q_c || qn != 32) {
        disconnect(c, DISC_KEY_EXCHANGE_FAILED, "bad ECDH_INIT");
        goto out;
    }
    c->cfg->random(eph, 32);
    crypto_x25519_public_key(q_s, eph);
    crypto_x25519(shared, eph, q_c);
    uint8_t zero = 0;
    for (int i = 0; i < 32; i++) zero |= shared[i];
    if (!zero) {
        disconnect(c, DISC_KEY_EXCHANGE_FAILED, "bad client key");
        goto out;
    }
    wbuf kb = { kenc, 0, sizeof kenc, 0 };
    w_mpint(&kb, shared, 32);

    size_t bl = host_blob(c->cfg->host_public, blob);
    sha256_ctx hs;
    sha256_init(&hs);
    h_str(&hs, c->v_c, strlen(c->v_c));
    h_str(&hs, VERSION, strlen(VERSION));
    h_str(&hs, kexinit_c, kexinit_c_len);
    h_str(&hs, c->kexinit_s, c->kexinit_s_len);
    h_str(&hs, blob, bl);
    h_str(&hs, q_c, 32);
    h_str(&hs, q_s, 32);
    sha256_update(&hs, kenc, kb.len);
    sha256_final(&hs, h);
    if (!c->kexed) memcpy(c->session_id, h, 32);
    crypto_ed25519_sign(sig, c->cfg->host_secret, h, 32);

    wbuf b = msg_start(c, MSG_KEX_ECDH_REPLY);
    w_str(&b, blob, bl);
    w_str(&b, q_s, 32);
    w_u32(&b, 4 + (uint32_t)strlen(HOSTKEY_ALG) + 4 + 64);
    w_cstr(&b, HOSTKEY_ALG);
    w_str(&b, sig, 64);
    if (msg_send(c, &b)) goto out;
    b = msg_start(c, MSG_NEWKEYS);
    if (msg_send(c, &b)) goto out;
    derive(kenc, kb.len, h, c->session_id, 'D', c->out.key);   /* server to client */
    c->out.on = 1;
    if (c->strict) c->out.seq = 0;

    if (next_kex_msg(c, MSG_NEWKEYS)) goto out;
    derive(kenc, kb.len, h, c->session_id, 'C', c->in.key);    /* client to server */
    c->in.on = 1;
    if (c->strict) c->in.seq = 0;
    c->kexed = 1;
    ok = 0;
out:
    crypto_wipe(eph, sizeof eph);
    crypto_wipe(shared, sizeof shared);
    crypto_wipe(kenc, sizeof kenc);
    free(kexinit_c);
    free(c->kexinit_s);
    c->kexinit_s = NULL;
    return ok;
}

/* ======================================================================
   Login
   ====================================================================== */
static int auth_failure(conn *c) {
    if (++c->tries >= AUTH_TRIES) {
        disconnect(c, DISC_NO_MORE_AUTH, "too many tries");
        return -1;
    }
    wbuf b = msg_start(c, MSG_USERAUTH_FAILURE);
    w_cstr(&b, "publickey");
    w_u8(&b, 0);
    return msg_send(c, &b);
}

static int on_userauth(conn *c) {
    rbuf r = { c->msg, c->msg_len, 1, 0 };
    size_t un, sn, mn;
    const uint8_t *user = r_str(&r, &un), *svc = r_str(&r, &sn), *meth = r_str(&r, &mn);
    if (r.err) return auth_failure(c);
    if (sn != 14 || memcmp(svc, "ssh-connection", 14) || mn != 9 || memcmp(meth, "publickey", 9))
        return auth_failure(c);
    int has_sig = r_u8(&r);
    size_t an, kn;
    const uint8_t *alg = r_str(&r, &an), *kblob = r_str(&r, &kn);
    if (r.err || an != strlen(HOSTKEY_ALG) || memcmp(alg, HOSTKEY_ALG, an))
        return auth_failure(c);
    rbuf kr = { kblob, kn, 0, 0 };
    size_t pn;
    int is_ed = r_is(&kr, HOSTKEY_ALG);
    const uint8_t *pk = r_str(&kr, &pn);
    if (!is_ed || !pk || pn != 32 || kr.at != kn) return auth_failure(c);
    int known = 0;
    for (int i = 0; i < c->cfg->nkeys; i++)
        if (!memcmp(c->cfg->keys[i], pk, 32)) known = 1;
    if (!known) return auth_failure(c);
    if (!has_sig) {                                  /* "would this key do?" */
        wbuf b = msg_start(c, MSG_USERAUTH_PK_OK);
        w_str(&b, alg, an);
        w_str(&b, kblob, kn);
        return msg_send(c, &b);
    }
    size_t gn;
    const uint8_t *sblob = r_str(&r, &gn);
    rbuf sr = { sblob, gn, 0, 0 };
    int sig_ed = r_is(&sr, HOSTKEY_ALG);
    size_t sigl;
    const uint8_t *sig = r_str(&sr, &sigl);
    if (r.err || r.at != r.len || !sig_ed || !sig || sigl != 64 || sr.at != gn)
        return auth_failure(c);
    /* What the client signed (RFC 4252 7): the session id, then this request
       up to its signature. */
    size_t signed_len = 4 + 32 + (size_t)(sblob - 4 - c->msg);
    uint8_t *data = mg_ssh_malloc(signed_len);
    if (!data) return auth_failure(c);
    wbuf d = { data, 0, signed_len, 0 };
    w_str(&d, c->session_id, 32);
    w_bytes(&d, c->msg, (size_t)(sblob - 4 - c->msg));
    int good = !d.err && crypto_ed25519_check(sig, pk, data, d.len) == 0;
    free(data);
    if (!good) {
        say(c, "ssh: a login with a bad signature");
        return auth_failure(c);
    }
    char name[33];
    size_t k = un < 32 ? un : 32;
    for (size_t i = 0; i < k; i++) name[i] = user[i] >= 32 && user[i] < 127 ? (char)user[i] : '?';
    name[k] = 0;
    char fp[52];
    mg_ssh_fingerprint(pk, fp);
    say(c, "ssh: %s logged in with key %s", name, fp);
    c->authed = 1;
    wbuf b = msg_start(c, MSG_USERAUTH_SUCCESS);
    return msg_send(c, &b);
}

/* ======================================================================
   The channel
   ====================================================================== */
size_t mg_ssh_out_room(mg_ssh_chan *ch) { return ch->c->win - ch->out_len; }
uint32_t mg_ssh_window(mg_ssh_chan *ch) { return ch->c->win; }

size_t mg_ssh_out(mg_ssh_chan *ch, const void *data, size_t len) {
    if (ch->exiting || ch->close_got) return len;    /* nobody to send it to: drop it */
    size_t room = ch->c->win - ch->out_len;
    size_t n = room < len ? room : len;
    memcpy(ch->out + ch->out_len, data, n);
    ch->out_len += n;
    return n;
}

void mg_ssh_consumed(mg_ssh_chan *ch, size_t n) { ch->consumed += (uint32_t)n; }

void mg_ssh_exit(mg_ssh_chan *ch, int status) {
    if (ch->exiting) return;
    ch->exiting = 1;
    ch->exit_status = status;
}

const mg_ssh_services *mg_ssh_services_of(mg_ssh_chan *ch) { return &ch->c->cfg->services; }

static int chan_reply(conn *c, int ok) {
    wbuf b = msg_start(c, ok ? MSG_CHANNEL_SUCCESS : MSG_CHANNEL_FAILURE);
    w_u32(&b, c->ch->peer_id);
    return msg_send(c, &b);
}

/* Send queued output as the client's window allows; then grant more input
   window; then, once the output is out, the exit. */
static int chan_pump(conn *c) {
    mg_ssh_chan *ch = c->ch;
    if (!ch || !ch->open) return 0;
    while (ch->out_len && ch->peer_window && !ch->close_got) {
        size_t n = ch->out_len;
        if (n > ch->peer_window) n = ch->peer_window;
        if (n > ch->peer_maxpkt) n = ch->peer_maxpkt;
        if (n > c->maxpkt) n = c->maxpkt;
        wbuf b = msg_start(c, MSG_CHANNEL_DATA);
        w_u32(&b, ch->peer_id);
        w_str(&b, ch->out, n);
        if (msg_send(c, &b)) return -1;
        ch->peer_window -= (uint32_t)n;
        memmove(ch->out, ch->out + n, ch->out_len - n);
        ch->out_len -= n;
    }
    if (ch->consumed >= c->win / 4 && !ch->close_got) {
        wbuf b = msg_start(c, MSG_CHANNEL_WINDOW_ADJUST);
        w_u32(&b, ch->peer_id);
        w_u32(&b, ch->consumed);
        if (msg_send(c, &b)) return -1;
        ch->window += ch->consumed;
        ch->consumed = 0;
    }
    if (ch->exiting && !ch->out_len && !ch->close_sent && !ch->close_got) {
        wbuf b = msg_start(c, MSG_CHANNEL_REQUEST);
        w_u32(&b, ch->peer_id);
        w_cstr(&b, "exit-status");
        w_u8(&b, 0);
        w_u32(&b, (uint32_t)ch->exit_status);
        if (msg_send(c, &b)) return -1;
        b = msg_start(c, MSG_CHANNEL_EOF);
        w_u32(&b, ch->peer_id);
        if (msg_send(c, &b)) return -1;
        b = msg_start(c, MSG_CHANNEL_CLOSE);
        w_u32(&b, ch->peer_id);
        if (msg_send(c, &b)) return -1;
        ch->close_sent = 1;
    }
    return 0;
}

static void chan_end(conn *c) {
    mg_ssh_chan *ch = c->ch;
    if (!ch) return;
    if (ch->started && ch->app && ch->app->end) ch->app->end(ch->st);
    free(ch->out);
    free(ch);
    c->ch = NULL;
}

static int on_channel_open(conn *c) {
    rbuf r = { c->msg, c->msg_len, 1, 0 };
    int is_session = r_is(&r, "session");
    uint32_t id = r_u32(&r), win = r_u32(&r), maxpkt = r_u32(&r);
    if (r.err) return -1;
    if (!is_session || c->ch) {
        wbuf b = msg_start(c, MSG_CHANNEL_OPEN_FAILURE);
        w_u32(&b, id);
        w_u32(&b, is_session ? 4 : 1);   /* RESOURCE_SHORTAGE : ADMINISTRATIVELY_PROHIBITED */
        w_cstr(&b, is_session ? "one session per connection" : "only sessions here");
        w_cstr(&b, "");
        return msg_send(c, &b);
    }
    mg_ssh_chan *ch = mg_ssh_calloc(1, sizeof *ch);
    if (ch && !(ch->out = mg_ssh_malloc(c->win))) {
        free(ch);
        ch = NULL;
    }
    if (!ch) {
        disconnect(c, DISC_BY_APPLICATION, "out of memory");
        return -1;
    }
    ch->c = c;
    ch->open = 1;
    ch->peer_id = id;
    ch->peer_window = win;
    ch->peer_maxpkt = maxpkt ? maxpkt : 1;
    ch->window = c->win;
    c->ch = ch;
    wbuf b = msg_start(c, MSG_CHANNEL_OPEN_CONFIRMATION);
    w_u32(&b, id);
    w_u32(&b, 0);
    w_u32(&b, c->win);
    w_u32(&b, c->maxpkt);
    return msg_send(c, &b);
}

static int on_channel_request(conn *c) {
    rbuf r = { c->msg, c->msg_len, 1, 0 };
    r_u32(&r);
    char type[40];
    if (!r_cstr(&r, type, sizeof type)) return -1;
    int want = r_u8(&r);
    mg_ssh_chan *ch = c->ch;
    if (!ch || r.err) return -1;
    int ok = 0;
    if (!strcmp(type, "pty-req")) {
        ch->pty = 1;
        ok = 1;
    } else if (!ch->started &&
               (!strcmp(type, "shell") || !strcmp(type, "exec") || !strcmp(type, "subsystem"))) {
        char arg[256] = "";
        if (strcmp(type, "shell") && !r_cstr(&r, arg, sizeof arg)) return -1;
        const mg_ssh_app *app = &mg_ssh_shell_app;
        if (!strcmp(type, "subsystem")) app = !strcmp(arg, "sftp") ? &mg_sftp_app : NULL;
        if (app) {
            ch->app = app;
            ch->st = app->start(ch, strcmp(type, "exec") ? NULL : arg, ch->pty);
            ok = ch->st != NULL;
            ch->started = ok;
        }
        if (ok) say(c, "ssh: %s%s%s", type, arg[0] ? " " : "", arg);
    } else if (!strcmp(type, "window-change") || !strcmp(type, "env")) {
        ok = !strcmp(type, "window-change");
    }
    if (want && chan_reply(c, ok)) return -1;
    return 0;
}

static int on_channel(conn *c, uint8_t t) {
    mg_ssh_chan *ch = c->ch;
    rbuf r = { c->msg, c->msg_len, 1, 0 };
    uint32_t id = r_u32(&r);
    if (!ch || id != 0) {
        disconnect(c, DISC_PROTOCOL_ERROR, "no such channel");
        return -1;
    }
    switch (t) {
    case MSG_CHANNEL_WINDOW_ADJUST: {
        uint32_t more = r_u32(&r);
        if ((uint64_t)ch->peer_window + more > 0xffffffffu) more = 0xffffffffu - ch->peer_window;
        ch->peer_window += more;
        return 0;
    }
    case MSG_CHANNEL_DATA: {
        size_t n;
        const uint8_t *d = r_str(&r, &n);
        if (r.err || n > ch->window) {
            disconnect(c, DISC_PROTOCOL_ERROR, "the client sent past its window");
            return -1;
        }
        ch->window -= (uint32_t)n;
        if (ch->started && !ch->exiting && ch->app->input) ch->app->input(ch->st, d, n);
        else ch->consumed += (uint32_t)n;
        return 0;
    }
    case MSG_CHANNEL_EXTENDED_DATA: {
        r_u32(&r);
        size_t n;
        r_str(&r, &n);
        if (n > ch->window) return -1;
        ch->window -= (uint32_t)n;
        ch->consumed += (uint32_t)n;
        return 0;
    }
    case MSG_CHANNEL_EOF:
        if (ch->started && ch->app->eof) ch->app->eof(ch->st);
        return 0;
    case MSG_CHANNEL_CLOSE:
        ch->close_got = 1;
        if (!ch->close_sent) {
            wbuf b = msg_start(c, MSG_CHANNEL_CLOSE);
            w_u32(&b, ch->peer_id);
            if (msg_send(c, &b)) return -1;
        }
        chan_end(c);
        return 0;
    case MSG_CHANNEL_REQUEST:
        return on_channel_request(c);
    case MSG_CHANNEL_SUCCESS:
    case MSG_CHANNEL_FAILURE:
        return 0;
    }
    return 0;
}

/* ======================================================================
   The connection, start to end
   ====================================================================== */
static int read_version(conn *c) {
    size_t n = 0;
    for (;;) {
        uint8_t ch;
        if (get_all(c, &ch, 1, LOGIN_MS)) return -1;
        if (ch == '\n') break;
        if (n >= sizeof c->v_c - 1) return -1;
        c->v_c[n++] = (char)ch;
    }
    if (n && c->v_c[n - 1] == '\r') n--;
    c->v_c[n] = 0;
    if (strncmp(c->v_c, "SSH-2.0-", 8) && strncmp(c->v_c, "SSH-1.99-", 9)) return -1;
    return 0;
}

static int dispatch(conn *c) {
    uint8_t t = c->msg_len ? c->msg[0] : 0;
    switch (t) {
    case MSG_DISCONNECT:
        return -1;
    case MSG_IGNORE:
    case MSG_DEBUG:
    case MSG_UNIMPLEMENTED:
        return 0;
    case MSG_KEXINIT:
        return key_exchange(c);
    case MSG_SERVICE_REQUEST: {
        rbuf r = { c->msg, c->msg_len, 1, 0 };
        size_t n;
        const uint8_t *s = r_str(&r, &n);
        int ua = s && n == 12 && !memcmp(s, "ssh-userauth", 12);
        if (!ua || c->authed) {
            disconnect(c, DISC_SERVICE_NOT_AVAILABLE, "no such service");
            return -1;
        }
        wbuf b = msg_start(c, MSG_SERVICE_ACCEPT);
        w_cstr(&b, "ssh-userauth");
        return msg_send(c, &b);
    }
    case MSG_USERAUTH_REQUEST:
        if (c->authed) return 0;                 /* RFC 4252 5.1: ignore later ones */
        return on_userauth(c);
    }
    if (!c->authed) {
        disconnect(c, DISC_PROTOCOL_ERROR, "log in first");
        return -1;
    }
    switch (t) {
    case MSG_GLOBAL_REQUEST: {
        rbuf r = { c->msg, c->msg_len, 1, 0 };
        size_t n;
        r_str(&r, &n);
        if (r_u8(&r)) {
            wbuf b = msg_start(c, MSG_REQUEST_FAILURE);
            return msg_send(c, &b);
        }
        return 0;
    }
    case MSG_CHANNEL_OPEN:
        return on_channel_open(c);
    case MSG_CHANNEL_WINDOW_ADJUST:
    case MSG_CHANNEL_DATA:
    case MSG_CHANNEL_EXTENDED_DATA:
    case MSG_CHANNEL_EOF:
    case MSG_CHANNEL_CLOSE:
    case MSG_CHANNEL_REQUEST:
    case MSG_CHANNEL_SUCCESS:
    case MSG_CHANNEL_FAILURE:
        return on_channel(c, t);
    }
    wbuf b = msg_start(c, MSG_UNIMPLEMENTED);
    w_u32(&b, c->in.seq - 1);
    return msg_send(c, &b);
}

int mg_ssh_serve(const mg_ssh_config *cfg, const mg_ssh_io *io) {
    conn *c = mg_ssh_calloc(1, sizeof *c);
    if (!c) return -1;
    c->cfg = cfg;
    c->io = io;
    c->win = cfg->window ? cfg->window : MG_SSH_WINDOW;
    c->maxpkt = cfg->max_packet ? cfg->max_packet : MG_SSH_MAX_PACKET;
    if (c->maxpkt > c->win) c->maxpkt = c->win;
    c->tx_cap = c->maxpkt + TX_EXTRA;
    if (!(c->tx = mg_ssh_malloc(c->tx_cap))) {
        free(c);
        return -1;
    }
    c->login_by = cfg->millis() + LOGIN_MS;
    int clean = 0;
    if (put_all(c, VERSION "\r\n", strlen(VERSION) + 2) || read_version(c)) goto done;
    /* The first key exchange: the client's KEXINIT must come first. */
    if (read_packet(c, LOGIN_MS) || !c->msg_len || c->msg[0] != MSG_KEXINIT) goto done;
    if (key_exchange(c)) goto done;
    for (;;) {
        if (chan_pump(c)) break;
        int r = read_packet(c, IDLE_WAIT_MS);
        if (r == -1) break;
        if (!c->authed && (int32_t)(cfg->millis() - c->login_by) > 0) {
            disconnect(c, DISC_BY_APPLICATION, "took too long to log in");
            break;
        }
        if (r == 0) {
            if (c->msg_len && c->msg[0] == MSG_DISCONNECT) {
                clean = 1;
                break;
            }
            if (dispatch(c)) break;
        }
        if (c->ch && c->ch->started && !c->ch->close_got && c->ch->app->tick)
            c->ch->app->tick(c->ch->st);
        if (c->failed) break;
    }
    if (!c->failed && c->authed) clean = 1;
done:
    chan_end(c);
    crypto_wipe(&c->in, sizeof c->in);
    crypto_wipe(&c->out, sizeof c->out);
    free(c->rx);
    free(c->tx);
    free(c->kexinit_s);
    free(c);
    return clean ? 0 : -1;
}
