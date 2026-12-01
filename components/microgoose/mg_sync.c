// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the runtime's mutexes and condition variables, on FreeRTOS.

   The runtime takes a mutex twice and signals a condition variable once
   for each queue message. With ESP-IDF's pthreads, on the S3, a lock and
   unlock cost about 1,000 cycles (a FreeRTOS mutex), and a signal with
   nobody waiting about 1,400 (it takes a lock of its own). Here:

   - A mutex is its pthread word: 0, or 0xFFFFFFFF (the static
     initializer), when free; 1 when held; 2 when held and a task may be
     waiting for it. Taking a free one, and giving one back that no task
     waits for, are one compare-and-swap each.
   - A condition variable's word counts the tasks waiting on it, so a
     signal with nobody waiting is one load.
   - A task that has to wait joins one list, shared by every mutex and
     condition variable and kept under a critical section, and sleeps
     until a wake takes it off the list: on ESP-IDF on a binary semaphore
     of its own, on the H7 on its task notification.
   - On the ESP32s, before a lock sleeps, it watches the mutex for a few
     microseconds while it's held and nobody waits for it (spin()).

   There's no priority inheritance: every Goose task runs at one priority.
   Timed waits take a deadline on CLOCK_MONOTONIC, the clock the runtime
   gives them, and never end before it.

   ESP-IDF builds this in the component. The H7, which has no pthreads of
   its own, gets a copy (core.py), and pthread's names there are these
   functions too. */
#define MG_SYNC_IMPL
#include "mg_sync.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "soc/soc.h"
#include "xt_utils.h"

/* A waiter sleeps on a binary semaphore: on ESP-IDF a task blocked on a
   semaphore wakes sooner, woken from the other core, than one blocked on
   its task notification (tests/stress/pingpong_costs.goose). */
#define MG_SEM 1

/* How long a lock watches a held mutex before it sleeps (spin()): on two
   cores only, where the holder can run meanwhile. */
#if portNUM_PROCESSORS > 1
#define SPIN_NS 4000
#else
#define SPIN_NS 0
#endif

/* Compare-and-swap, between memory barriers: the chip's own instruction,
   inline, in internal RAM; in PSRAM, where that doesn't work and a queue
   can be, ESP-IDF's esp_cpu_compare_and_set, which takes a lock there. */
static inline int cas(volatile uint32_t *p, uint32_t old, uint32_t new_) {
    __asm__ __volatile__("memw" ::: "memory");
    int ok;
#if CONFIG_SPIRAM
    if ((uint32_t)p - SOC_EXTRAM_DATA_LOW < SOC_EXTRAM_DATA_HIGH - SOC_EXTRAM_DATA_LOW)
        ok = esp_cpu_compare_and_set(p, old, new_);
    else
#endif
        ok = xt_utils_compare_and_set(p, old, new_);
    __asm__ __volatile__("memw" ::: "memory");
    return ok;
}

/* The critical section: this core's interrupts masked, so nothing else
   runs here, and a word in internal RAM taken with the compare-and-swap,
   so the other core waits. That is what ESP-IDF's portENTER_CRITICAL
   does, with bookkeeping that makes it cost about 790 ns entered and left
   on the S3 (pingpong_costs). It doesn't nest, and is held only for a few
   steps; FreeRTOS calls in it (the wake's give) take ESP-IDF's own locks
   inside it, never the other way round. */
static volatile uint32_t s_lock;
static UBaseType_t s_masked[portNUM_PROCESSORS];
static inline void enter(void) {
    UBaseType_t m = portSET_INTERRUPT_MASK_FROM_ISR();
    while (!xt_utils_compare_and_set(&s_lock, 0, 1)) {}
    __asm__ __volatile__("memw" ::: "memory");
    s_masked[esp_cpu_get_core_id()] = m;
}
static inline void leave_cs(void) {
    UBaseType_t m = s_masked[esp_cpu_get_core_id()];
    __asm__ __volatile__("memw" ::: "memory");
    s_lock = 0;
    __asm__ __volatile__("memw" ::: "memory");
    portCLEAR_INTERRUPT_MASK_FROM_ISR(m);
}
#define ENTER() enter()
#define EXIT()  leave_cs()
#define tasks_running() 1        /* app_main runs the program in a task */
#define after_wait()    ((void)0)

