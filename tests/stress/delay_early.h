// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of delay_early.goose: how much of a wait the cores spent idle.

   On the ESP32s, ESP-IDF calls a hook each time a core's idle task goes
   round its loop. While the probe counts, the hook here adds the CPU
   cycles since its last call on that core to the core's count, unless
   they come to 3 us or more: then something else ran in between. It
   also keeps the idle task going round (it returns false, so the core
   isn't halted until the next interrupt). A core's count over a wait,
   against its count over a plain vTaskDelay() of a known length, is the
   time that core had nothing to run: time a blocked delay_ms() leaves to
   other tasks, and time a delay_ms() that spins doesn't.

   The count is of cycles, not of the loop's passes, because the loop's
   speed changes: on the S3 one core's idle task went round about 1.4
   times as fast while the other core was busy.

   On the STM32H7 there is no count (de_cores() is 0). */
#include <stdint.h>

#if defined(ESP_PLATFORM)
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_freertos_hooks.h"

#include "esp_cpu.h"
#include "esp_rom_sys.h"

#define DE_CORES portNUM_PROCESSORS
static volatile uint32_t de_n[2];        /* cycles idle */
static uint32_t de_last[2], de_at[2], de_gap;
static volatile int de_on;
static int de_hooked;

static inline bool de_idle(int core) {
    uint32_t now = esp_cpu_get_cycle_count(), d = now - de_last[core];
    de_last[core] = now;
    if (!de_on) return true;
    if (d < de_gap) de_n[core] += d;
    return false;
}
static bool de_idle0(void) { return de_idle(0); }
static bool de_idle1(void) { return de_idle(1); }

/* The cores counted: 2, 1, or 0 if a hook couldn't be registered. */
static int32_t de_cores(void) {
    if (!de_hooked) {
        de_hooked = 1;
        de_gap = 3 * esp_rom_get_cpu_ticks_per_us();
        if (esp_register_freertos_idle_hook_for_cpu(de_idle0, 0) != ESP_OK) de_hooked = -1;
        if (DE_CORES > 1 && esp_register_freertos_idle_hook_for_cpu(de_idle1, 1) != ESP_OK) de_hooked = -1;
    }
    return de_hooked < 0 ? 0 : (int32_t)(DE_CORES > 2 ? 2 : DE_CORES);
}
static void de_count(int32_t on) { de_on = on; }

/* de_since(core): that core's idle cycles since the last de_mark(). */
static void de_mark(void) { de_at[0] = de_n[0]; de_at[1] = de_n[1]; }
static int64_t de_since(int32_t core) { return (uint32_t)(de_n[core & 1] - de_at[core & 1]); }

/* A wait the port's delay_ms() has no part in: FreeRTOS's own, in ticks. */
static void de_block_ms(int32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
#else
void mg_delay_ms(int32_t ms);
static int32_t de_cores(void) { return 0; }
static void de_count(int32_t on) { (void)on; }
static void de_mark(void) {}
static int64_t de_since(int32_t core) { (void)core; return 0; }
static void de_block_ms(int32_t ms) { mg_delay_ms(ms); }
#endif
