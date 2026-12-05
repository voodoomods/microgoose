// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of spawn_costs.goose: what a spawn and wait is made of.
   - Samples: the program's spawn-and-wait times, for percentiles.
   - Where memory lands: internal RAM or PSRAM, for a calloc of a size.
   - Pieces, each timed n times: calloc and free of a worker's copy of the
     globals, from where calloc puts it, from internal RAM and from PSRAM;
     memset of the same size; an empty pthread and an empty FreeRTOS task,
     each started and waited for.
   - Marks: a runtime built with the spawn marks (an experiment patch to
     the generated runtime, kept with its results) stamps the time at each
     step of a spawn in mg_spawn_mark[]. Without the patch the weak
     symbols are null and the marks are left out. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#define SP_BOARD 1
#else
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#define SP_BOARD 2
#endif

static int32_t sp_board(void) { return SP_BOARD; }

/* ---- samples --------------------------------------------------------- */
#define SP_MAX 512
static int64_t sp_s[SP_MAX];
static int sp_n;
static void sp_reset_samples(void) { sp_n = 0; }
static void sp_sample(int64_t dt) { if (sp_n < SP_MAX) sp_s[sp_n++] = dt; }
static int sp_cmp(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}
/* The p-th percentile, nearest rank; sorts the samples. */
static int64_t sp_pct(int64_t p) {
    if (!sp_n) return -1;
    qsort(sp_s, (size_t)sp_n, sizeof sp_s[0], sp_cmp);
    int64_t i = (p * sp_n + 99) / 100 - 1;
    return sp_s[i < 0 ? 0 : i];
}
static int64_t sp_mean_x100(void) {
    int64_t t = 0;
    for (int i = 0; i < sp_n; i++) t += sp_s[i];
    return sp_n ? t * 100 / sp_n : -1;
}

