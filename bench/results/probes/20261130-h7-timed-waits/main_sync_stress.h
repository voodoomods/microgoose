// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of sync_stress.goose: the runtime's own mutex and condition
   variable (mg_sync.c), called directly from several Goose threads. */
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>   /* main: the port's own pthread functions */
#define mg_mutex_lock pthread_mutex_lock
#define mg_mutex_unlock pthread_mutex_unlock
#define mg_cond_wait pthread_cond_wait
#define mg_cond_timedwait pthread_cond_timedwait
#define mg_cond_signal pthread_cond_signal
#define mg_cond_broadcast pthread_cond_broadcast

static pthread_mutex_t ss_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ss_cond = PTHREAD_COND_INITIALIZER;
static volatile int64_t ss_count;
static volatile int64_t ss_turn;

static int64_t ss_now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void sync_reset(void) {
    mg_mutex_lock(&ss_mutex);
    ss_count = 0;
    ss_turn = 0;
    mg_mutex_unlock(&ss_mutex);
}

static int64_t sync_count(void) { return ss_count; }

void mg_yield(void);   /* the port's: lets another task of the same priority run */

/* n times: takes the mutex and adds 1 to the count in two steps, `hold`
   loop turns apart, which a second holder would break. Every 8th time it
   also yields while it holds the mutex, so that on one core too the other
   tasks find it held and have to wait. Returns how many of its unlocks
   found a task had waited (the word at 2: the unlock wakes one), so the
   report shows the waiting path ran. */
static int64_t sync_hammer(int64_t n, int64_t hold) {
    int64_t waited = 0;
    for (int64_t i = 0; i < n; i++) {
        mg_mutex_lock(&ss_mutex);
        int64_t v = ss_count;
        for (volatile int64_t k = 0; k < hold; k++) {}
        if (i % 8 == 0) mg_yield();
        ss_count = v + 1;
        if (*(volatile uint32_t *)&ss_mutex == 2) waited++;
        mg_mutex_unlock(&ss_mutex);
    }
    return waited;
}

/* `players` threads take turns, `rounds` each, in order: each waits on the
   condition variable until it's its turn. Two players wake each other with
   a signal, sent after the unlock as the runtime's qput does; more wake
   everyone with a broadcast. Returns the waits that woke to find it still
   not this player's turn. */
static int64_t sync_turns(int64_t me, int64_t players, int64_t rounds) {
    int64_t extra = 0;
    for (int64_t i = 0; i < rounds; i++) {
        mg_mutex_lock(&ss_mutex);
        int waited = 0;
        while (ss_turn != me) {
            if (waited++) extra++;
            mg_cond_wait(&ss_cond, &ss_mutex);
        }
        ss_count++;
        ss_turn = (me + 1) % players;
        mg_mutex_unlock(&ss_mutex);
        if (players == 2) mg_cond_signal(&ss_cond);
        else mg_cond_broadcast(&ss_cond);
    }
    return extra;
}

/* Waits up to `ms` on a condition variable nobody signals: the µs it took,
   or -1 if the wait didn't end in a timeout. */
static int64_t sync_timed(int64_t ms) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int64_t start = (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
    int64_t ns = (int64_t)t.tv_nsec + ms * 1000000;
    t.tv_sec += (time_t)(ns / 1000000000);
    t.tv_nsec = (long)(ns % 1000000000);
    mg_mutex_lock(&m);
    int rc = mg_cond_timedwait(&c, &m, &t);
    mg_mutex_unlock(&m);
    int64_t took = ss_now_us() - start;
    return rc == ETIMEDOUT ? took : -1;
}