#else  /* the H7: one core */
#include "FreeRTOS.h"
#include "task.h"

#define MG_SEM 0                         /* the task notification is faster here */
#define SPIN_NS 0                        /* one core: the holder can't run meanwhile */
#define ENTER() taskENTER_CRITICAL()
#define EXIT()  taskEXIT_CRITICAL()
static inline int cas(volatile uint32_t *p, uint32_t old, uint32_t new_) {
    return __atomic_compare_exchange_n(p, &old, new_, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
int mg_port_tasks_running(void);       /* mg_h7.c */
void mg_port_after_wait(void);
#define tasks_running() mg_port_tasks_running()
#define after_wait()    mg_port_after_wait()
#endif

#define UNSET 0xFFFFFFFFu                /* PTHREAD_{MUTEX,COND}_INITIALIZER */
#define NS_PER_TICK (1000000000LL / configTICK_RATE_HZ)

typedef struct mg_waiter {
    struct mg_waiter *next;
    volatile uint32_t *on;               /* the mutex or condition variable */
    int cond;                            /* `on` is a condition variable's count */
    volatile int woken;                  /* a wake took it off the list and notified it */
#if MG_SEM
    struct mg_sem *sem;
#else
    TaskHandle_t task;
#endif
} mg_waiter;

/* The tasks waiting, oldest first. Under ENTER, as is the writing of a
   waiter's `woken`. */
static mg_waiter *s_head, *s_tail;

#if MG_SEM
/* The semaphores, each used by one wait at a time and kept for the next:
   as many as tasks have waited at once. The free ones are a list that a
   wait takes one from under ENTER (so one at a time, and a node can't
   come back while another takes it) and gives it back to with a
   compare-and-swap, without ENTER. A semaphore goes back empty: its wait
   took the wake's give, or nothing gave. */
typedef struct mg_sem {
    struct mg_sem *next;
    SemaphoreHandle_t h;
    StaticSemaphore_t mem;
} mg_sem;
static mg_sem *volatile s_sems;

static inline int cas_sem(mg_sem *volatile *p, mg_sem *old, mg_sem *new_) {
    return cas((volatile uint32_t *)p, (uint32_t)(uintptr_t)old, (uint32_t)(uintptr_t)new_);
}
static void sem_put(mg_sem *m) {
    mg_sem *h;
    do { h = s_sems; m->next = h; } while (!cas_sem(&s_sems, h, m));
}
#endif

/* What a waiter sleeps on. w_ready, under ENTER, readies it to sleep, or
   returns 0 when it needs w_more first, outside ENTER. w_end once it's off
   the list and done. */
static int w_ready(mg_waiter *w) {
#if MG_SEM
    if (w->sem) return 1;
    for (mg_sem *h; (h = s_sems);)
        if (cas_sem(&s_sems, h, h->next)) {
            w->sem = h;
            return 1;
        }
    return 0;
#else
    w->task = xTaskGetCurrentTaskHandle();
    return 1;
#endif
}
static void w_more(mg_waiter *w) {
#if MG_SEM
    mg_sem *m = (mg_sem *)malloc(sizeof *m);
    if (m) {
        m->h = xSemaphoreCreateBinaryStatic(&m->mem);
        sem_put(m);
    } else {
        vTaskDelay(1);                   /* until memory comes back */
    }
#endif
    (void)w;
}
static void w_end(mg_waiter *w) {
#if MG_SEM
    if (w->sem) sem_put(w->sem);
#else
    (void)w;
#endif
}
static inline void w_give(mg_waiter *w) {
#if MG_SEM
    xSemaphoreGive(w->sem->h);
#else
    xTaskNotifyGive(w->task);
#endif
}
/* Whether a give came within `ticks`. */
static inline int w_take(mg_waiter *w, TickType_t ticks) {
#if MG_SEM
    return xSemaphoreTake(w->sem->h, ticks) == pdTRUE;
#else
    return ulTaskNotifyTake(pdFALSE, ticks) != 0;
#endif
}

static void join(mg_waiter *w) {
    w->next = NULL;
    w->woken = 0;
    if (s_tail) s_tail->next = w; else s_head = w;
    s_tail = w;
    if (w->cond) (*w->on)++;
}

static void leave(mg_waiter *prev, mg_waiter *w) {
    if (prev) prev->next = w->next; else s_head = w->next;
    if (s_tail == w) s_tail = prev;
    if (w->cond) (*w->on)--;
}

/* Wakes the oldest task waiting for `on`, or every one. `woken` is set
   after the give, and nothing here touches the waiter after it: a waiter
   that sees it set can go at once (sleep_on), and the give is already on
   its way, even on the other core. */
static void wake(volatile uint32_t *on, int all) {
    ENTER();
    for (mg_waiter *prev = NULL, *w = s_head, *next; w; w = next) {
        next = w->next;
        if (w->on != on) { prev = w; continue; }
        leave(prev, w);
        w_give(w);
        __atomic_store_n(&w->woken, 1, __ATOMIC_RELEASE);
        if (!all) break;
    }
    EXIT();
}

static int64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

/* Sleeps until a wake takes w off the list (1), or until `deadline` (ns on
   CLOCK_MONOTONIC; 0 for none), when it takes itself off (0). Each wake
   gives once, and each give is taken here, so none is left for later; a
   task notification meant for something else only goes round the loop
   again. */
static int sleep_on(mg_waiter *w, int64_t deadline) {
    for (;;) {
        TickType_t ticks = portMAX_DELAY;
        if (deadline) {
            int64_t left = deadline - now_ns();
            ticks = left <= 0 ? 0
                  : left >= 0x7FFFFFFFLL * NS_PER_TICK ? 0x7FFFFFFF
                  : (TickType_t)((left + NS_PER_TICK - 1) / NS_PER_TICK);
        }
        int got = ticks ? w_take(w, ticks) : 0;
        /* Woken: the wake is done with w, and has given. */
        if (got && __atomic_load_n(&w->woken, __ATOMIC_ACQUIRE)) return 1;
        ENTER();
        int woken = w->woken;
        if (!woken && !ticks) {
            mg_waiter *prev = NULL;
            for (mg_waiter *p = s_head; p != w; p = p->next) prev = p;
            leave(prev, w);
        }
        EXIT();
        if (woken) {
            if (!got) w_take(w, 0);               /* the wake's, which came late */
            return 1;
        }
        if (!ticks) return 0;
    }
}

/* Mutexes. */

static uint32_t swap(volatile uint32_t *p, uint32_t v) {
    for (;;) {
        uint32_t old = *p;
        if (cas(p, old, v)) return old;
    }
}

int mg_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a) {
    (void)a;
    *(volatile uint32_t *)m = 0;
    return 0;
}

int mg_mutex_destroy(pthread_mutex_t *m) {
    (void)m;
    return 0;
}

/* Watches a mutex held by a task, with none waiting for it, for up to
   SPIN_NS, and takes it if it's let go meanwhile: whether it did. The
   runtime holds its mutexes for a few steps, and on two cores the holder
   is likely running on the other one. A sleep costs more: the wake that
   ends it takes the waker about 4 µs on the S3, its give alone
   (pingpong_costs), and a wake that finds the mutex held again sends
   the task back to sleep. It stops when a task is already waiting for
   the mutex. */
static int spin(volatile uint32_t *s) {
#if SPIN_NS
    uint32_t t0 = esp_cpu_get_cycle_count();
    uint32_t n = SPIN_NS / 1000 * esp_rom_get_cpu_ticks_per_us();
    for (uint32_t v; (v = *s) <= 1;) {
        if (v == 0 && cas(s, 0, 1)) return 1;
        if (esp_cpu_get_cycle_count() - t0 >= n) break;
    }
#endif
    (void)s;
    return 0;
}

static __attribute__((noinline)) int lock_slow(volatile uint32_t *s) {
    if (cas(s, UNSET, 1)) return 0;               /* a static one's first use */
    if (spin(s)) return 0;
    mg_waiter w = { .on = s };
    for (;;) {
        ENTER();
        uint32_t was = swap(s, 2);
        if (was == 0 || was == UNSET) {
            EXIT();
            break;
        }
        if (!w_ready(&w)) {              /* 2 left in the word only means a wake may find nobody */
            EXIT();
            w_more(&w);
            continue;
        }
        join(&w);
        EXIT();
        sleep_on(&w, 0);
    }
    w_end(&w);
    return 0;
}

int mg_mutex_lock(pthread_mutex_t *m) {
    volatile uint32_t *s = (volatile uint32_t *)m;
    return cas(s, 0, 1) ? 0 : lock_slow(s);
}

int mg_mutex_unlock(pthread_mutex_t *m) {
    volatile uint32_t *s = (volatile uint32_t *)m;
    if (cas(s, 1, 0)) return 0;
    if (swap(s, 0) == 2) wake(s, 0);
    return 0;
}

/* Condition variables. */

int mg_cond_init(pthread_cond_t *c, const pthread_condattr_t *a) {
    (void)a;
    *(volatile uint32_t *)c = 0;
    return 0;
}

int mg_cond_destroy(pthread_cond_t *c) {
    (void)c;
    return 0;
}

static int cond_wait(pthread_cond_t *c, pthread_mutex_t *m, int64_t deadline) {
    if (!tasks_running()) return deadline ? ETIMEDOUT : 0;   /* nothing could signal */
    volatile uint32_t *n = (volatile uint32_t *)c;
    mg_waiter w = { .on = n, .cond = 1 };
    /* On the list before it lets go of the mutex, so no signal is lost. */
    ENTER();
    while (!w_ready(&w)) {
        EXIT();
        w_more(&w);
        ENTER();
    }
    if (*n == UNSET) *n = 0;
    join(&w);
    EXIT();
    mg_mutex_unlock(m);
    int woken = sleep_on(&w, deadline);
    w_end(&w);
    after_wait();
    mg_mutex_lock(m);
    return woken ? 0 : ETIMEDOUT;
}

int mg_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
    return cond_wait(c, m, 0);
}

