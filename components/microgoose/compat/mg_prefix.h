// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: force-included (-include) before the Goose runtime and every
   generated program, papering over the gaps between glibc-flavoured POSIX
   (which the runtime's non-Windows path is written against) and ESP-IDF's
   newlib. Nothing here changes Goose semantics. */
#pragma once
#include <setjmp.h>
#include <math.h>
#include <signal.h>

#define MICROGOOSE 1

/* BSD spellings of the signal-mask-free jumps. */
#ifndef _longjmp
#define _longjmp longjmp
#define _setjmp setjmp
#endif

/* newlib's math.h makes these macros; the runtime declares them as functions. */
#undef log2
#undef log2f

/* The runtime installs a SIGSEGV handler to turn guard-gap hits into a
   "data stack overflow" message. There are no signals on FreeRTOS: a hit is
   an exception that goes to the ESP-IDF panic handler instead. These
   stand-ins keep the handler compiling, and mg_compat.c keeps it so the
   panic hook can call it with the faulting address. */
typedef struct mg_siginfo { int si_signo; void *si_addr; } mg_siginfo_t;
#define siginfo_t mg_siginfo_t
struct mg_sigaction {
    void (*sa_handler)(int);
    void (*sa_sigaction)(int, mg_siginfo_t *, void *);
    sigset_t sa_mask;
    int sa_flags;
};
#define sigaction mg_sigaction
int mg_sigaction(int sig, const struct mg_sigaction *act, struct mg_sigaction *old);
#ifndef SA_SIGINFO
#define SA_SIGINFO 0x4
#endif
#ifndef SA_ONSTACK
#define SA_ONSTACK 0x8000000
#endif
#ifndef SIGBUS
#define SIGBUS 10
#endif

/* A worker thread's native stack is the port's: 16 KB, from
   CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT on the ESP32s and WORKER_STACK in
   mg_h7.c. The runtime asks for 8 MB (GS_THREAD_STACK), which a desktop
   only reserves and a board would have to allocate; 0 keeps the size
   pthread_attr_init gives. */
#define GS_THREAD_STACK 0

/* Goose's file functions work on MicroGoose's RAM filesystem (mg_fs.c). */
#include "mg_fs.h"

/* A worker's copy of the globals its program uses, zeroed, as calloc(1, n)
   gives it: the generated thread entry asks for the bytes from its first
   used global to its last at every spawn, and for nothing when it uses
   none (own_globals in core.py). The port chooses where the block comes
   from: mg_compat.c on the ESP32s, mg_h7.c on the H7. */
#include <stddef.h>
void *mg_globals_alloc(size_t n);
