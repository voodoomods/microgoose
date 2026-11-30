// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of wall_clock.goose: sets the wall clock, as ntp_sync does. */
#include <stdint.h>
#include <sys/time.h>

/* Sets the wall clock to 2026-01-01 00:00:00 UTC: 1 if it was set, 0 on a
   port that has no wall clock to set. */
static int32_t wall_clock_set(void) {
#ifdef ESP_PLATFORM
    struct timeval tv = { .tv_sec = 1767225600, .tv_usec = 0 };
    return settimeofday(&tv, NULL) == 0;
#else
    return 0;
#endif
}
