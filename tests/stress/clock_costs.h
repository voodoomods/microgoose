// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of clock_costs.goose: the port's clock called from C, and on
   the STM32H7 the parts of a read, each with a count of cycles of its own
   on the same DWT counter the port reads.

   Every board:
     1 c_mg_micros      the port's mg_micros(), which Goose's micros() is
     2 c_clock_gettime  the port's clock_gettime(CLOCK_MONOTONIC)
   The H7 only (ports/stm32h7/src/mg_h7.c and bench/c/h7/src/port_h7.c):
     3 c_cycles64       a copy of cycles64(): interrupts masked, the 32-bit
                          counter read, its wraps counted
     4 c_div_us         3 and `/ per_us`: bench/c's bp_now_us()
     5 c_to_ns          3 and `* 1000 / per_us`: clock_gettime()'s first line
     6 c_timespec       5 and `/ 1000000000`, `% 1000000000`: clock_gettime()
     7 c_micros         6 and `sec * 1000000 + nsec / 1000`: mg_micros()
     8 c_track          seconds, microseconds and the cycles past them, moved
                          forward at each read with one 32-bit division,
                          interrupts masked
     9 c_base           a base of seconds and microseconds and the counter's
                          value there, read without masking: a read adds
                          the cycles since, with one 32-bit division, and
                          reads again if the base moved meanwhile. Here a
                          read moves the base, masked, once it is 4 ms old;
                          in a port the 1 ms tick would
   per_us is the cycles in a microsecond (400), read from SystemCoreClock
   as the port reads it. Each read's value goes to a volatile, so no
   variant's arithmetic can be left out of the loop. */
#include <stdint.h>
#include <time.h>

int64_t mg_micros(void);

#if defined(ESP_PLATFORM)
#include "esp_cpu.h"
#define CC_BOARD 1
#define CC_VARIANTS 2
static inline uint32_t cc_cycles(void) { return esp_cpu_get_cycle_count(); }
#else
#include "stm32h7xx.h"
#define CC_BOARD 2
#define CC_VARIANTS 9
static inline uint32_t cc_cycles(void) { return DWT->CYCCNT; }
#endif

static volatile int64_t cc_sink;
static int32_t cc_board(void) { return CC_BOARD; }
static int64_t cc_variants(void) { return CC_VARIANTS; }

/* Cycles since the last call, on the calling core's 32-bit counter. */
static uint32_t cc_lap_last;
static int64_t cc_lap(void) {
    uint32_t c = cc_cycles(), d = c - cc_lap_last;
    cc_lap_last = c;
    return d;
}

/* clock_gettime() in microseconds, or -1 if tv_nsec isn't within a second. */
static int64_t cc_ts_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    if (ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) return -1;
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

#if CC_BOARD == 2
static uint32_t cc_last, cc_hi;
static uint64_t cc_cycles64(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t c = DWT->CYCCNT;
    if (c < cc_last) cc_hi++;
    cc_last = c;
    uint64_t v = ((uint64_t)cc_hi << 32) | c;
    __set_PRIMASK(primask);
    return v;
}

/* Microseconds by the probe's own count, for the checks. It starts when
   the probe first reads it, so it runs a constant behind the port's. */
static int64_t cc_ref_us(void) { return (int64_t)(cc_cycles64() / (SystemCoreClock / 1000000u)); }

static uint32_t ct_last, ct_cyc, ct_usec, ct_sec;
static int64_t ct_micros(uint32_t per_us) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t c = DWT->CYCCNT;
    uint32_t d = c - ct_last + ct_cyc;
    ct_last = c;
    if (d >= per_us) {
        uint32_t q = d / per_us;
        d -= q * per_us;
        ct_usec += q;
        while (ct_usec >= 1000000u) { ct_usec -= 1000000u; ct_sec++; }
    }
    ct_cyc = d;
    uint32_t sec = ct_sec, usec = ct_usec;
    __set_PRIMASK(primask);
    return (int64_t)((uint64_t)sec * 1000000u + usec);
}

#define CB_OLD_US 4000u
static volatile uint32_t cb_gen, cb_cyc, cb_sec, cb_usec;
static void cb_advance(uint32_t per_us) {            /* interrupts masked */
    uint32_t q = (DWT->CYCCNT - cb_cyc) / per_us, usec = cb_usec + q, sec = cb_sec;
    while (usec >= 1000000u) { usec -= 1000000u; sec++; }
    cb_cyc += q * per_us;
    cb_usec = usec;
    cb_sec = sec;
    cb_gen++;
}
static int64_t cb_micros(uint32_t per_us) {
    for (;;) {
        uint32_t gen = cb_gen, sec = cb_sec, usec = cb_usec;
        uint32_t d = DWT->CYCCNT - cb_cyc;
        if (gen != cb_gen) continue;
        if (d >= CB_OLD_US * per_us) {
            uint32_t primask = __get_PRIMASK();
            __disable_irq();
            cb_advance(per_us);
            __set_PRIMASK(primask);
            continue;
        }
        return (int64_t)((uint64_t)sec * 1000000u + usec + d / per_us);
    }
}
#else
static int64_t cc_ref_us(void) { return -1; }
#endif

/* Cycles for n reads of variant v. */
static int64_t cc_run(int64_t v, int64_t n) {
    struct timespec ts;
#if CC_BOARD == 2
    uint32_t per_us = SystemCoreClock / 1000000u;
    uint64_t ns;
#endif
    cc_lap();
    switch (v) {
    case 1:
        for (int64_t i = 0; i < n; i++) cc_sink = mg_micros();
        break;
    case 2:
        for (int64_t i = 0; i < n; i++) {
            clock_gettime(CLOCK_MONOTONIC, &ts);
            cc_sink = ts.tv_sec ^ ts.tv_nsec;
        }
        break;
#if CC_BOARD == 2
    case 3:
        for (int64_t i = 0; i < n; i++) cc_sink = (int64_t)cc_cycles64();
        break;
    case 4:
        for (int64_t i = 0; i < n; i++) cc_sink = (int64_t)(cc_cycles64() / per_us);
        break;
    case 5:
        for (int64_t i = 0; i < n; i++) cc_sink = (int64_t)(cc_cycles64() * 1000u / per_us);
        break;
    case 6:
        for (int64_t i = 0; i < n; i++) {
            ns = cc_cycles64() * 1000u / per_us;
            ts.tv_sec = (time_t)(ns / 1000000000u);
            ts.tv_nsec = (long)(ns % 1000000000u);
            cc_sink = ts.tv_sec ^ ts.tv_nsec;
        }
        break;
    case 7:
        for (int64_t i = 0; i < n; i++) {
            ns = cc_cycles64() * 1000u / per_us;
            ts.tv_sec = (time_t)(ns / 1000000000u);
            ts.tv_nsec = (long)(ns % 1000000000u);
            cc_sink = (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
        }
        break;
    case 8:
        for (int64_t i = 0; i < n; i++) cc_sink = ct_micros(per_us);
        break;
    case 9:
        for (int64_t i = 0; i < n; i++) cc_sink = cb_micros(per_us);
        break;
#endif
    }
    return cc_lap();
}
