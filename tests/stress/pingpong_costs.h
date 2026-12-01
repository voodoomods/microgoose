// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of pingpong_costs.goose: what a round trip through queues is
   made of.
   - A clock: the CPU's cycle counter, read by the task that measures (the
     program's main task, which on the ESP32s is pinned to core 1), and
     samples in nanoseconds in up to four series, for percentiles.
   - Round trips in C, between main and a task at main's priority (as
     bench.c's and the runtime's workers run), each a value sent and the
     same value sent back, in five ways:
       0 xqueue: FreeRTOS queues of depth 4, as bench.c's pingpong;
       1 notify: a value in memory and a task notification each way, the
         least a task can do to wake another;
       2 mg: a one-slot mailbox each way, taken and filled under mg_sync's
         mutex and condition variable, as the runtime's qput and qget do,
         without a queue node to allocate and copy;
       3 sem: a value in memory and a binary semaphore each way;
       4 notify_value: the value in the task notification itself
         (xTaskNotify, overwriting, and xTaskNotifyWait).
     The task is started unpinned (as bench.c's and the runtime's workers
     are), pinned to main's core, or pinned to the other core; the H7 has
     one core, so only the first. Series 0 is the round trip, 1 the send,
     2 the wait for the reply. The task counts the rounds it ran on each
     core.
   - Pieces on one thread, each timed n times: a critical section entered
     and left, a task notification given to itself and taken, a FreeRTOS
     queue send and receive, a mailbox put and get under mg_sync, a queue
     node allocated and freed (where the runtime has a node cache), a
     compare-and-swap as mg_sync does it and one inline, interrupts masked
     and unmasked, a binary semaphore given and taken, and one made in
     static memory and deleted. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#if defined(ESP_PLATFORM)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_cpu.h"
#include "soc/soc.h"
#define PP_BOARD 1
#define PP_CORES portNUM_PROCESSORS
static inline uint32_t pp_cycles(void) { return esp_cpu_get_cycle_count(); }
static inline int pp_core(void) { return (int)esp_cpu_get_core_id(); }
#else
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#define PP_BOARD 2
#define PP_CORES 1
/* DWT's cycle counter, which the port starts at boot. */
static inline uint32_t pp_cycles(void) { return *(volatile uint32_t *)0xE0001004u; }
static inline int pp_core(void) { return 0; }
#endif
#define MG_SYNC_IMPL               /* the declarations only */
#include "mg_sync.h"

int32_t mg_cpu_mhz(void);
extern void *mg_qnode_alloc(size_t n) __attribute__((weak));
extern void mg_qnode_free(void *p) __attribute__((weak));

static int32_t pp_board(void) { return PP_BOARD; }
static int32_t pp_cores(void) { return PP_CORES; }
static int32_t pp_core_id(void) { return pp_core(); }

/* ---- clock and samples ------------------------------------------------- */
#define PP_SERIES 4
#define PP_MAX 1100
static int64_t pp_s[PP_SERIES][PP_MAX];
static int pp_n[PP_SERIES];
static int64_t pp_failed;

static int64_t pp_cyc(void) { return (int64_t)pp_cycles(); }
static int64_t pp_ns(uint32_t cyc) { return (int64_t)cyc * 1000 / mg_cpu_mhz(); }
static void pp_reset(void) { for (int k = 0; k < PP_SERIES; k++) pp_n[k] = 0; }
static void pp_add(int k, uint32_t cyc) { if (pp_n[k] < PP_MAX) pp_s[k][pp_n[k]++] = pp_ns(cyc); }
/* Samples, in series k, the time from t0 to t1 (each a pp_cyc()). */
static void pp_span(int64_t k, int64_t t0, int64_t t1) {
    if (k >= 0 && k < PP_SERIES) pp_add((int)k, (uint32_t)t1 - (uint32_t)t0);
}
/* Samples a time already in nanoseconds. */
static void pp_put_ns(int64_t k, int64_t ns) {
    if (k >= 0 && k < PP_SERIES && pp_n[k] < PP_MAX) pp_s[k][pp_n[k]++] = ns;
}
static int pp_cmp(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}
static int64_t pp_count(int64_t k) { return k >= 0 && k < PP_SERIES ? pp_n[k] : 0; }
/* Series k's p-th percentile in ns, nearest rank; sorts the series. */
static int64_t pp_pct(int64_t k, int64_t p) {
    if (pp_count(k) == 0) return -1;
    qsort(pp_s[k], (size_t)pp_n[k], sizeof pp_s[k][0], pp_cmp);
    int64_t i = (p * pp_n[k] + 99) / 100 - 1;
    return pp_s[k][i < 0 ? 0 : i];
}
static int64_t pp_mean(int64_t k) {
    if (pp_count(k) == 0) return -1;
    int64_t t = 0;
    for (int i = 0; i < pp_n[k]; i++) t += pp_s[k][i];
    return t / pp_n[k];
}
static int64_t pp_failures(void) { return pp_failed; }

