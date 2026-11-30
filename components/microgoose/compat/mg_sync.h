// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the runtime's mutexes and condition variables (mg_sync.c).

   The runtime includes this right after its <pthread.h> (core.py adds the
   line), so from there on its pthread mutex and condition variable calls
   come to these functions. Nothing else's calls do. The types stay
   pthread's: one 32-bit word each. */
#pragma once
#include <pthread.h>
#include <time.h>

int mg_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a);
int mg_mutex_destroy(pthread_mutex_t *m);
int mg_mutex_lock(pthread_mutex_t *m);
int mg_mutex_unlock(pthread_mutex_t *m);
int mg_cond_init(pthread_cond_t *c, const pthread_condattr_t *a);
int mg_cond_destroy(pthread_cond_t *c);
int mg_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int mg_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t);
int mg_cond_signal(pthread_cond_t *c);
int mg_cond_broadcast(pthread_cond_t *c);

#ifndef MG_SYNC_IMPL
#define pthread_mutex_init     mg_mutex_init
#define pthread_mutex_destroy  mg_mutex_destroy
#define pthread_mutex_lock     mg_mutex_lock
#define pthread_mutex_unlock   mg_mutex_unlock
#define pthread_cond_init      mg_cond_init
#define pthread_cond_destroy   mg_cond_destroy
#define pthread_cond_wait      mg_cond_wait
#define pthread_cond_timedwait mg_cond_timedwait
#define pthread_cond_signal    mg_cond_signal
#define pthread_cond_broadcast mg_cond_broadcast
#endif
