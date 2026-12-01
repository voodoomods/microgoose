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
#include <time.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_cpu.h"
#include "soc/soc.h"
#include "xt_utils.h"

/* A waiter sleeps on a binary semaphore of its own, made in its frame for
   the wait: on ESP-IDF a task blocked on a semaphore wakes sooner, woken
   from the other core, than one blocked on its task notification
   (tests/stress/pingpong_costs.goose). */
#define MG_SEM 1

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define ENTER() portENTER_CRITICAL(&s_mux)
#define EXIT()  portEXIT_CRITICAL(&s_mux)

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
#define tasks_running() 1        /* app_main runs the program in a task */
#define after_wait()    ((void)0)

#else  /* the H7: one core */
#include "FreeRTOS.h"
#include "task.h"

#define MG_SEM 0                         /* the task notification is faster here */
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
    SemaphoreHandle_t sem;
    StaticSemaphore_t sem_mem;
#else
    TaskHandle_t task;
#endif
} mg_waiter;

/* The tasks waiting, oldest first. Under ENTER, as is the writing of a
   waiter's `woken`. */
static mg_waiter *s_head, *s_tail;

/* What a waiter sleeps on, for one wait: w_begin before it joins the list,
   w_end once it's off it and done. */
static void w_begin(mg_waiter *w) {
#if MG_SEM
    w->sem = xSemaphoreCreateBinaryStatic(&w->sem_mem);
#else
    w->task = xTaskGetCurrentTaskHandle();
#endif
}
static void w_end(mg_waiter *w) {
#if MG_SEM
    vSemaphoreDelete(w->sem);
#else
    (void)w;
#endif
}
static inline void w_give(mg_waiter *w) {
#if MG_SEM
    xSemaphoreGive(w->sem);
#else
    xTaskNotifyGive(w->task);
#endif
}
/* Whether a give came within `ticks`. */
static inline int w_take(mg_waiter *w, TickType_t ticks) {
#if MG_SEM
    return xSemaphoreTake(w->sem, ticks) == pdTRUE;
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

static __attribute__((noinline)) int lock_slow(volatile uint32_t *s) {
    if (cas(s, UNSET, 1)) return 0;               /* a static one's first use */
    mg_waiter w = { .on = s };
    w_begin(&w);
    for (;;) {
        ENTER();
        uint32_t was = swap(s, 2);
        if (was == 0 || was == UNSET) {
            EXIT();
            break;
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
    w_begin(&w);
    /* On the list before it lets go of the mutex, so no signal is lost. */
    ENTER();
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