/* ---- round trips in C ------------------------------------------------- */
typedef struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    volatile int has;
    int64_t v;
} pp_box;

static void box_init(pp_box *b) {
    mg_mutex_init(&b->m, NULL);
    mg_cond_init(&b->c, NULL);
    b->has = 0;
}
static void box_put(pp_box *b, int64_t v) {
    mg_mutex_lock(&b->m);
    b->v = v;
    b->has = 1;
    mg_mutex_unlock(&b->m);
    mg_cond_signal(&b->c);
}
static int64_t box_get(pp_box *b) {
    mg_mutex_lock(&b->m);
    while (!b->has) mg_cond_wait(&b->c, &b->m);
    b->has = 0;
    int64_t v = b->v;
    mg_mutex_unlock(&b->m);
    return v;
}

static int pp_mode;
static QueueHandle_t pp_qping, pp_qpong;
static pp_box pp_bping, pp_bpong;
static SemaphoreHandle_t pp_sping, pp_spong;
static volatile int64_t pp_slot_ping, pp_slot_pong;
static TaskHandle_t pp_main, pp_task;
static SemaphoreHandle_t pp_done;
static volatile int64_t pp_hits[2];

static void pp_send_ping(int64_t v) {
    switch (pp_mode) {
    case 0: xQueueSend(pp_qping, &v, portMAX_DELAY); break;
    case 1: pp_slot_ping = v; xTaskNotifyGive(pp_task); break;
    case 2: box_put(&pp_bping, v); break;
    case 3: pp_slot_ping = v; xSemaphoreGive(pp_sping); break;
    default: xTaskNotify(pp_task, (uint32_t)v, eSetValueWithOverwrite); break;
    }
}
static int64_t pp_get_pong(void) {
    int64_t v;
    switch (pp_mode) {
    case 0: xQueueReceive(pp_qpong, &v, portMAX_DELAY); return v;
    case 1: ulTaskNotifyTake(pdTRUE, portMAX_DELAY); return pp_slot_pong;
    case 2: return box_get(&pp_bpong);
    case 3: xSemaphoreTake(pp_spong, portMAX_DELAY); return pp_slot_pong;
    default: {
        uint32_t u = 0;
        xTaskNotifyWait(0, 0, &u, portMAX_DELAY);
        return (int32_t)u;
    }
    }
}

static void pp_ponger(void *arg) {
    (void)arg;
    for (;;) {
        int64_t v;
        switch (pp_mode) {
        case 0: xQueueReceive(pp_qping, &v, portMAX_DELAY); break;
        case 1: ulTaskNotifyTake(pdTRUE, portMAX_DELAY); v = pp_slot_ping; break;
        case 2: v = box_get(&pp_bping); break;
        case 3: xSemaphoreTake(pp_sping, portMAX_DELAY); v = pp_slot_ping; break;
        default: {
            uint32_t u = 0;
            xTaskNotifyWait(0, 0, &u, portMAX_DELAY);
            v = (int32_t)u;
            break;
        }
        }
        pp_hits[pp_core() & 1]++;
        switch (pp_mode) {
        case 0: xQueueSend(pp_qpong, &v, portMAX_DELAY); break;
        case 1: pp_slot_pong = v; xTaskNotifyGive(pp_main); break;
        case 2: box_put(&pp_bpong, v); break;
        case 3: pp_slot_pong = v; xSemaphoreGive(pp_spong); break;
        default: xTaskNotify(pp_main, (uint32_t)v, eSetValueWithOverwrite); break;
        }
        if (v < 0) break;
    }
    xSemaphoreGive(pp_done);
    vTaskSuspend(NULL);
}

