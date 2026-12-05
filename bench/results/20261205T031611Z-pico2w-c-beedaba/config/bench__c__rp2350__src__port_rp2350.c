// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The Raspberry Pi Pico 2 W's part of the native C benchmarks, set up the
   way MicroGoose's port (ports/rp2350/src/mg_rp2350.c and mg_hal.c) sets
   up the chip: the SDK's 150 MHz clock and USB console, newlib's malloc
   under FreeRTOS's heap_3, the suite as a task at priority 1 with a 16 KB
   stack on the one core FreeRTOS runs on, a repeating alarm from the SDK's
   alarm pool for the timer, and GPIO4's PWM wave and edge interrupt for
   the pin. The watchdog it feeds from the tick, as MicroGoose does. */
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "bench_port.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pwm.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include "queue.h"
#include "task.h"

/* Up to this long after boot for the PC to open the USB console, as
   mg_rp2350.c waits, so the suite's first lines aren't lost. */
#define CONSOLE_WAIT_MS 10000

/* ---- console: the SDK's stdio over USB, \n sent as \r\n as MicroGoose's is ---- */
void bp_write(const char *s, int n) { stdio_put_string(s, n, false, true); }

/* ---- time, heap, cores: mg_hal.c's mg_micros, mg_free_heap, mg_core_id ---- */
int64_t bp_now_us(void) { return (int64_t)time_us_64(); }
int32_t bp_free_heap(void) {
    extern char __StackLimit, __bss_end__;
    struct mallinfo mi = mallinfo();
    return (int32_t)((&__StackLimit - &__bss_end__) - (ptrdiff_t)mi.uordblks);
}
int bp_core_id(void) { return (int)get_core_num(); }
int bp_cpu_mhz(void) { return (int)(clock_get_hz(clk_sys) / 1000000u); }
int bp_hardware_threads(void) { return 1; }     /* FreeRTOS runs on one core, as MicroGoose's does */
unsigned bp_worker_prio(void) { return 1; }     /* mg_rp2350.c's GOOSE_PRIO */
uint32_t bp_stack_depth(uint32_t bytes) { return bytes / sizeof(StackType_t); }

/* newlib's malloc, one caller at a time (heap_3 takes FreeRTOS's memory
   from it too), as mg_rp2350.c locks it. */
static int tasks_on(void) {
    return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED && __get_current_exception() == 0;
}
void __malloc_lock(struct _reent *r) { (void)r; if (tasks_on()) vTaskSuspendAll(); }
void __malloc_unlock(struct _reent *r) { (void)r; if (tasks_on()) (void)xTaskResumeAll(); }

/* ---- the timer: a repeating alarm every period_us from the last start,
   in the SDK's default alarm pool, as mg_timer_every sets one ---- */
