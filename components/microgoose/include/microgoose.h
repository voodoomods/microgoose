// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the C side of the Goose-on-ESP32 bridge.
   Everything here is callable from Goose through `extern fn` (see lib/mcu.goose). */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- runtime glue (mg_compat.c / mg_main.c) ---- */
int mg_check_guards(void);
size_t mg_stack_bytes_reserved(void);
void mg_stack_pool_reserve(size_t bytes);       /* before WiFi; see mg_compat.c */
int mg_guard_for_watchpoint(int core, int wp, void **base, size_t *usable);
void mg_fs_mount(void);                         /* mg_fs_vfs.c */
void mg_cfg_boot(void);                         /* mg_config.c, written by microgoose */

/* ---- HAL exposed to Goose (mg_hal.c). Only plain scalars cross. ---- */
void mg_delay_ms(int32_t ms);
int64_t mg_millis(void);
int64_t mg_micros(void);
void mg_yield(void);

void mg_pin_output(int32_t pin);
void mg_pin_input(int32_t pin, int32_t pull);   /* pull: 0 none, 1 up, 2 down */
void mg_pin_write(int32_t pin, int32_t level);
int32_t mg_pin_read(int32_t pin);

void mg_rgb_init(int32_t pin);                  /* WS2812 on the dev board */
void mg_rgb(int32_t r, int32_t g, int32_t b);

/* A Goose u16[:] as it crosses to C: Goose's own sl_u16, packed like all
   Goose types, with its pointer widened to 64 bits (ptr64_layout). */
#pragma pack(push, 1)
typedef struct { union { uint16_t *data; uint64_t data__mgpad; }; int64_t len; } mg_sl_u16;
#pragma pack(pop)

int32_t mg_adc_read_mv(int32_t pin);            /* one-shot, calibrated millivolts; -1: no ADC */
int32_t mg_adc_read_raw(int32_t pin);           /* 0 .. 2^mg_adc_bits() - 1 */
int32_t mg_adc_to_mv(int32_t pin, int32_t raw);
int32_t mg_adc_bits(void);
int32_t mg_adc_range(int32_t pin, int32_t max_mv);   /* returns the range's top, mV */
int32_t mg_adc_capture(int32_t pin, int32_t rate_hz, mg_sl_u16 out);   /* returns Hz */
int32_t mg_dac_bits(void);                      /* 0: no DAC */
uint8_t mg_dac_write(int32_t pin, int32_t value);
uint8_t mg_dac_write_mv(int32_t pin, int32_t mv);
void mg_dac_off(int32_t pin);
int32_t mg_pwm_start(int32_t pin, int32_t freq_hz);  /* returns the frequency it hit */
uint8_t mg_pwm_duty(int32_t pin, float duty);        /* 0.0 .. 1.0 */
uint8_t mg_pwm_pulse_us(int32_t pin, int32_t us);    /* high time per period */
void mg_pwm_stop(int32_t pin);
float mg_chip_temp_c(void);                    /* on-die temperature sensor */
uint32_t mg_random(void);                       /* hardware RNG */
int32_t mg_free_heap(void);
int32_t mg_cpu_mhz(void);
int32_t mg_core_id(void);

#ifdef __cplusplus
}
#endif
