// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: a cache for the runtime's queue nodes.

   Each queue message is a node that qput mallocs and the receiver frees
   once it has copied the value out. A malloc and free of a 32-byte node
   cost about 6.2 µs together on the S3, 9.9 µs on the WROOM, 0.95 µs on
   the H7 and 3.7 to 4.0 µs on the Pico 2 W (tests/stress/alloc_costs.goose):
   ESP-IDF's search for a heap and the locks around it, and on the Pico
   newlib's lock, which suspends the scheduler. Here, nodes up to
   MG_QNODE_MAX bytes, header included, come from chunks the cache keeps,
   one size class for each 16 bytes:

   - A free pushes the node onto its class's shared list with one
     compare-and-swap, from any task on any core.
   - An alloc pops from its core's own list, with this core's interrupts
     masked so that no other task runs here meanwhile. When that list is
     empty it takes the whole shared list in one compare-and-swap.
     Nothing takes a single node off the shared list, which is what lets
     a lock-free list hand back a node that's in use (the ABA problem).
   - When both are empty, it mallocs a chunk and cuts it into nodes. It
     takes no chunk that would make the chunks hold more than
     1/MG_QNODE_SHARE of the memory that would be free without them
     (internal RAM on ESP-IDF, mg_free_heap() elsewhere), nor more than
     MG_QNODE_CHUNKS chunks. Past either, nodes come from malloc as
     before. Chunks are kept until reset.

   How big the chunks are depends on the cores:

   - One core (the H7, the Pico 2 W): a class's first chunk is
     MG_QNODE_FIRST bytes and each next one twice the one before, up to
     MG_QNODE_BIG. There a worker that sends keeps the CPU while the
     receiver waits at the same priority, so most of a burst waits at
     once: in queue_2000 on the Pico 2 W more than 1,280 nodes did, and
     with the cache at 128 of them, each of the others cost about 3.6 µs
     more (bench/results/probes/20261205-pico-crc-queue). A program that
     sends a few messages of a size keeps 512 bytes for them; a burst can
     leave up to the share taken.
   - Two cores (the ESP32s): 8 chunks of 512 bytes, 4 KB in all. There
     the receiver runs on the other core, so fewer messages wait at once.
     Grown as on one core, the cache made queue_2000 in the benchmark
     suite 1.4% faster on the S3 and 0.7% on the WROOM, and kept 20 KB
     more internal RAM, which on the S3 is where workers' data stacks and
     globals go while 64 KB of it stays free (mg_compat.c). With chunks
     of one size, a free looks through them oldest first, as before: the
     hint the doubling chunks use cost queue_2000 1.5 to 1.7% there
     (docs/benchmarks/optimizations.md, section 13).

   A free recognizes the cache's nodes by address: the runtime and the
   program free with mg_qnode_free (mg_qnode.h), and anything outside the
   chunks goes on to the C library's free. ESP-IDF builds this in the
   component; the other ports get a copy (core.py). */
#define MG_QNODE_IMPL
#include "mg_qnode.h"

#include <stdint.h>
#include <stdlib.h>

#ifndef MG_QNODE_FIRST
#define MG_QNODE_FIRST  512           /* bytes: a class's first chunk */
#endif
#ifdef ESP_PLATFORM                   /* two cores: 8 chunks of 512 bytes */
#define QNODE_BIG       512
#define QNODE_CHUNKS    8
#else                                 /* one core: chunks that double */
#define QNODE_BIG       8192
#define QNODE_CHUNKS    32
#endif
#ifndef MG_QNODE_BIG
#define MG_QNODE_BIG    QNODE_BIG     /* bytes: the largest chunk */
#endif
#ifndef MG_QNODE_CHUNKS
#define MG_QNODE_CHUNKS QNODE_CHUNKS  /* chunks in all */
#endif
#ifndef MG_QNODE_SHARE
#define MG_QNODE_SHARE  4             /* at most a quarter of what would be free */
#endif
#define MG_QNODE_MAX    128           /* bytes: a 16-byte header and the value */
#define CLASSES         (MG_QNODE_MAX / 16)
/* Once the share has stopped the cache, the nodes that come from malloc
   before it looks at the heap again: the look costs a lock on newlib. */
#define RECHECK         64

_Static_assert(sizeof(void *) == 4, "pointers go through a 32-bit compare-and-swap");

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "soc/soc.h"
#include "xt_utils.h"

#define CORES portNUM_PROCESSORS
#define heap_free() heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define core() ((unsigned)esp_cpu_get_core_id())
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define LOCK()   portENTER_CRITICAL(&s_mux)
#define UNLOCK() portEXIT_CRITICAL(&s_mux)
#define fence()  __asm__ __volatile__("memw" ::: "memory")

