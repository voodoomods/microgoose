// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* What bench.c needs from a board: the rest (tasks, queues) is FreeRTOS,
   which the ESP32s (ESP-IDF), the STM32H7 port and the Pico 2 W port run. */
#pragma once
#include <stdint.h>

int64_t bp_now_us(void);           /* microseconds, the clock Goose's micros() reads */
int32_t bp_free_heap(void);        /* bytes, as Goose's free_heap() counts them */
int bp_core_id(void);
int bp_cpu_mhz(void);
int bp_hardware_threads(void);
void bp_write(const char *s, int n);   /* one console write */

/* Tasks: the priority and stack Goose gives its main program and workers. */
#define BP_WORKER_STACK_BYTES (16 * 1024)
unsigned bp_worker_prio(void);
/* xTaskCreate's stack depth unit differs: bytes on ESP-IDF, words elsewhere. */
uint32_t bp_stack_depth(uint32_t bytes);

/* A periodic hardware timer whose interrupt stamps each tick with
   bp_now_us() and queues the stamp; bp_timer_wait takes the next one. */
int bp_timer_start(uint32_t period_us);
int bp_timer_wait(int64_t *stamp_us, uint32_t timeout_ms);   /* 1: got one */
void bp_timer_stop(void);

/* A pin that puts out a square wave of `hz` and can watch its own rising
   edges (ESP32s and Pico 2 W: GPIO4, H7: PB0, the pins the Goose suite uses). The edge's
   interrupt stamps it with bp_now_us() and queues the stamp. */
int bp_pin_wave(uint32_t hz);                               /* 0 hz: stop. 1: done */
void bp_pin_watch(int on);
int bp_pin_wait(int64_t *stamp_us, uint32_t timeout_ms);    /* 1: got one */

void bench_main(void);   /* the suite: bench.c */
