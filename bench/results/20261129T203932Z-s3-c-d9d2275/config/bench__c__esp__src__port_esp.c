// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The ESP32s' part of the native C benchmarks: the clock, heap and console
   MicroGoose's ESP-IDF port uses, a GPTimer whose interrupt stamps ticks,
   and the suite in a task pinned to core 1 at priority 5 with a 24 KB
   stack, as MicroGoose runs a Goose program (mg_main.c). */
#include <stdio.h>
#include <unistd.h>

#include "bench_port.h"
#include "driver/gptimer.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

int64_t bp_now_us(void) { return esp_timer_get_time(); }
int32_t bp_free_heap(void) { return (int32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT); }
int bp_core_id(void) { return esp_cpu_get_core_id(); }
int bp_cpu_mhz(void) { return CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ; }
int bp_hardware_threads(void) { return portNUM_PROCESSORS; }
unsigned bp_worker_prio(void) { return 5; }   /* CONFIG_PTHREAD_TASK_PRIO_DEFAULT */
uint32_t bp_stack_depth(uint32_t bytes) { return bytes; }

void bp_write(const char *s, int n) {
    fwrite(s, 1, (size_t)n, stdout);
    fflush(stdout);
}

static gptimer_handle_t s_timer;
static QueueHandle_t s_ticks;

static bool on_alarm(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *arg) {
    (void)t; (void)e; (void)arg;
    int64_t now = esp_timer_get_time();
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(s_ticks, &now, &woke);
    return woke == pdTRUE;
}

int bp_timer_start(uint32_t period_us) {
    if (!s_ticks) s_ticks = xQueueCreate(64, sizeof(int64_t));
    xQueueReset(s_ticks);
    gptimer_config_t c = { .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP,
                           .resolution_hz = 1000000 };
    if (gptimer_new_timer(&c, &s_timer) != ESP_OK) return 0;
    gptimer_event_callbacks_t cb = { .on_alarm = on_alarm };
    gptimer_register_event_callbacks(s_timer, &cb, NULL);
    gptimer_alarm_config_t a = { .alarm_count = period_us, .reload_count = 0,
                                 .flags.auto_reload_on_alarm = true };
    gptimer_set_alarm_action(s_timer, &a);
    gptimer_enable(s_timer);
    gptimer_start(s_timer);
    return 1;
}

int bp_timer_wait(int64_t *stamp_us, uint32_t timeout_ms) {
    return xQueueReceive(s_ticks, stamp_us, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void bp_timer_stop(void) {
    gptimer_stop(s_timer);
    gptimer_disable(s_timer);
    gptimer_del_timer(s_timer);
    s_timer = NULL;
}

static void suite_task(void *arg) {
    (void)arg;
    bench_main();
    for (;;) vTaskDelay(portMAX_DELAY);
}

void app_main(void) {
    xTaskCreatePinnedToCore(suite_task, "bench", 24576, NULL, 5, NULL, 1);
}
