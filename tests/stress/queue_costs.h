// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of queue_costs.goose: what a queue message is made of, each
   timed n times. pthread_* are what the runtime used before mg_sync.c:
   ESP-IDF's on the ESP32s, the port's on the H7 (where, since mg_sync.c,
   they are its functions). With mg_sync.c in the build, its own functions
   are timed beside them; without it, as on main before it, they aren't. */
#include <pthread.h>
#include <stdlib.h>
#if __has_include("mg_sync.h")
#define MG_SYNC_IMPL               /* the declarations only: pthread_* stay the port's */
#include "mg_sync.h"
#define QM_HAVE 1
#else
#define QM_HAVE 0
#endif
static pthread_mutex_t qp_m = PTHREAD_MUTEX_INITIALIZER, qm_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t qp_c = PTHREAD_COND_INITIALIZER, qm_c = PTHREAD_COND_INITIALIZER;
static volatile uintptr_t qp_sink;
static void qp_malloc_free(int64_t n) {
    for (int64_t i = 0; i < n; i++) { void *p = malloc(32); qp_sink += (uintptr_t)p; free(p); }
}
static void qp_mutex(int64_t n) {
    for (int64_t i = 0; i < n; i++) { pthread_mutex_lock(&qp_m); pthread_mutex_unlock(&qp_m); }
}
static void qp_signal(int64_t n) {
    for (int64_t i = 0; i < n; i++) pthread_cond_signal(&qp_c);
}
static int32_t qm_have(void) { return QM_HAVE; }
#if QM_HAVE
static void qm_mutex(int64_t n) {
    for (int64_t i = 0; i < n; i++) { mg_mutex_lock(&qm_m); mg_mutex_unlock(&qm_m); }
}
static void qm_signal(int64_t n) {
    for (int64_t i = 0; i < n; i++) mg_cond_signal(&qm_c);
}
#else
static void qm_mutex(int64_t n) { (void)n; }
static void qm_signal(int64_t n) { (void)n; }
#endif
static void qp_loop(int64_t n) {
    for (int64_t i = 0; i < n; i++) qp_sink += (uintptr_t)i;
}
