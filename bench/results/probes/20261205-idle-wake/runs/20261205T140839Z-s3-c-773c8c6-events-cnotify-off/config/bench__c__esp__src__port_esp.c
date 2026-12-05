// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The ESP32s' part of the native C benchmarks: the clock, heap and console
   MicroGoose's ESP-IDF port uses, a GPTimer whose interrupt stamps ticks,
   an LEDC wave on a pin whose own interrupt stamps its edges, and the suite
   in a task pinned to core 1 at priority 5 with a 24 KB stack, as MicroGoose
   runs a Goose program (mg_main.c). */
#include <stdio.h>
#include <unistd.h>

#include "bench_port.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "driver/ledc.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

// #define MG_WAKE_PROBE 1              /* experiment: wake_probe.h */
#ifdef MG_WAKE_PROBE
#include "wake_probe.h"
#endif

#ifdef MG_WAKE_PROBE
int64_t bp_now_us(void) { return wp_clock(); }
#else
int64_t bp_now_us(void) { return esp_timer_get_time(); }
#endif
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

/* The pin: GPIO4, as the Goose suite. LEDC puts the wave out, as
   MicroGoose's pwm_start() does (low-speed mode, the widest duty the
   frequency allows), and the pin's input stays on so its own rising edges
   interrupt. The GPIO ISR service takes the interrupt on the core of the
   task that installs it: the suite's. */
#define PIN GPIO_NUM_4
static QueueHandle_t s_edges;
static int s_isr_service;

#ifndef BP_PIN_NOTIFY
#define BP_PIN_NOTIFY 1     /* experiment: 1 = notification and ring, not a queue */
#endif
#if BP_PIN_NOTIFY
/* The fastest C we know for the same path: the handler puts the stamp in a
   ring only it writes and notifies the waiting task, which runs on the
   handler's core and is the only one to advance the ring's tail. */
#define RING 64
static int64_t s_ring[RING];
static volatile uint32_t s_ring_head, s_ring_tail;
static TaskHandle_t s_waiter;
#endif

static IRAM_ATTR void on_edge(void *arg) {
    (void)arg;
#ifdef MG_WAKE_PROBE
    uint32_t wp_in = WP_CYC();
#endif
    int64_t now = esp_timer_get_time();
#ifdef MG_WAKE_PROBE
    uint32_t wp_st = WP_CYC();
#endif
    BaseType_t woke = pdFALSE;
#if BP_PIN_NOTIFY
    uint32_t h = s_ring_head;
    if (h - s_ring_tail < RING) { s_ring[h % RING] = now; s_ring_head = h + 1; }
    vTaskNotifyGiveFromISR(s_waiter, &woke);
#else
    xQueueSendFromISR(s_edges, &now, &woke);
#endif
#ifdef MG_WAKE_PROBE
    wp_isr(wp_in, wp_st);
#endif
    if (woke) portYIELD_FROM_ISR();
}

int bp_pin_wave(uint32_t hz) {
    if (!hz) return ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0) == ESP_OK;
    int bits = 0;
    while (bits < SOC_LEDC_TIMER_BIT_WIDTH && (1ull << (bits + 1)) <= 80000000ull / hz) bits++;
    ledc_timer_config_t tc = { .speed_mode = LEDC_LOW_SPEED_MODE,
                               .duty_resolution = (ledc_timer_bit_t)bits,
                               .timer_num = LEDC_TIMER_0, .freq_hz = hz, .clk_cfg = LEDC_AUTO_CLK };
    ledc_channel_config_t cc = { .gpio_num = PIN, .speed_mode = LEDC_LOW_SPEED_MODE,
                                 .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0,
                                 .duty = 1u << (bits - 1), .hpoint = 0 };
    if (ledc_timer_config(&tc) != ESP_OK || ledc_channel_config(&cc) != ESP_OK) return 0;
    gpio_input_enable(PIN);
    return 1;
}

void bp_pin_watch(int on) {
    if (!s_edges) s_edges = xQueueCreate(64, sizeof(int64_t));
    if (!s_isr_service) s_isr_service = gpio_install_isr_service(ESP_INTR_FLAG_IRAM) == ESP_OK;
    gpio_isr_handler_remove(PIN);
    gpio_intr_disable(PIN);
    xQueueReset(s_edges);
#if BP_PIN_NOTIFY
    s_ring_head = s_ring_tail = 0;
    s_waiter = xTaskGetCurrentTaskHandle();
    ulTaskNotifyTake(pdTRUE, 0);
#endif
#ifdef MG_WAKE_PROBE
    if (on) wp_reset();
    else wp_dump("c", 10);
#endif
    if (!on) return;
    gpio_set_intr_type(PIN, GPIO_INTR_POSEDGE);
    gpio_isr_handler_add(PIN, on_edge, NULL);
    gpio_intr_enable(PIN);
}

int bp_pin_wait(int64_t *stamp_us, uint32_t timeout_ms) {
#if BP_PIN_NOTIFY
    int waited = s_ring_tail == s_ring_head;
    while (s_ring_tail == s_ring_head)          /* a notification can be left from an edge taken earlier */
        if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeout_ms))) break;
#ifdef MG_WAKE_PROBE
    wp_woke();
#endif
    if (s_ring_tail == s_ring_head) return 0;
    *stamp_us = s_ring[s_ring_tail % RING];
    s_ring_tail++;
#ifdef MG_WAKE_PROBE
    wp_ret(waited);
#endif
    return 1;
#elif defined(MG_WAKE_PROBE)
    /* waited: the queue was empty, so the receive blocked */
    int waited = uxQueueMessagesWaiting(s_edges) == 0;
    int got = xQueueReceive(s_edges, stamp_us, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    wp_woke();
    if (got) wp_ret(waited);
    return got;
#else
    return xQueueReceive(s_edges, stamp_us, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
#endif
}

static void suite_task(void *arg) {
    (void)arg;
    bench_main();
    for (;;) vTaskDelay(portMAX_DELAY);
}

void app_main(void) {
    xTaskCreatePinnedToCore(suite_task, "bench", 24576, NULL, 5, NULL, 1);
}
