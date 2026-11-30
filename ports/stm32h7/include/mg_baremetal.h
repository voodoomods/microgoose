// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose bare-metal additions to mg_prefix.h (force-included after it). */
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

#if defined(__ARM_FP) && !defined(__SOFTFP__)
/* The toolchain's newlib (GCC 7.2.1) saves r4-r11, sp and lr in setjmp, but
   not d8-d15, which hard-float code also keeps values in across calls, and
   its jmp_buf has no room for them. An abort in a contained worker returns
   through these (mg_h7.c), which save both. */
#include <stdint.h>
typedef struct { uint32_t core[10]; uint64_t fp[8]; } mg_jmp_buf[1];
__attribute__((returns_twice)) int mg_setjmp(mg_jmp_buf env);
__attribute__((noreturn)) void mg_longjmp(mg_jmp_buf env, int val);
#define jmp_buf mg_jmp_buf
#define setjmp  mg_setjmp
#define longjmp mg_longjmp
#endif