static int64_t pp_hit(int64_t core) { return core == 0 || core == 1 ? pp_hits[core] : 0; }

/* `where`: 0 unpinned, 1 main's core, 2 the other core. Runs `warm` round
   trips not counted, then n counted (series 0, 1, 2). Returns 0, or -1 if
   that placement doesn't exist here or the task couldn't be made. */
static int32_t pp_c_rounds(int64_t mode, int64_t where, int64_t warm, int64_t n) {
    if (where > 0 && PP_CORES < 2) return -1;
    pp_mode = (int)mode;
    pp_main = xTaskGetCurrentTaskHandle();
    if (!pp_qping) {
        pp_qping = xQueueCreate(4, sizeof(int64_t));
        pp_qpong = xQueueCreate(4, sizeof(int64_t));
        pp_done = xSemaphoreCreateBinary();
    }
    if (!pp_sping) {
        pp_sping = xSemaphoreCreateBinary();
        pp_spong = xSemaphoreCreateBinary();
    }
    box_init(&pp_bping);
    box_init(&pp_bpong);
    pp_hits[0] = pp_hits[1] = 0;
    ulTaskNotifyTake(pdTRUE, 0);
    BaseType_t ok;
    UBaseType_t prio = uxTaskPriorityGet(NULL);      /* main's: 5 on the ESP32s, 1 on the H7 */
#if PP_BOARD == 1
    BaseType_t core = where == 0 ? tskNO_AFFINITY
                    : where == 1 ? (BaseType_t)pp_core() : (BaseType_t)(pp_core() ^ 1);
    ok = xTaskCreatePinnedToCore(pp_ponger, "pp", 8192 / sizeof(StackType_t), NULL, prio, &pp_task, core);
#else
    ok = xTaskCreate(pp_ponger, "pp", 8192 / sizeof(StackType_t), NULL, prio, &pp_task);
#endif
    if (ok != pdPASS) { pp_failed++; return -1; }
    pp_reset();
    for (int64_t r = 0; r < warm + n; r++) {
        uint32_t t0 = pp_cycles();
        pp_send_ping(r);
        uint32_t t1 = pp_cycles();
        int64_t v = pp_get_pong();
        uint32_t t2 = pp_cycles();
        if (v != r) pp_failed++;
        if (r >= warm) {
            pp_add(0, t2 - t0);
            pp_add(1, t1 - t0);
            pp_add(2, t2 - t1);
        }
        if (r + 1 == warm) pp_hits[0] = pp_hits[1] = 0;
    }
    pp_send_ping(-1);
    if (pp_get_pong() != -1) pp_failed++;
    xSemaphoreTake(pp_done, portMAX_DELAY);
    vTaskDelete(pp_task);
    pp_task = NULL;
    return 0;
}

/* ---- pieces on one thread ---------------------------------------------- */
static volatile uintptr_t pp_sink;
#if PP_BOARD == 1
static portMUX_TYPE pp_mux = portMUX_INITIALIZER_UNLOCKED;
#define PP_ENTER() portENTER_CRITICAL(&pp_mux)
#define PP_EXIT()  portEXIT_CRITICAL(&pp_mux)
#else
#define PP_ENTER() taskENTER_CRITICAL()
#define PP_EXIT()  taskEXIT_CRITICAL()
#endif