static QueueHandle_t s_ticks;
static repeating_timer_t s_rt;
static bool timer_tick(repeating_timer_t *rt) {
    (void)rt;
    int64_t now = bp_now_us();
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(s_ticks, &now, &woke);
    portYIELD_FROM_ISR(woke);
    return true;
}
int bp_timer_start(uint32_t period_us) {
    if (!s_ticks) s_ticks = xQueueCreate(64, sizeof(int64_t));
    xQueueReset(s_ticks);
    return add_repeating_timer_us(-(int64_t)period_us, timer_tick, NULL, &s_rt);
}
int bp_timer_wait(int64_t *stamp_us, uint32_t timeout_ms) {
    return xQueueReceive(s_ticks, stamp_us, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
void bp_timer_stop(void) { cancel_repeating_timer(&s_rt); }

/* ---- the pin: GPIO4, the pin the Goose suite uses here. Its PWM slice
   (2, channel A) puts the wave out, programmed as mg_hal.c's slice_program
   does, and the bank's interrupt takes its rising edges: the pin's input
   stays on while PWM drives it. ---- */
#define PIN 4
static QueueHandle_t s_edges;
static void gpio_isr(void) {
    if (!(gpio_get_irq_event_mask(PIN) & GPIO_IRQ_EDGE_RISE)) return;
    gpio_acknowledge_irq(PIN, GPIO_IRQ_EDGE_RISE);
    int64_t now = bp_now_us();
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(s_edges, &now, &woke);
    portYIELD_FROM_ISR(woke);
}
int bp_pin_wave(uint32_t hz) {
    uint s = pwm_gpio_to_slice_num(PIN), c = pwm_gpio_to_channel(PIN);
    if (!hz) { pwm_set_enabled(s, false); return 1; }
    uint64_t total16 = ((uint64_t)clock_get_hz(clk_sys) * 16 + hz / 2) / hz;   /* ticks a period, x16 */
    uint64_t div16 = (total16 + 65534) / 65535;
    if (div16 < 16) div16 = 16;
    uint64_t top1 = (total16 + div16 / 2) / div16;
    pwm_config cfg = pwm_get_default_config();
    pwm_config_set_clkdiv_int_frac4(&cfg, (uint32_t)(div16 >> 4), (uint8_t)(div16 & 15));
    pwm_config_set_wrap(&cfg, (uint16_t)(top1 - 1));
    pwm_init(s, &cfg, true);
    pwm_set_chan_level(s, c, (uint16_t)((top1 + 1) / 2));   /* half the period, as pwm_duty(0.5) */
    gpio_set_function(PIN, GPIO_FUNC_PWM);
    return 1;
}
void bp_pin_watch(int on) {
    static int installed;
    if (!s_edges) s_edges = xQueueCreate(64, sizeof(int64_t));
    if (!installed) {
        gpio_add_raw_irq_handler(PIN, gpio_isr);
        irq_set_enabled(IO_IRQ_BANK0, true);
        installed = 1;
    }
    gpio_set_irq_enabled(PIN, GPIO_IRQ_EDGE_RISE, false);
    xQueueReset(s_edges);
    if (!on) return;
    gpio_acknowledge_irq(PIN, GPIO_IRQ_EDGE_RISE);   /* edges from before */
    gpio_set_irq_enabled(PIN, GPIO_IRQ_EDGE_RISE, true);
}
int bp_pin_wait(int64_t *stamp_us, uint32_t timeout_ms) {
    return xQueueReceive(s_edges, stamp_us, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

/* ---- the kernel's hooks ---- */
static void die(const char *why) {
    bp_write("\n", 1);
    bp_write(why, (int)__builtin_strlen(why));
    bp_write("\n[bench] ended by a fault\n", 26);
    for (;;) vTaskDelay(portMAX_DELAY);
}
/* Fed until a restart is asked for over USB (picotool reboot), as
   mg_rp2350.c does: watchdog_reboot changes scratch[4]. */
static uint32_t s_wd_mine;
void vApplicationTickHook(void) { if (watchdog_hw->scratch[4] == s_wd_mine) watchdog_update(); }
void vApplicationIdleHook(void) {}
void vApplicationStackOverflowHook(TaskHandle_t t, char *name) { (void)t; (void)name; die("stack overflow"); }
void mg_rtos_assert(const char *file, int line) { (void)file; (void)line; die("FreeRTOS assert"); }

/* ---- boot: mg_rp2350.c's main() and goose_task ---- */
static void suite_task(void *arg) {
    (void)arg;
    while (!stdio_usb_connected() && time_us_64() < CONSOLE_WAIT_MS * 1000ull) vTaskDelay(pdMS_TO_TICKS(10));
    vTaskDelay(pdMS_TO_TICKS(50));  /* the PC's terminal settles after it opens */
    bench_main();
    for (;;) vTaskDelay(portMAX_DELAY);
}

int main(void) {
    stdio_init_all();
    xTaskCreate(suite_task, "bench", 16 * 1024 / sizeof(StackType_t), NULL, 1, NULL);
    watchdog_enable(2000, true);    /* fed by the tick, as MicroGoose's is */
    s_wd_mine = watchdog_hw->scratch[4];
    vTaskStartScheduler();
    return 0;
}