/* ---- where memory lands ---------------------------------------------- */
/* 1 internal RAM, 2 PSRAM, 3 elsewhere, 0 refused. */
static int64_t sp_where(const void *p) {
    if (!p) return 0;
#if SP_BOARD == 1
    if (esp_ptr_external_ram(p)) return 2;
    if (esp_ptr_internal(p)) return 1;
    return 3;
#else
    return 1;
#endif
}
static int64_t sp_where_calloc(int64_t n) {
    void *p = calloc(1, (size_t)n);
    int64_t w = sp_where(p);
    free(p);
    return w;
}
static int64_t sp_internal_free(void) {
#if SP_BOARD == 1
    return (int64_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    return -1;
#endif
}

/* ---- pieces ------------------------------------------------------------ */
static volatile uintptr_t sp_sink;
static int64_t sp_failed;
static int64_t sp_failures(void) { return sp_failed; }

/* where: 0 as calloc chooses, 1 internal RAM, 2 PSRAM (the ESP32s; the
   H7 has one heap, so every `where` is calloc there). */
static void *sp_alloc(int64_t n, int64_t where, int zero) {
#if SP_BOARD == 1
    if (where == 1) return zero ? heap_caps_calloc(1, (size_t)n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
                                : heap_caps_malloc((size_t)n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (where == 2) return zero ? heap_caps_calloc(1, (size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                                : heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    (void)where;
#endif
    return zero ? calloc(1, (size_t)n) : malloc((size_t)n);
}
static void sp_calloc_free(int64_t n, int64_t where, int64_t reps) {
    for (int64_t i = 0; i < reps; i++) {
        void *p = sp_alloc(n, where, 1);
        if (!p) { sp_failed++; return; }
        sp_sink += (uintptr_t)p;
        free(p);
    }
}
static void sp_malloc_free(int64_t n, int64_t where, int64_t reps) {
    for (int64_t i = 0; i < reps; i++) {
        void *p = sp_alloc(n, where, 0);
        if (!p) { sp_failed++; return; }
        sp_sink += (uintptr_t)p;
        free(p);
    }
}
/* memset at every start offset 0 to 7 and length 0 to 200, with three
   byte values, between guard bytes: how many bytes came out wrong. The
   H7's port has its own memset; the ESP32s use ESP-IDF's. */
static int64_t sp_memset_check(void) {
    static uint8_t buf[8 + 200 + 16];
    static const int vals[] = { 0, 0xA5, 0x1FF };   /* 0x1FF: only the low byte counts */
    int64_t bad = 0;
    for (int v = 0; v < 3; v++)
        for (size_t off = 0; off < 8; off++)
            for (size_t n = 0; n <= 200; n++) {
                for (size_t i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(i * 7 + 1);
                void *r = memset(buf + 8 + off, vals[v], n);
                if (r != buf + 8 + off) bad++;
                for (size_t i = 0; i < sizeof buf; i++) {
                    int inside = i >= 8 + off && i < 8 + off + n;
                    uint8_t want = inside ? (uint8_t)vals[v] : (uint8_t)(i * 7 + 1);
                    bad += buf[i] != want;
                }
            }
    return bad;
}

static void sp_memset(int64_t n, int64_t where, int64_t reps) {
    uint8_t *p = sp_alloc(n, where, 0);
    if (!p) { sp_failed++; return; }
    for (int64_t i = 0; i < reps; i++) { memset(p, (int)i, (size_t)n); sp_sink += p[i % n]; }
    free(p);
}

static SemaphoreHandle_t sp_sem;
static void sp_sem_init(void) { if (!sp_sem) sp_sem = xSemaphoreCreateBinary(); }

/* An empty pthread, started detached as the runtime starts a worker, and
   waited for with a semaphore. */
static void *sp_empty_thread(void *a) { (void)a; xSemaphoreGive(sp_sem); return NULL; }
static void sp_pthread(int64_t reps) {
    sp_sem_init();
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    for (int64_t i = 0; i < reps; i++) {
        pthread_t h;
        if (pthread_create(&h, &at, sp_empty_thread, NULL)) { sp_failed++; break; }
        xSemaphoreTake(sp_sem, portMAX_DELAY);
    }
    pthread_attr_destroy(&at);
}

/* An empty task, as bench.c's spawn and join start and end one: a 16 KB
   stack at priority 5, deleted by the task that waited for it. */
static void sp_empty_task(void *a) { (void)a; xSemaphoreGive(sp_sem); vTaskSuspend(NULL); }
static void sp_task(int64_t reps) {
    sp_sem_init();
    for (int64_t i = 0; i < reps; i++) {
        TaskHandle_t h;
        if (xTaskCreate(sp_empty_task, "sp", 16384 / sizeof(StackType_t), NULL, 5, &h) != pdPASS) {
            sp_failed++;
            break;
        }
        xSemaphoreTake(sp_sem, portMAX_DELAY);
        vTaskDelete(h);
    }
}

/* ---- the pool ------------------------------------------------------------
   How many workers ran on a parked thread (mg_compat.c, on the ESP32s),
   or -1 where the runtime has no pool. */
extern unsigned mg_parked_runs(void) __attribute__((weak));
static int64_t sp_parked_runs(void) { return mg_parked_runs ? (int64_t)mg_parked_runs() : -1; }

/* ---- marks -------------------------------------------------------------- */
extern volatile uint32_t mg_spawn_mark[16] __attribute__((weak));
extern const uint32_t mg_spawn_mark_per_us __attribute__((weak));
static int64_t sp_msum[16], sp_mcnt[16];
static int32_t sp_marks_on(void) { return &mg_spawn_mark[0] != NULL && &mg_spawn_mark_per_us != NULL; }
static void sp_mark_clear(void) {
    for (int k = 0; k < 16; k++) sp_msum[k] = sp_mcnt[k] = 0;
}
static void sp_mark_reset(void) {
    if (!sp_marks_on()) return;
    for (int k = 0; k < 16; k++) mg_spawn_mark[k] = 0;
}
/* Each mark's time after mark 0 (the spawn's start), summed. */
static void sp_mark_take(void) {
    if (!sp_marks_on() || !mg_spawn_mark[0]) return;
    uint32_t t0 = mg_spawn_mark[0];
    for (int k = 1; k < 16; k++) {
        if (!mg_spawn_mark[k]) continue;
        sp_msum[k] += (int32_t)(mg_spawn_mark[k] - t0);
        sp_mcnt[k]++;
    }
}
static int64_t sp_mark_count(int64_t k) { return k >= 0 && k < 16 ? sp_mcnt[k] : 0; }
/* The mean, in hundredths of a microsecond. */
static int64_t sp_mark_mean_x100(int64_t k) {
    if (k < 0 || k >= 16 || !sp_mcnt[k] || !sp_marks_on()) return -1;
    return sp_msum[k] * 100 / (sp_mcnt[k] * (int64_t)mg_spawn_mark_per_us);
}