static void pp_enter_exit(int64_t n) {
    for (int64_t i = 0; i < n; i++) { PP_ENTER(); pp_sink++; PP_EXIT(); }
}
static void pp_notify_self(int64_t n) {
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    for (int64_t i = 0; i < n; i++) { xTaskNotifyGive(me); pp_sink += ulTaskNotifyTake(pdTRUE, 0); }
}
static void pp_xqueue_self(int64_t n) {
    if (!pp_qping) { pp_qping = xQueueCreate(4, sizeof(int64_t)); pp_qpong = xQueueCreate(4, sizeof(int64_t)); pp_done = xSemaphoreCreateBinary(); }
    for (int64_t i = 0; i < n; i++) {
        int64_t v = i;
        xQueueSend(pp_qping, &v, 0);
        xQueueReceive(pp_qping, &v, 0);
        pp_sink += (uintptr_t)v;
    }
}
static void pp_box_self(int64_t n) {
    box_init(&pp_bping);
    for (int64_t i = 0; i < n; i++) { box_put(&pp_bping, i); pp_sink += (uintptr_t)box_get(&pp_bping); }
}
static int32_t pp_have_qnode(void) { return mg_qnode_alloc != NULL && mg_qnode_free != NULL; }
/* A node as qput makes one for an 8-byte message: gs_qnode's 16 bytes (a
   next pointer and an int64_t size) and the message. */
static void pp_qnode(int64_t n) {
    if (!pp_have_qnode()) return;
    for (int64_t i = 0; i < n; i++) {
        void *p = mg_qnode_alloc(16 + 8);
        if (!p) { pp_failed++; return; }
        pp_sink += (uintptr_t)p;
        mg_qnode_free(p);
    }
}
/* mg_sync's and the node cache's compare-and-swap: on the ESP32s ESP-IDF's
   esp_cpu_compare_and_set, which checks for PSRAM, between two memw; on
   the H7 GCC's, sequentially consistent. And on the ESP32s the same done
   inline: the PSRAM check and then the S32C1I instruction. */
static volatile uint32_t pp_word;
#if PP_BOARD == 1
static inline int pp_cas_rt(volatile uint32_t *p, uint32_t old, uint32_t new_) {
    __asm__ __volatile__("memw" ::: "memory");
    int ok = esp_cpu_compare_and_set(p, old, new_);
    __asm__ __volatile__("memw" ::: "memory");
    return ok;
}
static inline int pp_cas_in(volatile uint32_t *p, uint32_t old, uint32_t new_) {
    __asm__ __volatile__("memw" ::: "memory");
    int ok;
    if ((uint32_t)p >= SOC_EXTRAM_DATA_LOW && (uint32_t)p < SOC_EXTRAM_DATA_HIGH) {
        ok = esp_cpu_compare_and_set(p, old, new_);
    } else {
        uint32_t v = new_;
        __asm__ __volatile__("wsr %2, scompare1\n\ts32c1i %0, %1, 0"
                             : "+a"(v) : "a"(p), "a"(old) : "memory");
        ok = v == old;
    }
    __asm__ __volatile__("memw" ::: "memory");
    return ok;
}
#else
static inline int pp_cas_rt(volatile uint32_t *p, uint32_t old, uint32_t new_) {
    return __atomic_compare_exchange_n(p, &old, new_, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
#define pp_cas_in pp_cas_rt
#endif
static void pp_cas(int64_t n) {
    for (int64_t i = 0; i < n; i++) { uint32_t v = pp_word; pp_cas_rt(&pp_word, v, v + 1); }
}
static void pp_cas_inline(int64_t n) {
    for (int64_t i = 0; i < n; i++) { uint32_t v = pp_word; pp_cas_in(&pp_word, v, v + 1); }
}
static int64_t pp_cas_count(void) { return pp_word; }
static void pp_mask(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        UBaseType_t m = portSET_INTERRUPT_MASK_FROM_ISR();
        pp_sink++;
        portCLEAR_INTERRUPT_MASK_FROM_ISR(m);
    }
}
static void pp_sem_self(int64_t n) {
    if (!pp_sping) { pp_sping = xSemaphoreCreateBinary(); pp_spong = xSemaphoreCreateBinary(); }
    for (int64_t i = 0; i < n; i++) { xSemaphoreGive(pp_sping); pp_sink += xSemaphoreTake(pp_sping, 0); }
}
static StaticSemaphore_t pp_sbuf;
static void pp_sem_static(int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        SemaphoreHandle_t h = xSemaphoreCreateBinaryStatic(&pp_sbuf);
        pp_sink += (uintptr_t)h;
        vSemaphoreDelete(h);
    }
}
static void pp_loop(int64_t n) {
    for (int64_t i = 0; i < n; i++) pp_sink += (uintptr_t)i;
}
