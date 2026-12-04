// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose bare-metal additions to mg_prefix.h (force-included after it).

   Unlike the H7's, no setjmp of our own: this toolchain's newlib (GCC 14.2)
   saves d8-d15 in setjmp and restores them in longjmp, and its jmp_buf has
   room for them (checked by disassembling libc.a's setjmp.o). */
#pragma once
#define MG_BAREMETAL 1
#include <time.h>
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC ((clockid_t)4)
#endif
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME ((clockid_t)1)
#endif
int clock_gettime(clockid_t id, struct timespec *ts);
int nanosleep(const struct timespec *req, struct timespec *rem);
