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
