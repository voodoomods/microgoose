// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: queue nodes from a cache (mg_qnode.c).

   The runtime and the generated program include this right after the
   runtime's queue declarations (core.py adds the line). From there on in
   those two files, qput takes its node from mg_qnode_alloc and every free,
   a node's or not, goes to mg_qnode_free, which hands whatever isn't the
   cache's to the C library's free. Nothing else's calls change. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

void *mg_qnode_alloc(size_t n);
void mg_qnode_free(void *p);

/* What the cache has done since reset, for probes and tests. */
typedef struct mg_qnode_stats {
    uint32_t chunks;       /* chunks taken from the heap, never given back */
    uint32_t max_chunks;   /* MG_QNODE_CHUNKS */
    uint32_t bytes;        /* the chunks' bytes, all together */
    uint32_t cached;       /* nodes that came from the cache */
    uint32_t fallbacks;    /* nodes that came from malloc: the cache was full */
    uint32_t large;        /* nodes that came from malloc: over MG_QNODE_MAX bytes */
} mg_qnode_stats;
void mg_qnode_get_stats(mg_qnode_stats *s);

#ifndef MG_QNODE_IMPL
#define free(p) mg_qnode_free(p)
#endif