/* As mg_sync.c: the chip's compare-and-swap, inline, in internal RAM, and
   ESP-IDF's in PSRAM; between memory barriers. */
static inline int cas(volatile uint32_t *p, uint32_t old, uint32_t new_) {
    fence();
    int ok;
#if CONFIG_SPIRAM
    if ((uint32_t)p - SOC_EXTRAM_DATA_LOW < SOC_EXTRAM_DATA_HIGH - SOC_EXTRAM_DATA_LOW)
        ok = esp_cpu_compare_and_set(p, old, new_);
    else
#endif
        ok = xt_utils_compare_and_set(p, old, new_);
    fence();
    return ok;
}

#else  /* the H7 and the Pico 2 W: one core */
#include "FreeRTOS.h"
#include "task.h"

int32_t mg_free_heap(void);                 /* the port's (mg_h7.c, mg_hal.c) */
static size_t heap_free(void) {
    int32_t f = mg_free_heap();
    return f > 0 ? (size_t)f : 0;
}

#define CORES 1
#define core() 0u
#define LOCK()   taskENTER_CRITICAL()
#define UNLOCK() taskEXIT_CRITICAL()
#define fence()  __atomic_thread_fence(__ATOMIC_SEQ_CST)
static inline int cas(volatile uint32_t *p, uint32_t old, uint32_t new_) {
    return __atomic_compare_exchange_n(p, &old, new_, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
#endif

typedef struct blk { struct blk *next; } blk;

static blk *volatile s_shared[CLASSES];     /* freed nodes, from any core */
static blk *s_mine[CORES][CLASSES];         /* each core's, under its mask */
static uint32_t s_hits[CORES], s_full[CORES];   /* likewise */

/* The chunks, in the order they were taken. An entry is written before
   the count that covers it, and never changes after. s_lo and s_hi bound
   them all: s_lo only goes down and s_hi only up, so a free that reads
   one before a new chunk's update and the other after still sees a range
   that holds every chunk its node could be from. */
static struct { uintptr_t lo; uint32_t size, cls; } s_chunk[MG_QNODE_CHUNKS];
static volatile uint32_t s_nchunks;
static volatile uintptr_t s_lo = UINTPTR_MAX, s_hi;
static volatile uint32_t s_fallbacks, s_large;
static uint32_t s_bytes;                     /* the chunks' bytes, under LOCK */
static uint8_t s_grown[CLASSES];             /* each class's chunks, under LOCK */
/* Fallbacks left before the share is looked at again (RECHECK). Read and
   counted down without a lock: a lost update only moves the next look,
   by at most RECHECK fallbacks. */
static volatile uint32_t s_skip;
#if MG_QNODE_FIRST != MG_QNODE_BIG
/* The chunk a free last found its node in, looked at first: a burst's
   nodes come back in the order they went out, mostly from one chunk.
   Only ever an index below s_nchunks, so a stale one only costs a look. */
static volatile uint32_t s_hint;
#endif

static inline int cas_ptr(blk *volatile *p, blk *old, blk *new_) {
    return cas((volatile uint32_t *)p, (uint32_t)(uintptr_t)old, (uint32_t)(uintptr_t)new_);
}

static void count(volatile uint32_t *p) {
    uint32_t v;
    do { v = *p; } while (!cas(p, v, v + 1));
}

/* Takes the whole list. A push in between makes the swap fail and retry;
   nothing else changes the list, so what it takes is the list as it is. */
static blk *take_all(blk *volatile *top) {
    blk *h;
    do { h = *top; } while (h && !cas_ptr(top, h, NULL));
    return h;
}

/* A new chunk for class c: one node for the caller, the rest for this
   core's list. NULL when the cache may take no more (the share or the
   table), or the heap has no room for the chunk. */
static void *grow(unsigned c) {
    if (s_nchunks >= MG_QNODE_CHUNKS) return NULL;
    uint32_t bytes = MG_QNODE_FIRST;
    for (uint32_t g = s_grown[c]; g && bytes < MG_QNODE_BIG; g--) bytes *= 2;
    if (bytes > MG_QNODE_BIG) bytes = MG_QNODE_BIG;
    /* Read without the lock: two tasks growing at once can go past the
       share by a chunk. */
    size_t held = s_bytes;
    if ((held + bytes) * MG_QNODE_SHARE > heap_free() + held) {
        s_skip = RECHECK;
        return NULL;
    }
    uint8_t *m = (uint8_t *)malloc(bytes);
    if (!m) {
        s_skip = RECHECK;
        return NULL;
    }
    int ok = 0;
    LOCK();
    uint32_t i = s_nchunks;
    if (i < MG_QNODE_CHUNKS) {
        s_chunk[i].lo = (uintptr_t)m;
        s_chunk[i].size = bytes;
        s_chunk[i].cls = c;
        if ((uintptr_t)m < s_lo) s_lo = (uintptr_t)m;
        if ((uintptr_t)m + bytes > s_hi) s_hi = (uintptr_t)m + bytes;
        s_bytes += bytes;
        if (s_grown[c] < 255) s_grown[c]++;
        fence();
        s_nchunks = i + 1;
        ok = 1;
    }
    UNLOCK();
    if (!ok) {                   /* another task took the last one first */
        free(m);
        return NULL;
    }
    /* Nodes 8-aligned, as the C library's malloc gives them. */
    uintptr_t size = (uintptr_t)(c + 1) * 16;
    uintptr_t at = ((uintptr_t)m + 7) & ~(uintptr_t)7, end = (uintptr_t)m + bytes;
    blk *first = (blk *)at, *head = NULL, *tail = NULL;
    for (uintptr_t p = at + size; p + size <= end; p += size) {
        blk *b = (blk *)p;
        b->next = NULL;
        if (tail) tail->next = b; else head = b;
        tail = b;
    }
    if (head) {
        UBaseType_t s = portSET_INTERRUPT_MASK_FROM_ISR();
        unsigned k = core();
        tail->next = s_mine[k][c];
        s_mine[k][c] = head;
        portCLEAR_INTERRUPT_MASK_FROM_ISR(s);
    }
    return first;
}

void *mg_qnode_alloc(size_t n) {
    if (n - 1 >= MG_QNODE_MAX) {             /* n is at least the 16-byte header */
        count(&s_large);
        return malloc(n);
    }
    unsigned c = (unsigned)(n - 1) / 16;
    /* Masked, no other task runs on this core, so this core's list is ours
       and the task can't move to the other core under us. */
    UBaseType_t s = portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned k = core();
    blk *b = s_mine[k][c];
    if (!b) b = take_all(&s_shared[c]);
    int full = 0;
    if (b) {
        s_mine[k][c] = b->next;
        s_hits[k]++;
    } else {
        /* Read once: read twice, the other core could take it to 0 in
           between, and this core's count down would wrap it. */
        uint32_t skip = s_skip;
        if (s_nchunks >= MG_QNODE_CHUNKS || skip) {
            if (skip) s_skip = skip - 1;
            s_full[k]++;         /* counted here, where it costs nothing */
            full = 1;
        }
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(s);
    if (b) return b;
    if (!full) {
        void *p = grow(c);
        if (p) return p;
        count(&s_fallbacks);
    }
    return malloc(n);
}

void mg_qnode_free(void *p) {
    uintptr_t a = (uintptr_t)p, lo = s_lo, hi = s_hi;
    if (a - lo >= hi - lo) {                 /* outside every chunk */
        free(p);
        return;
    }
#if MG_QNODE_FIRST == MG_QNODE_BIG
    /* Chunks of one size, MG_QNODE_CHUNKS at most: oldest first. Their
       nodes come back mixed, and the hint below cost more than it saved. */
    uint32_t n = s_nchunks, i;
    for (i = 0; i < n; i++)
        if (a - s_chunk[i].lo < MG_QNODE_BIG) break;
    if (i >= n) {                            /* between the chunks */
        free(p);
        return;
    }
#else
    uint32_t n = s_nchunks, i = s_hint;
    if (i >= n || a - s_chunk[i].lo >= s_chunk[i].size) {
        /* Newest first: the newest chunks are the largest. */
        for (i = n; i-- > 0;)
            if (a - s_chunk[i].lo < s_chunk[i].size) break;
        if (i >= n) {                        /* between the chunks */
            free(p);
            return;
        }
        s_hint = i;
    }
#endif
    blk *b = (blk *)p, *h;
    blk *volatile *top = &s_shared[s_chunk[i].cls];
    do { h = *top; b->next = h; } while (!cas_ptr(top, h, b));
}

void mg_qnode_get_stats(mg_qnode_stats *s) {
    uint32_t hits = 0, full = 0;
    for (unsigned k = 0; k < CORES; k++) {
        hits += s_hits[k];
        full += s_full[k];
    }
    s->chunks = s_nchunks;
    s->max_chunks = MG_QNODE_CHUNKS;
    s->bytes = s_bytes;
    s->cached = hits + s_nchunks;            /* a new chunk's first node too */
    s->fallbacks = s_fallbacks + full;
    s->large = s_large;
}