int mg_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t) {
    int64_t d = (int64_t)t->tv_sec * 1000000000 + t->tv_nsec;
    return cond_wait(c, m, d > 0 ? d : 1);
}

/* A waiter counts itself before it lets go of the mutex, and whoever
   changed what it waits for held that mutex after, so a signal sent after
   the change sees the count. */
int mg_cond_signal(pthread_cond_t *c) {
    volatile uint32_t *n = (volatile uint32_t *)c;
    uint32_t k = *n;
    if (k && k != UNSET) wake(n, 0);
    return 0;
}

int mg_cond_broadcast(pthread_cond_t *c) {
    volatile uint32_t *n = (volatile uint32_t *)c;
    uint32_t k = *n;
    if (k && k != UNSET) wake(n, 1);
    return 0;
}

#ifndef ESP_PLATFORM
#define MG_SAME(name, as) __typeof__(as) name __attribute__((alias(#as)))
MG_SAME(pthread_mutex_init, mg_mutex_init);
MG_SAME(pthread_mutex_destroy, mg_mutex_destroy);
MG_SAME(pthread_mutex_lock, mg_mutex_lock);
MG_SAME(pthread_mutex_unlock, mg_mutex_unlock);
MG_SAME(pthread_cond_init, mg_cond_init);
MG_SAME(pthread_cond_destroy, mg_cond_destroy);
MG_SAME(pthread_cond_wait, mg_cond_wait);
MG_SAME(pthread_cond_timedwait, mg_cond_timedwait);
MG_SAME(pthread_cond_signal, mg_cond_signal);
MG_SAME(pthread_cond_broadcast, mg_cond_broadcast);
#endif
