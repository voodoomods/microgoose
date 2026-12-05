// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of crc_costs.goose: the suite's crc32 in C, as bench/c/bench.c
   has it, and with Goose's 64-bit loop counters, on a C buffer of its own
   filled as the suite fills BUF.

     1 c_ref     as bench/c: int counters
     2 c_k64     the bit counter (`for k in 8`) an int64_t, counting up with
                   ++ as Goose's does, and nothing else
     3 c_i64     both counters int64_t, as Goose's C has them

   Goose's release C (GS_DEBUG 0, as MicroGoose builds it) counts a `for`
   loop up from 0 with ++ in an int64_t, its bound in a variable set just
   before the loop. Variant 3 does the same. */
#include <stdint.h>

#define CC_N 16384

static uint8_t cc_buf[CC_N];

static void cc_fill(void) {
    uint32_t s = 1;
    for (int i = 0; i < CC_N; i++) { s = s * 1103515245u + 12345u; cc_buf[i] = (uint8_t)(s >> 16); }
}

/* 1 c_ref */
static __attribute__((noinline)) uint32_t cc_crc1(void) {
    uint32_t c = 0xFFFFFFFFu;
    for (int i = 0; i < CC_N; i++) {
        c ^= cc_buf[i];
        for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}

/* 2 c_k64 */
static __attribute__((noinline)) uint32_t cc_crc2(void) {
    uint32_t c = 0xFFFFFFFFu;
    for (int i = 0; i < CC_N; i++) {
        c ^= cc_buf[i];
        for (int64_t k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}

/* 3 c_i64: Goose's shape, bound variables and all */
static __attribute__((noinline)) uint32_t cc_crc3(void) {
    uint32_t c = 0xFFFFFFFFu;
    int64_t n = CC_N, eight;
    for (int64_t i = 0; i < n; i++) {
        c = (uint32_t)(c ^ cc_buf[i]);
        eight = 8;
        for (int64_t k = 0; k < eight; k++) {
            if ((uint8_t)(!((uint32_t)(c & 1u) == 0u)))
                c = (uint32_t)((uint32_t)((uint64_t)c >> 1) ^ 0xEDB88320u);
            else
                c = (uint32_t)((uint64_t)c >> 1);
        }
    }
    return ~c;
}

/* The CRC of variant v (1 to 3), as an i64 for the Goose side. */
static int64_t cc_crc(int64_t v) {
    if (v == 1) return cc_crc1();
    if (v == 2) return cc_crc2();
    return cc_crc3();
}
