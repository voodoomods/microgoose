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
/* Data stacks, native stacks and workers' globals that found no room at
   first and waited for finished workers' memory to be freed (mg_compat.c). */
unsigned mg_stack_waits(void);
void mg_stack_report_main(void *task);         /* the main program's task, for the stack report */
void mg_stack_report_print(void);              /* mg_compat.c: each stack's use */
extern const unsigned char mg_stack_report_on; /* the program's C: built with --stack-report */
size_t mg_stack_bytes_reserved(void);
void mg_stack_pool_reserve(size_t bytes);       /* before WiFi; see mg_compat.c */
int mg_guard_for_watchpoint(int core, int wp, void **base, size_t *usable);
void mg_fs_mount(void);                         /* mg_fs_vfs.c */
void mg_cfg_boot(void);                         /* mg_config.c, written by microgoose */
void mg_heap_for_wifi(void);                    /* a networked program: keep WiFi's share of RAM */

/* ---- HAL exposed to Goose (mg_hal.c). Only plain scalars cross. ---- */
void mg_delay_ms(int32_t ms);
int64_t mg_millis(void);
int64_t mg_micros(void);
void mg_yield(void);

void mg_pin_output(int32_t pin);
void mg_pin_input(int32_t pin, int32_t pull);   /* pull: 0 none, 1 up, 2 down */
void mg_pin_write(int32_t pin, int32_t level);
int32_t mg_pin_read(int32_t pin);

void mg_rgb_init(int32_t pin);                  /* one WS2812: a strip of one */
void mg_rgb(int32_t r, int32_t g, int32_t b);

/* A Goose u16[:] or u8[:] as it crosses to C: Goose's own sl_u16 or sl_u8, packed like all
   Goose types, with its pointer widened to 64 bits (ptr64_layout). */
#pragma pack(push, 1)
typedef struct { union { uint16_t *data; uint64_t data__mgpad; }; int64_t len; } mg_sl_u16;
typedef struct { union { uint8_t *data; uint64_t data__mgpad; }; int64_t len; } mg_sl_u8;
typedef struct { union { int16_t *data; uint64_t data__mgpad; }; int64_t len; } mg_sl_i16;
typedef struct { union { int32_t *data; uint64_t data__mgpad; }; int64_t len; } mg_sl_i32;
#pragma pack(pop)

int32_t mg_leds_open(int32_t pin, int32_t count);    /* returns the strip, or -1 */
uint8_t mg_leds_set(int32_t strip, int32_t i, int32_t r, int32_t g, int32_t b);
uint8_t mg_leds_show(int32_t strip);
uint8_t mg_leds_write(int32_t strip, mg_sl_u8 data);
uint8_t mg_leds_timing(int32_t strip, int32_t t0h_ns, int32_t t1h_ns, int32_t bit_ns, int32_t reset_us);
void mg_leds_close(int32_t strip);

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
int32_t mg_uart_open(int32_t tx, int32_t rx, int32_t baud);    /* returns the port, or -1 */
int32_t mg_uart_write(int32_t port, mg_sl_u8 data);            /* returns bytes sent */
int32_t mg_uart_read(int32_t port, mg_sl_u8 out, int32_t timeout_ms);   /* returns bytes read */
int32_t mg_uart_available(int32_t port);
void mg_uart_close(int32_t port);
uint8_t mg_uart_format(int32_t port, int32_t bits, int32_t parity, int32_t stop_bits);
uint8_t mg_uart_invert(int32_t port, uint8_t tx, uint8_t rx);
uint8_t mg_uart_break(int32_t port, int32_t us);
uint8_t mg_uart_rs485(int32_t port, int32_t pin);   /* -1: off */
int32_t mg_i2c_open(int32_t sda, int32_t scl, int32_t hz);      /* returns the bus, or -1 */
uint8_t mg_i2c_write(int32_t bus, int32_t addr, mg_sl_u8 data);
uint8_t mg_i2c_read(int32_t bus, int32_t addr, mg_sl_u8 out);
uint8_t mg_i2c_write_read(int32_t bus, int32_t addr, mg_sl_u8 data, mg_sl_u8 out);
uint8_t mg_i2c_probe(int32_t bus, int32_t addr);
void mg_i2c_close(int32_t bus);
int32_t mg_spi_open(int32_t sck, int32_t mosi, int32_t miso, int32_t hz, int32_t mode);
uint8_t mg_spi_transfer(int32_t bus, int32_t cs, mg_sl_u8 tx, mg_sl_u8 rx);
uint8_t mg_spi_write(int32_t bus, int32_t cs, mg_sl_u8 data);
uint8_t mg_spi_write_read(int32_t bus, int32_t cs, mg_sl_u8 data, mg_sl_u8 out);
void mg_spi_close(int32_t bus);
int32_t mg_i2s_open(int32_t bclk, int32_t ws, int32_t dout, int32_t din, int32_t rate_hz,
                    int32_t bits, int32_t channels);    /* returns the port, or -1 */
int32_t mg_i2s_rate(int32_t port);                      /* the frame rate made, Hz */
int32_t mg_i2s_write(int32_t port, mg_sl_i16 samples, int32_t timeout_ms);   /* samples taken */
int32_t mg_i2s_write32(int32_t port, mg_sl_i32 samples, int32_t timeout_ms);
int32_t mg_i2s_read(int32_t port, mg_sl_i16 out, int32_t timeout_ms);        /* samples read */
int32_t mg_i2s_read32(int32_t port, mg_sl_i32 out, int32_t timeout_ms);
void mg_i2s_close(int32_t port);
uint8_t mg_pin_watch(int32_t pin, int32_t edges, int32_t debounce_us);   /* edges 0: stop */
int64_t mg_pin_count(int32_t pin);                /* edges seen since pin_watch */
int32_t mg_timer_every(int32_t period_us);         /* returns the timer's id (1000 and up) */
void mg_timer_stop(int32_t id);
int32_t mg_event_wait(int32_t timeout_ms);         /* the next event's source, or -1 */
int64_t mg_event_us(void);                         /* of the event event_wait returned */
int32_t mg_event_level(void);
int32_t mg_event_pending(void);
int64_t mg_event_dropped(void);
int32_t mg_can_open(int32_t tx, int32_t rx, int32_t bitrate, int32_t mode);
uint8_t mg_can_send(int32_t bus, int32_t id, mg_sl_u8 data, int32_t flags, int32_t timeout_ms);
int32_t mg_can_receive(int32_t bus, mg_sl_u8 out, int32_t timeout_ms);
int32_t mg_can_last_id(int32_t bus);
int32_t mg_can_last_flags(int32_t bus);
int32_t mg_can_available(int32_t bus);
int64_t mg_can_dropped(int32_t bus);
uint8_t mg_can_filter(int32_t bus, int32_t id, int32_t mask, int32_t flags);
int32_t mg_can_state(int32_t bus);
int32_t mg_can_tx_errors(int32_t bus);
int32_t mg_can_rx_errors(int32_t bus);
uint8_t mg_can_recover(int32_t bus);
void mg_can_close(int32_t bus);
float mg_chip_temp_c(void);                    /* on-die temperature sensor */
uint32_t mg_random(void);                       /* hardware RNG */
int32_t mg_free_heap(void);
int32_t mg_cpu_mhz(void);
int32_t mg_core_id(void);
void mg_stack_report(void);                    /* prints each stack's use (see --stack-report) */
int32_t mg_task_priority(int32_t up);         /* the calling thread's, in steps above the default */

#ifdef __cplusplus
}
#endif
