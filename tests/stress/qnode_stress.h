// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of qnode_stress.goose: the queue node cache's counters, a
   heap check, and frees of blocks that aren't the cache's. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mg_qnode.h"
#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

static int64_t qn_stats(int64_t what) {
    mg_qnode_stats s;
    mg_qnode_get_stats(&s);
    switch (what) {
    case 0: return s.chunks;
    case 1: return s.max_chunks;
    case 2: return s.chunk_bytes;
    case 3: return s.cached;
    case 4: return s.fallbacks;
    default: return s.large;
    }
}

/* 1 if the heap checks out, 0 if not; -1 on the H7, whose C library has no
   such check. */
static int64_t qn_heap_ok(void) {
#if defined(ESP_PLATFORM)
    return heap_caps_check_integrity_all(true) ? 1 : 0;
#else
    return -1;
#endif
}

/* Blocks from malloc, calloc and realloc, some of them a queue node's
   size, given to the cache's free while it holds nodes: each must go on
   to the C library's. Returns how many bytes came back changed before
   their free, or -1 if the heap ran out. */
static int64_t qn_foreign(int64_t rounds) {
    static const size_t sizes[] = { 1, 16, 24, 32, 48, 64, 128, 200, 512, 600 };
    enum { N = sizeof sizes / sizeof sizes[0] };
    int64_t bad = 0;
    for (int64_t r = 0; r < rounds; r++) {
        uint8_t *p[N];
        size_t n[N];
        for (int i = 0; i < N; i++) {
            n[i] = sizes[i];
            p[i] = (uint8_t *)(i % 3 == 1 ? calloc(1, n[i]) : malloc(n[i]));
            if (!p[i]) return -1;
        }
        n[0] = 40;                              /* grown in place or moved */
        p[0] = (uint8_t *)realloc(p[0], n[0]);
        if (!p[0]) return -1;
        for (int i = 0; i < N; i++) memset(p[i], (int)(i + r) & 0xFF, n[i]);
        for (int i = N - 1; i >= 0; i--) {
            for (size_t j = 0; j < n[i]; j++) bad += p[i][j] != ((i + r) & 0xFF);
            mg_qnode_free(p[i]);
        }
        mg_qnode_free(NULL);
    }
    return bad;
}
