// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: lib/mcu.goose's hardware on the Raspberry Pi Pico 2 W
   (RP2350A), through the Pico SDK. The same C names as the ESP32s'
   components/microgoose/mg_hal.c and the H7's mg_h7.c, and the same rules:
   the locking, the waits for interrupts and the event queue follow mg_h7.c.

   Pins are the chip's GPIO numbers, as printed on the board: GPIO0-22 and
   26-28 reach the header. GPIO23-25 and 29 belong to the WiFi chip, so every
   call here treats them as no pin. The program's tasks all run on core 0,
   and so do the interrupts below. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <malloc.h>
#include <time.h>

#include "pico/stdlib.h"
#include "pico/rand.h"
#include "pico/time.h"
#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/pio.h"
#include "hardware/irq.h"
#include "hardware/pwm.h"
#include "hardware/spi.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

int mg_port_workers(void);              /* mg_rp2350.c: workers alive */

typedef struct { union { uint16_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_u16;  /* Goose's sl_u16: see microgoose.h */
typedef struct { union { uint8_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_u8;   /* Goose's sl_u8 */

#define NELEM(a) (sizeof (a) / sizeof (a)[0])
#define GOOSE_PRIO 1                    /* mg_rp2350.c's */

static int rtos_running(void) { return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING; }
static int in_isr(void) { return __get_current_exception() != 0; }

/* The header's GPIOs. */
static int pin_ok(int32_t pin) { return (pin >= 0 && pin <= 22) || (pin >= 26 && pin <= 28); }

/* ======================================================================
   Waiting for an interrupt, and taking turns (mg_h7.c explains both)
   ====================================================================== */
#define MAX_WAITERS 8
static TaskHandle_t volatile s_waiters[MAX_WAITERS];
static volatile uint32_t s_wakes;           /* wake_waiters calls so far: it only has to change */

typedef struct { int slot; uint32_t wakes; } irq_wait_t;

static irq_wait_t irq_arm(void) {
    irq_wait_t w = { -1, s_wakes };
    if (!mg_port_workers() || !rtos_running()) return w;
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    taskENTER_CRITICAL();
    for (int i = 0; i < MAX_WAITERS; i++)
        if (!s_waiters[i]) { s_waiters[i] = me; w.slot = i; break; }
    taskEXIT_CRITICAL();
    return w;
}

static void irq_disarm(irq_wait_t *w) {
    if (w->slot >= 0) s_waiters[w->slot] = NULL;
    w->slot = -1;
}
/* Arms a wait, disarmed when `w` goes out of scope. */
#define IRQ_WAIT(w) irq_wait_t w __attribute__((cleanup(irq_disarm))) = irq_arm()

#define SCB_ICSR (*(volatile uint32_t *)0xE000ED04u)
#define ICSR_PENDSVCLR (1u << 27)

/* Back to GOOSE_PRIO after a wait, keeping the CPU (mg_h7.c's unboost). */
static void unboost(void) {
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    taskENTER_CRITICAL();
    vTaskPrioritySet(NULL, GOOSE_PRIO);
    int above = 0;
    for (int i = 0; i < MAX_WAITERS; i++) {
        TaskHandle_t t = s_waiters[i];
        if (t && t != me && uxTaskPriorityGet(t) > GOOSE_PRIO && eTaskGetState(t) == eReady)
            above = 1;
    }
    if (!above) SCB_ICSR = ICSR_PENDSVCLR;
    taskEXIT_CRITICAL();
}

static void irq_sleep(irq_wait_t *w) {
    if (!mg_port_workers() || !rtos_running()) {
        /* With interrupts masked, one that comes still ends the WFI, and
           its handler runs when they're unmasked. */
        uint32_t k = save_and_disable_interrupts();
        if (s_wakes == w->wakes) __wfi();
        restore_interrupts(k);
    } else {
        vTaskPrioritySet(NULL, GOOSE_PRIO + 1);
        ulTaskNotifyTake(pdTRUE, 1);
        unboost();
    }
    irq_disarm(w);
}

/* At the end of an interrupt handler that may end a wait. */
static void wake_waiters(void) {
    BaseType_t woken = pdFALSE;
    s_wakes++;
    if (!rtos_running()) return;
    for (int i = 0; i < MAX_WAITERS; i++) {
        TaskHandle_t t = s_waiters[i];
        if (t) vTaskNotifyGiveFromISR(t, &woken);
    }
    portYIELD_FROM_ISR(woken);
}

/* HAL calls from different tasks take turns: one recursive lock, taken only
   while a worker is alive and never held across a wait for an interrupt. */
static SemaphoreHandle_t s_hal;
static int hal_lock(void) {
    if (!mg_port_workers() || !s_hal || !rtos_running() || in_isr()) return 0;
    xSemaphoreTakeRecursive(s_hal, portMAX_DELAY);
    return 1;
}
static void hal_unlock_at_exit(int *held) { if (*held) xSemaphoreGiveRecursive(s_hal); }
#define HAL_GUARD() int hal_held_ __attribute__((cleanup(hal_unlock_at_exit), unused)) = hal_lock()

void mg_hal_init(void) { s_hal = xSemaphoreCreateRecursiveMutex(); }   /* main(), at boot */

/* Sleeps the task for whole milliseconds when that's long enough to matter,
   else spins: for the waits below that poll hardware. */
static void pause_until(uint64_t when_us) {
    uint64_t now = time_us_64();
    if (when_us > now + 2000 && rtos_running() && !in_isr())
        vTaskDelay((TickType_t)((when_us - now) / 1000u - 1));
    busy_wait_until(from_us_since_boot(when_us));
}

/* ======================================================================
   Time, GPIO
   ====================================================================== */
void mg_delay_ms(int32_t ms) {
    if (ms <= 0) return;
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
int64_t mg_millis(void) { return (int64_t)(time_us_64() / 1000u); }
int64_t mg_micros(void) { return (int64_t)time_us_64(); }
void mg_yield(void) { if (rtos_running()) taskYIELD(); }

/* The pin's SIO output keeps its level: a pin set high before it becomes an
   output starts high (chip selects). */
void mg_pin_output(int32_t pin) {
    HAL_GUARD();
    if (!pin_ok(pin)) return;
    gpio_set_dir((uint)pin, GPIO_OUT);
    gpio_disable_pulls((uint)pin);
    gpio_set_function((uint)pin, GPIO_FUNC_SIO);
}
/* RP2350 erratum E9: with its input buffer on, a pad that has been high
   leaks enough to hold itself near 2 V against the internal pull-down. A
   pulled-down input starts with the buffer off for a moment, so the
   pull-down brings it low first. An external driver that lets go of the pin
   can still leave it there: the datasheet's fix is a pull-down of 8.2 kOhm
   or less on the board. */
void mg_pin_input(int32_t pin, int32_t pull) {
    HAL_GUARD();
    if (!pin_ok(pin)) return;
    gpio_set_dir((uint)pin, GPIO_IN);
    gpio_set_pulls((uint)pin, pull == 1, pull == 2);
    gpio_set_function((uint)pin, GPIO_FUNC_SIO);
    if (pull == 2) {
        gpio_set_input_enabled((uint)pin, false);
        busy_wait_us(20);                       /* ~50 kOhm into the pad: a few us */
        gpio_set_input_enabled((uint)pin, true);
    }
}
void mg_pin_write(int32_t pin, int32_t level) {
    if (pin_ok(pin)) gpio_put((uint)pin, level != 0);
}
int32_t mg_pin_read(int32_t pin) {
    return pin_ok(pin) ? (int32_t)gpio_get((uint)pin) : -1;
}

static void pin_release(int32_t pin) {
    if (pin >= 0) mg_pin_input(pin, 0);
}

/* ---- LED strips (WS2812 and the like) via PIO ----------------------------
   A state machine per strip, running four instructions assembled here with
   the strip's delays:
       0: out x, 1     side 0 [T3-1]   low: the end of the bit before
       1: jmp !x, 3    side 1 [T1-1]   high: every bit
       2: jmp 0        side 1 [T2-1]   a 1 stays high
       3: nop          side 0 [T2-1]   a 0 goes low
   so a 0 is high for T1 cycles and a 1 for T1 + T2, and a bit takes
   T1 + T2 + T3. With no data, `out` stalls with the pin low. The clock
   divider and T1..T3 (1 to 16 cycles each) are the closest fit to the asked
   times. DMA feeds it bytes: a byte written to the FIFO arrives four times
   over, and the state machine shifts out the top 8 bits, MSB first. */
#define LEDS_MAX 4
typedef struct {
    PIO pio; uint sm, offset;
    pio_program_t prog;
    uint16_t code[4];
    uint32_t div256;                /* the clock divider, 16.8 */
    uint8_t *buf;
    int32_t count, pin, reset_us, bit_ns;
    uint64_t ready_us;              /* the reset time is over */
} strip_t;
static strip_t s_strip[LEDS_MAX];
static int s_rgb = -1;

static int leds_times_ok(int32_t t0h, int32_t t1h, int32_t bit, int32_t reset_us) {
    return t0h >= 100 && t1h - t0h >= 100 && bit - t1h >= 100 && bit <= 1000000
        && reset_us >= 0 && reset_us <= 1000000;
}
static int64_t abs64(int64_t v) { return v < 0 ? -v : v; }

/* The best cycle count per bit (3 to 48) for the asked times: its program
   and divider in `s`. False when none comes within 10% of each time. */
static int leds_fit(strip_t *s, int32_t t0h, int32_t t1h, int32_t bit) {
    uint64_t sys = clock_get_hz(clk_sys);
    int64_t best = -1;
    uint32_t t1b = 0, t2b = 0, t3b = 0, divb = 0;
    for (uint64_t n = 3; n <= 48; n++) {
        uint64_t div256 = ((uint64_t)bit * sys * 256 + n * 500000000u) / (n * 1000000000u);
        if (div256 < 256 || div256 > 0xFFFFFFu) continue;
        uint64_t c = div256 * 1000000000u * 256 / sys;     /* ns x 65536 per cycle */
        int64_t a = (int64_t)(((uint64_t)t0h * 65536 + c / 2) / c);
        int64_t ab = (int64_t)(((uint64_t)t1h * 65536 + c / 2) / c);
        int64_t t1 = a, t2 = ab - a, t3 = (int64_t)n - ab;
        if (t1 < 1 || t2 < 1 || t3 < 1 || t1 > 16 || t2 > 16 || t3 > 16) continue;
        /* the worst error, in parts per million of its time */
        int64_t e0 = abs64(a * (int64_t)c - (int64_t)t0h * 65536) * 1000000 / ((int64_t)t0h * 65536);
        int64_t e1 = abs64(ab * (int64_t)c - (int64_t)t1h * 65536) * 1000000 / ((int64_t)t1h * 65536);
        int64_t eb = abs64((int64_t)(n * c) - (int64_t)bit * 65536) * 1000000 / ((int64_t)bit * 65536);
        int64_t e = e0 > e1 ? e0 : e1;
        if (eb > e) e = eb;
        if (best < 0 || e < best) {
            best = e;
            t1b = (uint32_t)t1; t2b = (uint32_t)t2; t3b = (uint32_t)t3; divb = (uint32_t)div256;
        }
    }
    if (best < 0 || best > 100000) return 0;
    s->code[0] = (uint16_t)(pio_encode_out(pio_x, 1) | pio_encode_sideset(1, 0) | pio_encode_delay(t3b - 1));
    s->code[1] = (uint16_t)(pio_encode_jmp_not_x(3) | pio_encode_sideset(1, 1) | pio_encode_delay(t1b - 1));
    s->code[2] = (uint16_t)(pio_encode_jmp(0) | pio_encode_sideset(1, 1) | pio_encode_delay(t2b - 1));
    s->code[3] = (uint16_t)(pio_encode_nop() | pio_encode_sideset(1, 0) | pio_encode_delay(t2b - 1));
    s->div256 = divb;
    s->bit_ns = bit;
    return 1;
}

/* (Re)starts the state machine on the program at s->offset. */
static void leds_sm_start(strip_t *s) {
    pio_sm_set_enabled(s->pio, s->sm, false);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, s->offset, s->offset + 3);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, (uint)s->pin);
    sm_config_set_out_shift(&c, false, true, 8);            /* MSB first, a byte per pull */
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv_int_frac8(&c, s->div256 >> 8, (uint8_t)(s->div256 & 0xFF));
    pio_sm_init(s->pio, s->sm, s->offset, &c);
    pio_sm_set_enabled(s->pio, s->sm, true);
}

static strip_t *strip_at(int32_t n) {
    return n >= 0 && n < LEDS_MAX && s_strip[n].buf ? &s_strip[n] : NULL;
}

static void strip_free(strip_t *s) {
    pio_sm_set_enabled(s->pio, s->sm, false);
    pio_remove_program_and_unclaim_sm(&s->prog, s->pio, s->sm, s->offset);
    free(s->buf);
    int32_t pin = s->pin;
    *s = (strip_t){ 0 };
    mg_pin_write(pin, 0);
    mg_pin_output(pin);
}

int32_t mg_leds_open(int32_t pin, int32_t count) {
    HAL_GUARD();
    if (!pin_ok(pin) || count < 1 || count > 65535) return -1;
    for (int n = 0; n < LEDS_MAX; n++)                  /* the same pin again: open it anew */
        if (s_strip[n].buf && s_strip[n].pin == pin) { strip_free(&s_strip[n]); if (s_rgb == n) s_rgb = -1; }
    for (int n = 0; n < LEDS_MAX; n++) {
        strip_t *s = &s_strip[n];
        if (s->buf) continue;
        s->pin = pin;
        if (!leds_fit(s, 350, 700, 1250)) return -1;
        s->prog = (pio_program_t){ .instructions = s->code, .length = 4, .origin = -1 };
        uint8_t *buf = calloc((size_t)count, 3);
        if (!buf) return -1;
        if (!pio_claim_free_sm_and_add_program_for_gpio_range(&s->prog, &s->pio, &s->sm, &s->offset,
                                                              (uint)pin, 1, true)) {
            free(buf);
            *s = (strip_t){ 0 };
            return -1;
        }
        s->buf = buf;
        s->count = count;
        s->reset_us = 300;
        s->ready_us = 0;
        pio_sm_set_pins_with_mask(s->pio, s->sm, 0, 1u << pin);
        pio_sm_set_consecutive_pindirs(s->pio, s->sm, (uint)pin, 1, true);
        pio_gpio_init(s->pio, (uint)pin);
        leds_sm_start(s);
        return n;
    }
    return -1;
}

static uint8_t byte_of(int32_t v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

uint8_t mg_leds_set(int32_t strip, int32_t i, int32_t r, int32_t g, int32_t b) {
    HAL_GUARD();
    strip_t *s = strip_at(strip);
    if (!s || i < 0 || i >= s->count) return 0;
    uint8_t *p = s->buf + 3 * i;
    p[0] = byte_of(g); p[1] = byte_of(r); p[2] = byte_of(b);
    return 1;
}

static uint8_t leds_send(strip_t *s, const uint8_t *data, uint32_t len) {
    pause_until(s->ready_us);
    uint64_t bits_us = ((uint64_t)len * 8 + 16) * (uint64_t)s->bit_ns / 1000u;
    uint64_t limit = time_us_64() + 2 * bits_us + 100000;
    uint32_t stall = 1u << (PIO_FDEBUG_TXSTALL_LSB + s->sm);
    int ok = 1;
    if (len) {
        int dch = dma_claim_unused_channel(false);
        if (dch < 0) return 0;
        dma_channel_config c = dma_channel_get_default_config((uint)dch);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, pio_get_dreq(s->pio, s->sm, true));
        dma_channel_configure((uint)dch, &c, &s->pio->txf[s->sm], data, len, true);
        while (dma_channel_is_busy((uint)dch)) {
            uint64_t now = time_us_64();
            if (now > limit) { ok = 0; break; }
            if (bits_us > 4000) pause_until(now + 1000);
        }
        if (!ok) dma_channel_abort((uint)dch);
        dma_channel_unclaim((uint)dch);
        /* All of it is in the FIFO now: the state machine stalls at `out`
           once the last bit is out, and sets TXSTALL for as long as it
           stalls, so clearing the flag here can't lose it. */
        s->pio->fdebug = stall;
        while (ok && !(s->pio->fdebug & stall)) {
            uint64_t now = time_us_64();
            if (now > limit) ok = 0;
            else if ((uint64_t)s->bit_ns * 72 > 4000000u) pause_until(now + 1000);
        }
        if (!ok) {                                  /* drop what's left: the pin goes low */
            pio_sm_clear_fifos(s->pio, s->sm);
            leds_sm_start(s);
        }
    }
    s->ready_us = time_us_64() + (uint64_t)s->reset_us;
    return (uint8_t)ok;
}

uint8_t mg_leds_show(int32_t strip) {
    HAL_GUARD();
    strip_t *s = strip_at(strip);
    return s ? leds_send(s, s->buf, 3u * (uint32_t)s->count) : 0;
}

uint8_t mg_leds_write(int32_t strip, mg_sl_u8 data) {
    HAL_GUARD();
    strip_t *s = strip_at(strip);
    if (!s || data.len < 0 || data.len > 0x0FFFFFFF) return 0;
    return leds_send(s, data.data, (uint32_t)data.len);
}

uint8_t mg_leds_timing(int32_t strip, int32_t t0h_ns, int32_t t1h_ns, int32_t bit_ns, int32_t reset_us) {
    HAL_GUARD();
    strip_t *s = strip_at(strip);
    if (!s || !leds_times_ok(t0h_ns, t1h_ns, bit_ns, reset_us)) return 0;
    strip_t try = *s;
    if (!leds_fit(&try, t0h_ns, t1h_ns, bit_ns)) return 0;
    pio_sm_set_enabled(s->pio, s->sm, false);
    for (int k = 0; k < 4; k++) {                   /* jumps are to the program's own offset */
        uint16_t op = try.code[k];
        s->code[k] = op;
        s->pio->instr_mem[s->offset + k] = (op & 0xE000u) == 0 ? op + s->offset : op;
    }
    s->div256 = try.div256;
    s->bit_ns = try.bit_ns;
    s->reset_us = reset_us;
    leds_sm_start(s);
    return 1;
}

void mg_leds_close(int32_t strip) {
    HAL_GUARD();
    strip_t *s = strip_at(strip);
    if (!s) return;
    strip_free(s);
    if (s_rgb == strip) s_rgb = -1;
}

void mg_rgb_init(int32_t pin) {
    if (s_rgb >= 0) mg_leds_close(s_rgb);
    s_rgb = mg_leds_open(pin, 1);
}

void mg_rgb(int32_t r, int32_t g, int32_t b) {
    if (s_rgb < 0) return;
    mg_leds_set(s_rgb, 0, r, g, b);
    mg_leds_show(s_rgb);
}

/* ======================================================================
   ADC: GPIO26-28 (channels 0-2), 12 bits, against the 3.3 V supply
   ====================================================================== */
#define ADC_FULL 4095
#define ADC_VREF_MV 3300                /* ADC_VREF is the 3.3 V rail on the Pico 2 W */
static uint8_t s_adc_on;

static int adc_channel(int32_t pin) { return pin >= 26 && pin <= 28 ? pin - 26 : -1; }

static void adc_up(void) {
    if (!s_adc_on) { adc_init(); s_adc_on = 1; }
}

/* The pin's channel with the ADC on and the pin analog, or -1. */
static int adc_pin(int32_t pin) {
    int ch = adc_channel(pin);
    if (ch < 0) return -1;
    adc_up();
    adc_gpio_init((uint)pin);
    return ch;
}

int32_t mg_adc_read_raw(int32_t pin) {
    HAL_GUARD();
    int ch = adc_pin(pin);
    if (ch < 0) return -1;
    adc_select_input((uint)ch);
    return (int32_t)adc_read();
}
int32_t mg_adc_to_mv(int32_t pin, int32_t raw) {
    if (adc_channel(pin) < 0 || raw < 0 || raw > ADC_FULL) return -1;
    return (int32_t)(((int64_t)raw * ADC_VREF_MV + ADC_FULL / 2) / ADC_FULL);
}
int32_t mg_adc_read_mv(int32_t pin) {
    HAL_GUARD();
    int32_t raw = mg_adc_read_raw(pin);
    return raw < 0 ? -1 : mg_adc_to_mv(pin, raw);
}
int32_t mg_adc_bits(void) { return 12; }
int32_t mg_adc_range(int32_t pin, int32_t max_mv) {
    (void)max_mv;                               /* one range: 0 to 3.3 V */
    return adc_channel(pin) < 0 ? -1 : ADC_VREF_MV;
}

/* Below this rate the ADC's divider (16 bits of cycles) can't pace it, so
   the readings are timed by the CPU instead. */
static int32_t adc_capture_polled(int ch, int32_t rate_hz, mg_sl_u16 out) {
    adc_select_input((uint)ch);
    uint64_t t0 = time_us_64(), last = t0;
    int64_t k;
    for (k = 0; k < out.len; k++) {
        uint64_t due = t0 + (uint64_t)k * 1000000u / (uint32_t)rate_hz;
        pause_until(due);
        last = time_us_64();
        out.data[k] = adc_read();
    }
    if (k < 2 || last == t0) return rate_hz;
    return (int32_t)(((uint64_t)(k - 1) * 1000000u + (last - t0) / 2) / (last - t0));
}

/* The ADC runs free at the rate its divider sets (one reading takes 96 of
   its 48 MHz cycles: 500 kHz at most), and DMA moves each reading out of its
   FIFO into `out`, so the rate holds whatever else runs. A start that comes
   while a reading is under way is skipped, so a period of 96 cycles gives
   250 kHz: the fastest rate is the divider off, readings back to back. */
int32_t mg_adc_capture(int32_t pin, int32_t rate_hz, mg_sl_u16 out) {
    HAL_GUARD();
    int ch = adc_pin(pin);
    if (ch < 0 || rate_hz <= 0 || out.len <= 0 || out.len > 0x0FFFFFFF) return -1;
    uint64_t clk = clock_get_hz(clk_adc);
    uint64_t period256 = (clk * 256 + (uint32_t)rate_hz / 2) / (uint32_t)rate_hz;   /* cycles x 256 */
    if (period256 < 97 * 256) period256 = 96 * 256;        /* back to back */
    if (period256 - 256 > 0xFFFFFFu) return adc_capture_polled(ch, rate_hz, out);
    int dch = dma_claim_unused_channel(false);
    if (dch < 0) return adc_capture_polled(ch, rate_hz, out);
    adc_select_input((uint)ch);
    adc_fifo_setup(true, true, 1, false, false);
    adc_fifo_drain();
    /* INT.FRAC: a reading every 1 + DIV cycles; 0: back to back */
    adc_hw->div = period256 == 96 * 256 ? 0 : (uint32_t)(period256 - 256);
    dma_channel_config c = dma_channel_get_default_config((uint)dch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, DREQ_ADC);
    dma_channel_configure((uint)dch, &c, out.data, &adc_hw->fifo, (uint32_t)out.len, true);
    uint64_t need_us = (uint64_t)out.len * period256 * 1000000u / (clk * 256);
    uint64_t t0 = time_us_64(), limit = t0 + 2 * need_us + 100000;
    adc_run(true);
    int ok = 1;
    while (dma_channel_is_busy((uint)dch)) {
        uint64_t now = time_us_64();
        if (now > limit) { ok = 0; break; }
        if (need_us > 4000) pause_until(now + 1000);
    }
    adc_run(false);
    if (!ok) dma_channel_abort((uint)dch);
    adc_fifo_drain();
    adc_fifo_setup(false, false, 0, false, false);
    adc_hw->div = 0;
    dma_channel_unclaim((uint)dch);
    if (!ok) return -1;
    return (int32_t)((clk * 256 + period256 / 2) / period256);
}

/* The sensor's datasheet line: 0.706 V at 27 C, -1.721 mV per degree. */
float mg_chip_temp_c(void) {
    HAL_GUARD();
    static uint8_t on;
    adc_up();
    if (!on) {
        adc_set_temp_sensor_enabled(true);
        busy_wait_ms(2);                        /* read 3 C high before it settled */
        on = 1;
    }
    adc_select_input(ADC_TEMPERATURE_CHANNEL_NUM);
    (void)adc_read();                           /* the first after a switch settles */
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) sum += adc_read();
    float v = (float)sum / 16.0f * (ADC_VREF_MV / 1000.0f) / (float)ADC_FULL;
    return 27.0f - (v - 0.706f) / 0.001721f;
}

/* No DAC on the RP2350. */
int32_t mg_dac_bits(void) { return 0; }
uint8_t mg_dac_write(int32_t pin, int32_t value) { (void)pin; (void)value; return 0; }
uint8_t mg_dac_write_mv(int32_t pin, int32_t mv) { (void)pin; (void)mv; return 0; }
void mg_dac_off(int32_t pin) { (void)pin; }

/* ======================================================================
   PWM: 8 slices of two channels. GPIO n is slice (n / 2) % 8, channel
   n % 2 (A, B), so GPIO n and n + 16 are the same channel and can't run at
   once, and a slice's two pins share its frequency. The counter runs at
   clk_sys / DIV (DIV 1 to 255 + 15/16) and wraps at TOP (16 bits); a level
   takes effect at the wrap. pin_read() reads the pin: its input stays on.
   ====================================================================== */
#define PWM_SLICES 8
static uint32_t s_slice_asked[PWM_SLICES], s_slice_got[PWM_SLICES];
static uint32_t s_slice_div16[PWM_SLICES], s_slice_top1[PWM_SLICES];
static int8_t s_chan_pin[PWM_SLICES][2];        /* pin + 1 on each channel; 0: free */

static int slice_program(uint s, uint32_t hz) {
    uint64_t clk = clock_get_hz(clk_sys);
    uint64_t total16 = (clk * 16 + hz / 2) / hz;           /* counter ticks per period, x16 */
    uint64_t div16 = (total16 + 65534) / 65535;            /* so TOP + 1 <= 65535: a full duty fits */
    if (div16 < 16) div16 = 16;
    if (div16 > 0xFFF) return 0;                           /* too slow */
    uint64_t top1 = (total16 + div16 / 2) / div16;
    if (top1 < 2) return 0;                                /* too fast */
    if (top1 > 65535) top1 = 65535;
    pwm_config c = pwm_get_default_config();
    pwm_config_set_clkdiv_int_frac4(&c, (uint32_t)(div16 >> 4), (uint8_t)(div16 & 15));
    pwm_config_set_wrap(&c, (uint16_t)(top1 - 1));
    pwm_init(s, &c, true);                                 /* both levels 0 */
    s_slice_asked[s] = hz;
    s_slice_div16[s] = (uint32_t)div16;
    s_slice_top1[s] = (uint32_t)top1;
    s_slice_got[s] = (uint32_t)((clk * 16 + div16 * top1 / 2) / (div16 * top1));
    return 1;
}

int32_t mg_pwm_start(int32_t pin, int32_t freq_hz) {
    HAL_GUARD();
    if (!pin_ok(pin) || freq_hz <= 0) return -1;
    uint s = pwm_gpio_to_slice_num((uint)pin), c = pwm_gpio_to_channel((uint)pin);
    if (s >= PWM_SLICES) return -1;
    if (s_chan_pin[s][c] && s_chan_pin[s][c] != pin + 1) return -1;   /* GPIO n +- 16 runs */
    int other = s_chan_pin[s][c ^ 1] != 0;
    if (other ? s_slice_asked[s] != (uint32_t)freq_hz : !slice_program(s, (uint32_t)freq_hz))
        return -1;
    pwm_set_chan_level(s, c, 0);
    gpio_set_function((uint)pin, GPIO_FUNC_PWM);
    s_chan_pin[s][c] = (int8_t)(pin + 1);
    return (int32_t)s_slice_got[s];
}

static int pwm_running(int32_t pin, uint *s, uint *c) {
    if (!pin_ok(pin)) return 0;
    *s = pwm_gpio_to_slice_num((uint)pin);
    *c = pwm_gpio_to_channel((uint)pin);
    return *s < PWM_SLICES && s_chan_pin[*s][*c] == pin + 1;
}

static void pwm_level(uint s, uint c, uint64_t ticks) {
    pwm_set_chan_level(s, c, (uint16_t)(ticks > s_slice_top1[s] ? s_slice_top1[s] : ticks));
}

uint8_t mg_pwm_duty(int32_t pin, float duty) {
    HAL_GUARD();
    uint s, c;
    if (!pwm_running(pin, &s, &c)) return 0;
    if (!(duty >= 0.0f)) duty = 0.0f;                      /* NaN too */
    if (duty > 1.0f) duty = 1.0f;
    pwm_level(s, c, (uint64_t)((double)duty * s_slice_top1[s] + 0.5));
    return 1;
}

uint8_t mg_pwm_pulse_us(int32_t pin, int32_t us) {
    HAL_GUARD();
    uint s, c;
    if (!pwm_running(pin, &s, &c) || us < 0) return 0;
    uint64_t clk = clock_get_hz(clk_sys);
    uint64_t d = (uint64_t)s_slice_div16[s] * 1000000u;
    pwm_level(s, c, ((uint64_t)us * clk * 16 + d / 2) / d);
    return 1;
}

void mg_pwm_stop(int32_t pin) {
    HAL_GUARD();
    uint s, c;
    if (!pwm_running(pin, &s, &c)) return;
    pwm_set_chan_level(s, c, 0);
    s_chan_pin[s][c] = 0;
    if (!s_chan_pin[s][c ^ 1]) { pwm_set_enabled(s, false); s_slice_asked[s] = 0; }
    mg_pin_write(pin, 0);                                  /* a plain output again, low */
    mg_pin_output(pin);
}

/* A chip select: a plain output, high (idle) from the moment it is one. */
static uint32_t s_cs_ready;
static void cs_level(int32_t cs, int level) {
    if (!pin_ok(cs)) return;
    if (!(s_cs_ready >> cs & 1)) {
        mg_pin_write(cs, 1);
        mg_pin_output(cs);
        s_cs_ready |= 1u << cs;
    }
    mg_pin_write(cs, level);
}

/* ======================================================================
   UART: UART0 and UART1. The pin picks the port: GPIO0-3, 12-19 and 28-29
   are UART0's, 4-11 and 20-27 UART1's. TX on GPIO 4k (or 4k + 2), RX on
   4k + 1 (or 4k + 3). Received bytes go from the RX interrupt into a
   256-byte ring per port; sending waits on the FIFO. No one-wire mode: a pin
   can't be both a TX and an RX. Inversion is the pads' override, so it
   holds for whatever drives the pin. A break hands the TX pin to SIO,
   driven low, for its length; the override inverts that too. The RS-485
   direction pin is a GPIO uart_write raises before the first byte and
   lowers once BUSY clears, after the last stop bit.
   ====================================================================== */
#define UART_RING 256
typedef struct {
    volatile uint16_t head, tail; uint8_t buf[UART_RING];
    int8_t tx, rx, de; uint8_t open;
    int32_t baud;
} uart_t;
static uart_t s_uart[2];

static int uart_of(int32_t pin) { return ((pin + 4) >> 3) & 1; }

static void uart_isr(int u) {
    uart_inst_t *x = UART_INSTANCE(u);
    uart_t *s = &s_uart[u];
    while (uart_is_readable(x)) {
        uint8_t b = (uint8_t)uart_get_hw(x)->dr;
        uint16_t next = (uint16_t)((s->head + 1) % UART_RING);
        if (next != s->tail) { s->buf[s->head] = b; s->head = next; }    /* full: dropped */
    }
    uart_get_hw(x)->rsr = 0;                                /* clears overrun and the rest */
    wake_waiters();
}
static void uart0_isr(void) { uart_isr(0); }
static void uart1_isr(void) { uart_isr(1); }

static void uart_free(int u) {
    uart_inst_t *x = UART_INSTANCE(u);
    uart_set_irqs_enabled(x, false, false);
    irq_set_enabled(UART_IRQ_NUM(x), false);
    uart_deinit(x);
    pin_release(s_uart[u].tx);
    pin_release(s_uart[u].rx);
    s_uart[u].open = 0;
}

int32_t mg_uart_open(int32_t tx, int32_t rx, int32_t baud) {
    HAL_GUARD();
    if (baud <= 0 || (tx < 0 && rx < 0) || tx == rx) return -1;
    if ((tx >= 0 && (!pin_ok(tx) || tx % 2 != 0)) || (rx >= 0 && (!pin_ok(rx) || rx % 2 != 1)))
        return -1;
    int u = uart_of(tx >= 0 ? tx : rx);
    if (tx >= 0 && rx >= 0 && uart_of(rx) != u) return -1;
    uart_t *s = &s_uart[u];
    if (s->open) {
        if (s->tx != tx || s->rx != rx) return -1;         /* the port has other pins */
        uart_free(u);                                      /* the same pins again: reopen */
    }
    uint64_t clk = clock_get_hz(clk_peri);
    if ((uint64_t)baud * 16 > clk || (uint64_t)baud * 16 * 65535 < clk) return -1;
    uart_inst_t *x = UART_INSTANCE(u);
    uart_init(x, (uint)baud);                              /* 8N1, FIFOs on */
    s->head = s->tail = 0;
    s->tx = (int8_t)tx;
    s->rx = (int8_t)rx;
    s->de = -1;
    s->baud = baud;
    s->open = 1;
    if (tx >= 0) gpio_set_function((uint)tx, UART_FUNCSEL_NUM(x, tx));
    if (rx >= 0) {
        gpio_pull_up((uint)rx);
        gpio_set_function((uint)rx, UART_FUNCSEL_NUM(x, rx));
        irq_set_exclusive_handler(UART_IRQ_NUM(x), u ? uart1_isr : uart0_isr);
        irq_set_enabled(UART_IRQ_NUM(x), true);
        uart_set_irqs_enabled(x, true, false);
    }
    return u;
}

static int uart_port(int32_t port) { return port >= 0 && port < 2 && s_uart[port].open; }

int32_t mg_uart_write(int32_t port, mg_sl_u8 data) {
    HAL_GUARD();
    if (!uart_port(port) || s_uart[port].tx < 0 || data.len < 0) return -1;
    uart_inst_t *x = UART_INSTANCE(port);
    int de = data.len > 0 ? s_uart[port].de : -1;
    if (de >= 0) mg_pin_write(de, 1);
    uart_write_blocking(x, data.data, (size_t)data.len);
    if (de >= 0) {
        uart_tx_wait_blocking(x);                          /* the last stop bit is out */
        mg_pin_write(de, 0);
    }
    return (int32_t)data.len;
}

int32_t mg_uart_available(int32_t port) {
    if (!uart_port(port)) return -1;
    return (int32_t)((s_uart[port].head + UART_RING - s_uart[port].tail) % UART_RING);
}

int32_t mg_uart_read(int32_t port, mg_sl_u8 out, int32_t timeout_ms) {
    if (!uart_port(port) || out.len < 0) return -1;
    uart_t *s = &s_uart[port];
    uint64_t t0 = time_us_64();
    int64_t n = 0;
    while (n < out.len) {
        IRQ_WAIT(w);
        int got = 0;
        {
            HAL_GUARD();
            if (s->tail != s->head) {
                out.data[n++] = s->buf[s->tail];
                s->tail = (uint16_t)((s->tail + 1) % UART_RING);
                got = 1;
            }
        }
        if (got) continue;
        if (timeout_ms >= 0 && time_us_64() - t0 >= (uint64_t)timeout_ms * 1000u) break;
        irq_sleep(&w);                                     /* a byte or the 1 ms tick */
    }
    return (int32_t)n;
}

void mg_uart_close(int32_t port) {
    HAL_GUARD();
    if (uart_port(port)) uart_free(port);
}

uint8_t mg_uart_format(int32_t port, int32_t bits, int32_t parity, int32_t stop_bits) {
    HAL_GUARD();
    if (!uart_port(port) || bits < 5 || bits > 8 || parity < 0 || parity > 2
        || (stop_bits != 1 && stop_bits != 2)) return 0;
    uart_inst_t *x = UART_INSTANCE(port);
    uart_tx_wait_blocking(x);
    uart_set_format(x, (uint)bits, (uint)stop_bits,
                    parity == 1 ? UART_PARITY_EVEN : parity == 2 ? UART_PARITY_ODD : UART_PARITY_NONE);
    return 1;
}

uint8_t mg_uart_invert(int32_t port, uint8_t tx, uint8_t rx) {
    HAL_GUARD();
    if (!uart_port(port)) return 0;
    uart_t *s = &s_uart[port];
    uart_tx_wait_blocking(UART_INSTANCE(port));
    if (s->tx >= 0) gpio_set_outover((uint)s->tx, tx ? GPIO_OVERRIDE_INVERT : GPIO_OVERRIDE_NORMAL);
    if (s->rx >= 0) {
        gpio_set_inover((uint)s->rx, rx ? GPIO_OVERRIDE_INVERT : GPIO_OVERRIDE_NORMAL);
        gpio_set_pulls((uint)s->rx, !rx, rx != 0);         /* the pull holds an idle line */
    }
    return 1;
}

/* The idle after a break before the next byte: a bit time, and at least
   DMX512's 12 us mark. */
static int32_t break_mark_us(int32_t baud) {
    int32_t bit = (1000000 + baud - 1) / baud;
    return bit > 12 ? bit : 12;
}

uint8_t mg_uart_break(int32_t port, int32_t us) {
    int32_t tx, de;
    uint64_t end;
    {
        HAL_GUARD();
        if (us < 0 || !uart_port(port) || s_uart[port].tx < 0) return 0;
        uart_tx_wait_blocking(UART_INSTANCE(port));
        tx = s_uart[port].tx;
        de = s_uart[port].de;
        if (de >= 0) mg_pin_write(de, 1);
        gpio_put((uint)tx, 0);
        gpio_set_dir((uint)tx, GPIO_OUT);
        hw_write_masked(&io_bank0_hw->io[tx].ctrl,             /* FUNCSEL only: keeps the override */
                        (uint32_t)GPIO_FUNC_SIO << IO_BANK0_GPIO0_CTRL_FUNCSEL_LSB,
                        IO_BANK0_GPIO0_CTRL_FUNCSEL_BITS);
        end = time_us_64() + (uint64_t)us;
    }
    pause_until(end);
    HAL_GUARD();
    if (uart_port(port) && s_uart[port].tx == tx) {
        hw_write_masked(&io_bank0_hw->io[tx].ctrl,
                        (uint32_t)UART_FUNCSEL_NUM(UART_INSTANCE(port), tx) << IO_BANK0_GPIO0_CTRL_FUNCSEL_LSB,
                        IO_BANK0_GPIO0_CTRL_FUNCSEL_BITS);
        busy_wait_us((uint64_t)break_mark_us(s_uart[port].baud));
        if (s_uart[port].de == de && de >= 0) mg_pin_write(de, 0);
    }
    return 1;
}

uint8_t mg_uart_rs485(int32_t port, int32_t pin) {
    HAL_GUARD();
    if (!uart_port(port)) return 0;
    uart_t *s = &s_uart[port];
    if (pin == s->de) return 1;
    if (pin >= 0 && (!pin_ok(pin) || pin == s->tx || pin == s->rx)) return 0;
    if (s->de >= 0) mg_pin_write(s->de, 0);
    if (pin >= 0) {                                        /* low before it drives: no glitch */
        mg_pin_write(pin, 0);
        mg_pin_output(pin);
    }
    s->de = (int8_t)pin;
    return 1;
}

/* ======================================================================
   I2C: I2C0 and I2C1, masters. SDA on even GPIOs, SCL on odd ones; GPIO
   4k and 4k + 1 are I2C0's, 4k + 2 and 4k + 3 I2C1's. The pins get the
   internal pull-ups. 10 kHz to 1 MHz. A transfer gives up 100 ms past the
   time its bytes take, and resets the controller. The controller can't
   send an address alone, so a probe reads one byte.
   ====================================================================== */
typedef struct { int8_t sda, scl; uint8_t open; uint32_t hz; } i2c_bus_t;
static i2c_bus_t s_i2c[2];

static void i2c_free(int b) {
    i2c_deinit(I2C_INSTANCE(b));
    pin_release(s_i2c[b].sda);
    pin_release(s_i2c[b].scl);
    s_i2c[b].open = 0;
}

int32_t mg_i2c_open(int32_t sda, int32_t scl, int32_t hz) {
    HAL_GUARD();
    if (hz < 10000 || hz > 1000000 || !pin_ok(sda) || !pin_ok(scl) || sda % 2 || scl % 2 == 0)
        return -1;
    int b = (sda >> 1) & 1;
    if (((scl >> 1) & 1) != b) return -1;
    if (s_i2c[b].open) {
        if (s_i2c[b].sda != sda || s_i2c[b].scl != scl) return -1;
        i2c_free(b);
    }
    i2c_inst_t *i = I2C_INSTANCE(b);
    i2c_init(i, (uint)hz);
    gpio_pull_up((uint)sda);
    gpio_pull_up((uint)scl);
    gpio_set_function((uint)sda, GPIO_FUNC_I2C);
    gpio_set_function((uint)scl, GPIO_FUNC_I2C);
    s_i2c[b] = (i2c_bus_t){ (int8_t)sda, (int8_t)scl, 1, (uint32_t)hz };
    return b;
}

static uint8_t i2c_xfer(int32_t bus, int32_t addr, const uint8_t *w, int64_t nw, uint8_t *r, int64_t nr) {
    HAL_GUARD();
    if (bus < 0 || bus > 1 || !s_i2c[bus].open || addr < 0 || addr > 0x7F || nw < 0 || nr < 0)
        return 0;
    i2c_inst_t *i = I2C_INSTANCE(bus);
    /* 9 clocks a byte, the address too, twice over, plus 100 ms */
    uint64_t bits_us = (uint64_t)(nw + nr + 2) * 9 * 2 * 1000000u / s_i2c[bus].hz;
    uint limit = (uint)(100000u + (bits_us > 0x7FFFFFFF ? 0x7FFFFFFF : bits_us));
    int rc = 0, ok;
    uint8_t one;
    if (nw == 0 && nr == 0) {
        rc = i2c_read_timeout_us(i, (uint8_t)addr, &one, 1, false, limit);
        ok = rc == 1;
    } else {
        ok = 1;
        if (nw) { rc = i2c_write_timeout_us(i, (uint8_t)addr, w, (size_t)nw, nr > 0, limit); ok = rc == nw; }
        if (ok && nr) { rc = i2c_read_timeout_us(i, (uint8_t)addr, r, (size_t)nr, false, limit); ok = rc == nr; }
    }
    if (!ok) {
        i->restart_on_next = false;                        /* the next transfer starts afresh */
        if (rc == PICO_ERROR_TIMEOUT) i2c_init(i, s_i2c[bus].hz);   /* a stuck bus: reset */
    }
    return (uint8_t)ok;
}

uint8_t mg_i2c_write(int32_t bus, int32_t addr, mg_sl_u8 data) {
    return i2c_xfer(bus, addr, data.data, data.len, NULL, 0);
}
uint8_t mg_i2c_read(int32_t bus, int32_t addr, mg_sl_u8 out) {
    return i2c_xfer(bus, addr, NULL, 0, out.data, out.len);
}
uint8_t mg_i2c_write_read(int32_t bus, int32_t addr, mg_sl_u8 data, mg_sl_u8 out) {
    return i2c_xfer(bus, addr, data.data, data.len, out.data, out.len);
}
uint8_t mg_i2c_probe(int32_t bus, int32_t addr) { return i2c_xfer(bus, addr, NULL, 0, NULL, 0); }
void mg_i2c_close(int32_t bus) {
    HAL_GUARD();
    if (bus >= 0 && bus < 2 && s_i2c[bus].open) i2c_free(bus);
}

/* ======================================================================
   SPI: SPI0 and SPI1, masters. GPIO0-7 and 16-23 are SPI0's, 8-15 and 24-28
   SPI1's: SCK on 4k + 2, MOSI (TX) on 4k + 3, MISO (RX) on 4k. clk_peri
   (150 MHz) / 2 to / 65024: 75 MHz down to 2.3 kHz. 8-bit frames, MSB
   first, the chip select by software. miso == mosi reads back what the bus
   sends: the controller's loopback, the pin sending as usual.
   ====================================================================== */
typedef struct { int8_t sck, mosi, miso; uint8_t open, loop; uint32_t hz; } spi_bus_t;
static spi_bus_t s_spi[2];

static void spi_free(int b) {
    spi_deinit(SPI_INSTANCE(b));
    pin_release(s_spi[b].sck);
    pin_release(s_spi[b].mosi);
    if (!s_spi[b].loop) pin_release(s_spi[b].miso);
    s_spi[b].open = 0;
}

int32_t mg_spi_open(int32_t sck, int32_t mosi, int32_t miso, int32_t hz, int32_t mode) {
    HAL_GUARD();
    if (hz <= 0 || mode < 0 || mode > 3 || !pin_ok(sck) || sck % 4 != 2) return -1;
    if (mosi >= 0 && (!pin_ok(mosi) || mosi % 4 != 3)) return -1;
    int loop = mosi >= 0 && mosi == miso;
    if (miso >= 0 && !loop && (!pin_ok(miso) || miso % 4 != 0)) return -1;
    int b = (sck >> 3) & 1;
    if ((mosi >= 0 && ((mosi >> 3) & 1) != b) || (miso >= 0 && !loop && ((miso >> 3) & 1) != b))
        return -1;
    if (s_spi[b].open) {
        if (s_spi[b].sck != sck || s_spi[b].mosi != mosi || s_spi[b].miso != miso) return -1;
        spi_free(b);
    }
    uint64_t clk = clock_get_hz(clk_peri);
    if ((uint64_t)hz * 254 * 256 < clk) return -1;         /* below the slowest rate */
    spi_inst_t *x = SPI_INSTANCE(b);
    uint got = spi_init(x, (uint)hz);
    spi_set_format(x, 8, (mode & 2) ? SPI_CPOL_1 : SPI_CPOL_0, (mode & 1) ? SPI_CPHA_1 : SPI_CPHA_0,
                   SPI_MSB_FIRST);
    if (loop) hw_set_bits(&spi_get_hw(x)->cr1, SPI_SSPCR1_LBM_BITS);
    gpio_set_function((uint)sck, GPIO_FUNC_SPI);
    if (mosi >= 0) gpio_set_function((uint)mosi, GPIO_FUNC_SPI);
    if (miso >= 0 && !loop) { gpio_pull_up((uint)miso); gpio_set_function((uint)miso, GPIO_FUNC_SPI); }
    s_spi[b] = (spi_bus_t){ (int8_t)sck, (int8_t)mosi, (int8_t)miso, 1, (uint8_t)loop, got };
    return b;
}

static uint8_t spi_run(int32_t bus, int32_t cs, const uint8_t *tx, int64_t ntx,
                       uint8_t *rx, int64_t nrx, int64_t rx_at, int64_t n) {
    HAL_GUARD();
    if (bus < 0 || bus > 1 || !s_spi[bus].open || ntx < 0 || nrx < 0 || (cs >= 0 && !pin_ok(cs)))
        return 0;
    spi_hw_t *h = spi_get_hw(SPI_INSTANCE(bus));
    /* generous: 4x the bits' time, plus 10 ms */
    uint64_t limit = time_us_64() + (uint64_t)n * 8 * 4000000u / s_spi[bus].hz + 10000;
    int ok = 1;
    cs_level(cs, 0);
    int64_t sent = 0, got = 0;
    while (got < n) {
        if (sent < n && (h->sr & SPI_SSPSR_TNF_BITS) && sent - got < 8) {   /* stay inside the FIFOs */
            h->dr = sent < ntx ? tx[sent] : 0xFF;
            sent++;
        }
        if (h->sr & SPI_SSPSR_RNE_BITS) {
            uint8_t b = (uint8_t)h->dr;
            int64_t r = got - rx_at;
            if (r >= 0 && r < nrx) rx[r] = b;
            got++;
        }
        if (time_us_64() > limit) { ok = 0; break; }
    }
    while (h->sr & SPI_SSPSR_BSY_BITS) if (time_us_64() > limit) { ok = 0; break; }
    while (h->sr & SPI_SSPSR_RNE_BITS) (void)h->dr;        /* after a timeout */
    cs_level(cs, 1);
    return (uint8_t)ok;
}

uint8_t mg_spi_transfer(int32_t bus, int32_t cs, mg_sl_u8 tx, mg_sl_u8 rx) {
    return spi_run(bus, cs, tx.data, tx.len, rx.data, rx.len, 0, tx.len > rx.len ? tx.len : rx.len);
}
uint8_t mg_spi_write(int32_t bus, int32_t cs, mg_sl_u8 data) {
    return spi_run(bus, cs, data.data, data.len, NULL, 0, 0, data.len);
}
uint8_t mg_spi_write_read(int32_t bus, int32_t cs, mg_sl_u8 data, mg_sl_u8 out) {
    return spi_run(bus, cs, data.data, data.len, out.data, out.len, data.len, data.len + out.len);
}
void mg_spi_close(int32_t bus) {
    HAL_GUARD();
    if (bus >= 0 && bus < 2 && s_spi[bus].open) spi_free(bus);
}

/* ======================================================================
   I2S: two ports, each a PIO state machine running a program assembled
   here for its pins and width. bclk is the side-set pin, ws the `set` pin,
   dout the `out` pin and din the `in` pin; a direction the port doesn't
   have is nops. A bit takes 4 cycles: data changes as bclk falls, din is
   read as it rises. Y counts a slot's bits, N = bits - 2:
       0  left:  out pins,1  side 0 [1]
       1         in pins,1   side 1
       2         jmp y--,0   side 1
       3         set pins,1  side 0      ws high with the left slot's LSB
       4         out pins,1  side 0
       5         in pins,1   side 1
       6         set y,N     side 1
       7  right: out pins,1  side 0 [1]
       8         in pins,1   side 1
       9         jmp y--,7   side 1
       10        set pins,0  side 0      ws low with the right slot's LSB
       11        out pins,1  side 0
       12        in pins,1   side 1
       13 entry: set y,N     side 1      (wraps to 0)
   so each slot's MSB goes out a bit after ws changes: standard I2S. OSR
   and ISR shift left 32 bits at a time: a 16-bit frame is one word, left
   in the top half; a 32-bit frame two words, left first. The FIFOs never
   run dry or full, which would stop the clocks: two DMA channels each way
   take turns on two halves of about 10 ms, and DMA_IRQ_1 refills a half
   that has gone out from the port's ring (zeros when the ring is short),
   or empties a half that came in into the receive ring, which keeps the
   newest samples. Mono is done here: a sample goes out in both slots, and
   the left slot comes back. */
typedef struct { union { int16_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_i16;  /* Goose's sl_i16 */
typedef struct { union { int32_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_i32;  /* Goose's sl_i32 */

#define I2S_MAX 2
#define I2S_LEN 14
#define I2S_ENTRY 13
typedef struct {
    PIO pio; uint sm, offset;
    pio_program_t prog;
    uint16_t code[I2S_LEN];
    uint8_t open, bits, channels, wpf;      /* wpf: words a frame */
    int8_t bclk, ws, dout, din;
    int32_t rate;                           /* the rate made, Hz */
    uint32_t half;                          /* words a DMA half */
    int tx[2], rx[2];                       /* DMA channels; -1: none */
    uint32_t *txh[2], *rxh[2];              /* the halves */
    uint32_t *txr, *rxr, cap;               /* the rings: cap words, a power of two */
    volatile uint32_t txhead, txtail, rxhead, rxtail;   /* words, free-running */
    volatile uint32_t sent;                 /* halves the TX DMA has finished */
    void *mem;                              /* one allocation for all of the above */
} i2s_t;
static i2s_t s_i2s[I2S_MAX];
static uint8_t s_i2s_irq;

static i2s_t *i2s_at(int32_t port) {
    return port >= 0 && port < I2S_MAX && s_i2s[port].open ? &s_i2s[port] : NULL;
}

static void i2s_assemble(i2s_t *p) {
    uint16_t out = p->dout >= 0 ? (uint16_t)pio_encode_out(pio_pins, 1) : (uint16_t)pio_encode_nop();
    uint16_t in = p->din >= 0 ? (uint16_t)pio_encode_in(pio_pins, 1) : (uint16_t)pio_encode_nop();
    uint16_t lo = (uint16_t)pio_encode_sideset(1, 0), hi = (uint16_t)pio_encode_sideset(1, 1);
    uint16_t n = (uint16_t)pio_encode_set(pio_y, p->bits - 2u);
    uint16_t *c = p->code;
    c[0] = out | lo | (uint16_t)pio_encode_delay(1);
    c[1] = in | hi;
    c[2] = (uint16_t)pio_encode_jmp_y_dec(0) | hi;
    c[3] = (uint16_t)pio_encode_set(pio_pins, 1) | lo;
    c[4] = out | lo;
    c[5] = in | hi;
    c[6] = n | hi;
    c[7] = out | lo | (uint16_t)pio_encode_delay(1);
    c[8] = in | hi;
    c[9] = (uint16_t)pio_encode_jmp_y_dec(7) | hi;
    c[10] = (uint16_t)pio_encode_set(pio_pins, 0) | lo;
    c[11] = out | lo;
    c[12] = in | hi;
    c[13] = n | hi;
}

static void ring_get(const uint32_t *ring, uint32_t cap, uint32_t at, uint32_t *dst, uint32_t n) {
    uint32_t i = at & (cap - 1), first = cap - i < n ? cap - i : n;
    memcpy(dst, ring + i, first * 4u);
    memcpy(dst + first, ring, (n - first) * 4u);
}
static void ring_put(uint32_t *ring, uint32_t cap, uint32_t at, const uint32_t *src, uint32_t n) {
    uint32_t i = at & (cap - 1), first = cap - i < n ? cap - i : n;
    memcpy(ring + i, src, first * 4u);
    memcpy(ring, src + first, (n - first) * 4u);
}

static void i2s_dma_isr(void) {
    int any = 0;
    for (int n = 0; n < I2S_MAX; n++) {
        i2s_t *p = &s_i2s[n];
        if (!p->open) continue;
        for (int h = 0; h < 2; h++) {
            int c = p->tx[h];
            if (c >= 0 && dma_irqn_get_channel_status(1, (uint)c)) {
                dma_irqn_acknowledge_channel(1, (uint)c);
                uint32_t have = p->txhead - p->txtail, k = have < p->half ? have : p->half;
                ring_get(p->txr, p->cap, p->txtail, p->txh[h], k);
                memset(p->txh[h] + k, 0, (p->half - k) * 4u);
                p->txtail += k;
                dma_channel_set_read_addr((uint)c, p->txh[h], false);
                p->sent++;
                any = 1;
            }
            c = p->rx[h];
            if (c >= 0 && dma_irqn_get_channel_status(1, (uint)c)) {
                dma_irqn_acknowledge_channel(1, (uint)c);
                ring_put(p->rxr, p->cap, p->rxhead, p->rxh[h], p->half);
                p->rxhead += p->half;                   /* the reader drops what's overwritten */
                dma_channel_set_write_addr((uint)c, p->rxh[h], false);
                any = 1;
            }
        }
    }
    if (any) wake_waiters();
}

/* Two channels taking turns on the halves, each chained to the other. */
static void i2s_dma_pair(i2s_t *p, const int ch[2], uint32_t *const half[2], int tx) {
    for (int h = 0; h < 2; h++) {
        dma_channel_config c = dma_channel_get_default_config((uint)ch[h]);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, tx != 0);
        channel_config_set_write_increment(&c, tx == 0);
        channel_config_set_dreq(&c, pio_get_dreq(p->pio, p->sm, tx != 0));
        channel_config_set_chain_to(&c, (uint)ch[1 - h]);
        if (tx) dma_channel_configure((uint)ch[h], &c, &p->pio->txf[p->sm], half[h], p->half, false);
        else dma_channel_configure((uint)ch[h], &c, half[h], &p->pio->rxf[p->sm], p->half, false);
        dma_irqn_acknowledge_channel(1, (uint)ch[h]);
        dma_irqn_set_channel_enabled(1, (uint)ch[h], true);
    }
}

/* Its interrupts are already off. Each channel is paused and chained to
   itself first, so stopping one can't start the other (and RP2350-E5: an
   abort is only sure to finish on a channel that isn't enabled). */
static void i2s_dma_stop(const int ch[2]) {
    uint32_t mask = 0;
    for (int h = 0; h < 2; h++) {
        if (ch[h] < 0) continue;
        hw_write_masked(&dma_hw->ch[ch[h]].al1_ctrl, (uint32_t)ch[h] << DMA_CH0_CTRL_TRIG_CHAIN_TO_LSB,
                        DMA_CH0_CTRL_TRIG_CHAIN_TO_BITS | DMA_CH0_CTRL_TRIG_EN_BITS);
        mask |= 1u << ch[h];
    }
    if (!mask) return;
    dma_hw->abort = mask;
    for (int spins = 0; (dma_hw->abort & mask) && spins < 100000; spins++) tight_loop_contents();
    for (int h = 0; h < 2; h++) {
        if (ch[h] < 0) continue;
        dma_irqn_acknowledge_channel(1, (uint)ch[h]);
        dma_channel_unclaim((uint)ch[h]);
    }
}

static void i2s_free(int n) {
    i2s_t *p = &s_i2s[n];
    /* the handler skips a port that isn't open: its channels mustn't raise
       DMA_IRQ_1 after that, or nothing would acknowledge them */
    uint32_t irq = save_and_disable_interrupts();
    for (int h = 0; h < 2; h++) {
        if (p->tx[h] >= 0) dma_irqn_set_channel_enabled(1, (uint)p->tx[h], false);
        if (p->rx[h] >= 0) dma_irqn_set_channel_enabled(1, (uint)p->rx[h], false);
    }
    p->open = 0;
    restore_interrupts(irq);
    if (p->pio) pio_sm_set_enabled(p->pio, p->sm, false);
    i2s_dma_stop(p->tx);
    i2s_dma_stop(p->rx);
    if (p->pio) {
        pio_sm_clear_fifos(p->pio, p->sm);
        pio_remove_program_and_unclaim_sm(&p->prog, p->pio, p->sm, p->offset);
        pin_release(p->bclk);                           /* set up only once the SM was */
        pin_release(p->ws);
        pin_release(p->dout);
        if (p->din != p->dout) pin_release(p->din);
    }
    free(p->mem);
    *p = (i2s_t){ 0 };
}

static uint64_t i2s_frame_us(const i2s_t *p) { return 1000000u / (uint64_t)p->rate + 1; }

/* Until what was written has gone out on the pins, and a frame of zeros
   after it. The ring empties into a half; that half goes out two DMA turns
   later (the other half first), a half of zeros a turn after that, and the
   FIFO and OSR hold up to 5 words more. */
static void i2s_drain(i2s_t *p) {
    uint64_t fus = i2s_frame_us(p);
    uint64_t limit = time_us_64() + (uint64_t)(p->cap + 4 * p->half) / p->wpf * fus + 100000;
    while (p->txhead != p->txtail && time_us_64() < limit) {
        IRQ_WAIT(w);
        if (p->txhead == p->txtail) break;
        irq_sleep(&w);
    }
    uint32_t s0 = p->sent;
    while (p->sent - s0 < 3 && time_us_64() < limit) {
        IRQ_WAIT(w);
        if (p->sent - s0 >= 3) break;
        irq_sleep(&w);
    }
    pause_until(time_us_64() + 8 * fus + 1000);
}

void mg_i2s_close(int32_t port) {
    i2s_t *p = i2s_at(port);
    if (!p) return;
    if (p->dout >= 0) i2s_drain(p);                 /* no HAL lock across the waits */
    HAL_GUARD();
    if (p->open) i2s_free(port);
}

static uint32_t pow2_at_least(uint32_t v) {
    uint32_t c = 1;
    while (c < v) c <<= 1;
    return c;
}

int32_t mg_i2s_open(int32_t bclk, int32_t ws, int32_t dout, int32_t din, int32_t rate_hz,
                    int32_t bits, int32_t channels) {
    if (!pin_ok(bclk) || !pin_ok(ws) || bclk == ws || (dout < 0 && din < 0)) return -1;
    if (dout >= 0 && (!pin_ok(dout) || dout == bclk || dout == ws)) return -1;
    if (din >= 0 && (!pin_ok(din) || din == bclk || din == ws)) return -1;
    if (rate_hz <= 0 || (bits != 16 && bits != 32) || (channels != 1 && channels != 2)) return -1;
    uint64_t sys = clock_get_hz(clk_sys);
    uint64_t cycles = (uint64_t)rate_hz * 8u * (uint64_t)bits;      /* 4 a bit, 2 slots */
    uint64_t div256 = (sys * 256u + cycles / 2) / cycles;
    if (div256 < 256 || div256 > 0xFFFFFFu) return -1;
    for (int n = 0; n < I2S_MAX; n++)                   /* the same bclk: that port closes first */
        if (s_i2s[n].open && s_i2s[n].bclk == bclk) mg_i2s_close(n);
    HAL_GUARD();
    int n = 0;
    while (n < I2S_MAX && s_i2s[n].open) n++;
    if (n == I2S_MAX) return -1;
    i2s_t *p = &s_i2s[n];
    *p = (i2s_t){ .bclk = (int8_t)bclk, .ws = (int8_t)ws, .dout = (int8_t)dout, .din = (int8_t)din,
                  .bits = (uint8_t)bits, .channels = (uint8_t)channels, .wpf = (uint8_t)(bits / 16),
                  .tx = { -1, -1 }, .rx = { -1, -1 } };
    p->rate = (int32_t)((sys * 256u * 2 / (div256 * 8u * (uint64_t)bits) + 1) / 2);
    uint32_t hf = (uint32_t)(p->rate + 99) / 100;       /* about 10 ms a half */
    if (hf < 2) hf = 2;
    p->half = hf * p->wpf;
    uint32_t ring = (uint32_t)p->rate / 16u;            /* 62.5 ms, and two halves at least */
    if (ring < 2 * hf) ring = 2 * hf;
    p->cap = pow2_at_least(ring * p->wpf);
    size_t words = (dout >= 0 ? 2 * p->half + p->cap : 0) + (din >= 0 ? 2 * p->half + p->cap : 0);
    uint32_t *m = calloc(words, 4);
    if (!m) { *p = (i2s_t){ 0 }; return -1; }
    p->mem = m;
    if (dout >= 0) { p->txh[0] = m; p->txh[1] = m + p->half; p->txr = m + 2 * p->half; m += 2 * p->half + p->cap; }
    if (din >= 0) { p->rxh[0] = m; p->rxh[1] = m + p->half; p->rxr = m + 2 * p->half; }

    for (int h = 0; h < 2; h++) {
        if (dout >= 0) p->tx[h] = dma_claim_unused_channel(false);
        if (din >= 0) p->rx[h] = dma_claim_unused_channel(false);
        if ((dout >= 0 && p->tx[h] < 0) || (din >= 0 && p->rx[h] < 0)) { i2s_free(n); return -1; }
    }
    i2s_assemble(p);
    p->prog = (pio_program_t){ .instructions = p->code, .length = I2S_LEN, .origin = -1 };
    int lo = bclk < ws ? bclk : ws, hi = bclk > ws ? bclk : ws;
    if (dout >= 0) { if (dout < lo) lo = dout; if (dout > hi) hi = dout; }
    if (din >= 0) { if (din < lo) lo = din; if (din > hi) hi = din; }
    PIO pio; uint sm, offset;
    if (!pio_claim_free_sm_and_add_program_for_gpio_range(&p->prog, &pio, &sm, &offset,
                                                          (uint)lo, (uint)(hi - lo + 1), true)) {
        i2s_free(n);
        return -1;
    }
    p->pio = pio; p->sm = sm; p->offset = offset;

    uint32_t outs = (1u << bclk) | (1u << ws) | (dout >= 0 ? 1u << dout : 0);
    pio_sm_set_pins_with_mask(pio, sm, 0, outs);                /* ws low: the left slot first */
    pio_sm_set_pindirs_with_mask(pio, sm, outs, outs);
    pio_gpio_init(pio, (uint)bclk);
    pio_gpio_init(pio, (uint)ws);
    if (dout >= 0) pio_gpio_init(pio, (uint)dout);              /* input on too: dout == din reads it */
    if (din >= 0 && din != dout) mg_pin_input(din, 2);          /* pulled down, with erratum E9's care */

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + I2S_LEN - 1);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, (uint)bclk);
    sm_config_set_set_pins(&c, (uint)ws, 1);
    if (dout >= 0) sm_config_set_out_pins(&c, (uint)dout, 1);
    if (din >= 0) sm_config_set_in_pins(&c, (uint)din);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_in_shift(&c, false, true, 32);
    sm_config_set_clkdiv_int_frac8(&c, (uint32_t)(div256 >> 8), (uint8_t)(div256 & 0xFF));
    pio_sm_init(pio, sm, offset + I2S_ENTRY, &c);

    if (!s_i2s_irq) {
        irq_add_shared_handler(DMA_IRQ_1, i2s_dma_isr, PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
        irq_set_enabled(DMA_IRQ_1, true);
        s_i2s_irq = 1;
    }
    p->open = 1;
    if (dout >= 0) { i2s_dma_pair(p, p->tx, p->txh, 1); dma_channel_start((uint)p->tx[0]); }
    if (din >= 0) { i2s_dma_pair(p, p->rx, p->rxh, 0); dma_channel_start((uint)p->rx[0]); }
    pio_sm_set_enabled(pio, sm, true);                          /* the TX FIFO is full by now */
    return n;
}

int32_t mg_i2s_rate(int32_t port) {
    i2s_t *p = i2s_at(port);
    return p ? p->rate : -1;
}

/* Queues whole frames of 16- or 32-bit samples: samples taken, or -1. */
static int32_t i2s_put(int32_t port, const void *data, int64_t len, int bits, int32_t timeout_ms) {
    i2s_t *p = i2s_at(port);
    if (!p || p->dout < 0 || p->bits != bits || len < 0) return -1;
    const int16_t *s16 = data;
    const int32_t *s32 = data;
    int ch = p->channels, wpf = p->wpf;
    int64_t frames = len / ch, done = 0;
    uint64_t t0 = time_us_64();
    while (done < frames) {
        IRQ_WAIT(w);
        int64_t k;
        {
            HAL_GUARD();
            if (!p->open) return -1;
            k = (int64_t)((p->cap - (p->txhead - p->txtail)) / (uint32_t)wpf);
            if (k > frames - done) k = frames - done;
            uint32_t at = p->txhead, m = p->cap - 1;
            for (int64_t f = done; f < done + k; f++) {
                if (bits == 16) {
                    uint16_t l = (uint16_t)s16[f * ch], r = (uint16_t)s16[f * ch + ch - 1];
                    p->txr[at++ & m] = (uint32_t)l << 16 | r;
                } else {
                    p->txr[at++ & m] = (uint32_t)s32[f * ch];
                    p->txr[at++ & m] = (uint32_t)s32[f * ch + ch - 1];
                }
            }
            __dmb();
            p->txhead = at;
        }
        done += k;
        if (k) continue;
        if (timeout_ms >= 0 && time_us_64() - t0 >= (uint64_t)timeout_ms * 1000u) break;
        irq_sleep(&w);                                  /* a half gone out, or the 1 ms tick */
    }
    return (int32_t)(done * ch);
}

/* Whole frames of what came in: samples read, or -1. */
static int32_t i2s_get(int32_t port, void *out, int64_t len, int bits, int32_t timeout_ms) {
    i2s_t *p = i2s_at(port);
    if (!p || p->din < 0 || p->bits != bits || len < 0) return -1;
    int16_t *o16 = out;
    int32_t *o32 = out;
    int ch = p->channels, wpf = p->wpf;
    int64_t frames = len / ch, done = 0;
    uint64_t t0 = time_us_64();
    while (done < frames) {
        IRQ_WAIT(w);
        int64_t k;
        {
            HAL_GUARD();
            if (!p->open) return -1;
            /* a short critical section: the interrupt may overwrite the oldest */
            uint32_t irq = save_and_disable_interrupts();
            if (p->rxhead - p->rxtail > p->cap) p->rxtail = p->rxhead - p->cap;
            k = (int64_t)((p->rxhead - p->rxtail) / (uint32_t)wpf);
            if (k > frames - done) k = frames - done;
            if (k > 128) k = 128;
            uint32_t at = p->rxtail, m = p->cap - 1;
            for (int64_t f = done; f < done + k; f++) {
                if (bits == 16) {
                    uint32_t v = p->rxr[at++ & m];
                    o16[f * ch] = (int16_t)(v >> 16);
                    if (ch == 2) o16[f * ch + 1] = (int16_t)(v & 0xFFFF);
                } else {
                    o32[f * ch] = (int32_t)p->rxr[at++ & m];
                    uint32_t r = p->rxr[at++ & m];
                    if (ch == 2) o32[f * ch + 1] = (int32_t)r;
                }
            }
            p->rxtail = at;
            restore_interrupts(irq);
        }
        done += k;
        if (k) continue;
        if (timeout_ms == 0 || (timeout_ms > 0 && time_us_64() - t0 >= (uint64_t)timeout_ms * 1000u)) break;
        irq_sleep(&w);
    }
    return (int32_t)(done * ch);
}

int32_t mg_i2s_write(int32_t port, mg_sl_i16 samples, int32_t timeout_ms) {
    return i2s_put(port, samples.data, samples.len, 16, timeout_ms);
}
int32_t mg_i2s_write32(int32_t port, mg_sl_i32 samples, int32_t timeout_ms) {
    return i2s_put(port, samples.data, samples.len, 32, timeout_ms);
}
int32_t mg_i2s_read(int32_t port, mg_sl_i16 out, int32_t timeout_ms) {
    return i2s_get(port, out.data, out.len, 16, timeout_ms);
}
int32_t mg_i2s_read32(int32_t port, mg_sl_i32 out, int32_t timeout_ms) {
    return i2s_get(port, out.data, out.len, 32, timeout_ms);
}

/* ======================================================================
   CAN: the RP2350 has no CAN controller.
   ====================================================================== */
int32_t mg_can_open(int32_t tx, int32_t rx, int32_t bitrate, int32_t mode) {
    (void)tx; (void)rx; (void)bitrate; (void)mode;
    return -1;
}
uint8_t mg_can_send(int32_t bus, int32_t id, mg_sl_u8 data, int32_t flags, int32_t timeout_ms) {
    (void)bus; (void)id; (void)data; (void)flags; (void)timeout_ms;
    return 0;
}
int32_t mg_can_receive(int32_t bus, mg_sl_u8 out, int32_t timeout_ms) {
    (void)bus; (void)out; (void)timeout_ms;
    return -1;
}
int32_t mg_can_last_id(int32_t bus) { (void)bus; return -1; }
int32_t mg_can_last_flags(int32_t bus) { (void)bus; return -1; }
int32_t mg_can_available(int32_t bus) { (void)bus; return -1; }
int64_t mg_can_dropped(int32_t bus) { (void)bus; return -1; }
uint8_t mg_can_filter(int32_t bus, int32_t id, int32_t mask, int32_t flags) {
    (void)bus; (void)id; (void)mask; (void)flags;
    return 0;
}
int32_t mg_can_state(int32_t bus) { (void)bus; return -1; }
int32_t mg_can_tx_errors(int32_t bus) { (void)bus; return -1; }
int32_t mg_can_rx_errors(int32_t bus) { (void)bus; return -1; }
uint8_t mg_can_recover(int32_t bus) { (void)bus; return 0; }
void mg_can_close(int32_t bus) { (void)bus; }

/* ======================================================================
   Interrupts: pin edges and timers, as events (mg_h7.c's queue)
   Any header pin can interrupt, in any mode, so an output or PWM pin
   watches itself. The edges latch in IO_BANK0's INTR, and one handler
   takes them all. Timers are repeating alarms in the SDK's default alarm
   pool, on core 0's timer interrupt. A pin that edges more than
   EV_STORM_EDGES times in EV_STORM_US (1 MHz) stops its own watch and
   queues an event of level -1.
   ====================================================================== */
#define EV_KEEP 255             /* events the queue holds */
#define EV_QUEUE (EV_KEEP + 17) /* the ring: 16 more for watches the guard stops */
#define EV_TIMERS 4
#define EV_TIMER_BASE 1000
#define EV_STORM_US 10000
#define EV_STORM_EDGES 10000
#define EV_PINS 30
typedef struct { int64_t us; int16_t src; int8_t level; } ev_t;
typedef struct { int64_t count, last_us, win_us; uint32_t win_n, debounce_us; uint8_t edges; } watch_t;
static ev_t s_ev[EV_QUEUE];
static volatile uint32_t s_ev_head, s_ev_tail;
static volatile int64_t s_ev_dropped;
static watch_t s_watch[EV_PINS];
static volatile uint32_t s_watched;     /* pins with a watch on */
static ev_t s_ev_last;
static uint8_t s_gpio_irq_on;

static void ev_push(int src, int level, int64_t us) {        /* from an ISR */
    uint32_t used = (s_ev_head + EV_QUEUE - s_ev_tail) % EV_QUEUE;
    if (used >= (level < 0 ? EV_QUEUE - 1 : EV_KEEP)) { s_ev_dropped++; return; }
    s_ev[s_ev_head] = (ev_t){ us, (int16_t)src, (int8_t)level };
    s_ev_head = (s_ev_head + 1) % EV_QUEUE;
}

/* Drops a source's queued events, keeping the rest in order. Interrupts off. */
static void ev_purge(int src) {
    uint32_t w = s_ev_tail;
    for (uint32_t r = s_ev_tail; r != s_ev_head; r = (r + 1) % EV_QUEUE)
        if (s_ev[r].src != src) { s_ev[w] = s_ev[r]; w = (w + 1) % EV_QUEUE; }
    s_ev_head = w;
}

#define EDGES (GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE)

static void gpio_isr(void) {
    io_bank0_irq_ctrl_hw_t *ic = &io_bank0_hw->proc0_irq_ctrl;
    int64_t us = (int64_t)time_us_64();
    int any = 0;
    for (uint32_t word = 0; word < 4; word++) {
        uint32_t st = ic->ints[word];
        if (!st) continue;
        uint32_t mine = 0;
        for (uint32_t k = 0; k < 8; k++)
            if (s_watched >> (word * 8 + k) & 1) mine |= (uint32_t)EDGES << (4 * k);
        st &= mine;
        if (!st) continue;
        io_bank0_hw->intr[word] = st;                       /* edges are cleared by writing 1s */
        any = 1;
        for (uint32_t k = 0; k < 8; k++) {
            uint32_t e = (st >> (4 * k)) & EDGES;
            if (!e) continue;
            int pin = (int)(word * 8 + k);
            watch_t *w = &s_watch[pin];
            if (!w->edges) continue;
            if (us - w->win_us >= EV_STORM_US) { w->win_us = us; w->win_n = 0; }
            if (++w->win_n > EV_STORM_EDGES) {               /* too fast: stop */
                gpio_set_irq_enabled((uint)pin, EDGES, false);
                s_watched &= ~(1u << pin);
                w->edges = 0;
                ev_push(pin, -1, us);
                continue;
            }
            if (w->debounce_us && us - w->last_us < w->debounce_us) continue;
            w->last_us = us;
            w->count++;
            /* the edge says the level, unless both latched since the last look */
            int level = e == GPIO_IRQ_EDGE_RISE ? 1 : e == GPIO_IRQ_EDGE_FALL ? 0 : (int)gpio_get((uint)pin);
            if (!(w->edges & 4)) ev_push(pin, level, us);
        }
    }
    if (any) wake_waiters();
}

uint8_t mg_pin_watch(int32_t pin, int32_t edges, int32_t debounce_us) {
    HAL_GUARD();
    if (!pin_ok(pin) || edges < 0 || edges > 7 || debounce_us < 0) return 0;
    if (!s_gpio_irq_on) {
        uint32_t mask = 0;
        for (int p = 0; p < EV_PINS; p++) if (pin_ok(p)) mask |= 1u << p;
        gpio_add_raw_irq_handler_masked(mask, gpio_isr);   /* shared: the WiFi chip's pins aren't ours */
        irq_set_enabled(IO_IRQ_BANK0, true);
        s_gpio_irq_on = 1;
    }
    gpio_set_irq_enabled((uint)pin, EDGES, false);
    uint32_t k = save_and_disable_interrupts();
    s_watched &= ~(1u << pin);
    if (edges & 3) s_watch[pin] = (watch_t){ .last_us = INT64_MIN / 2, .win_us = INT64_MIN / 2,
                                             .debounce_us = (uint32_t)debounce_us, .edges = (uint8_t)edges };
    else s_watch[pin].edges = 0;                                      /* 0: stop; the count stays */
    ev_purge(pin);
    restore_interrupts(k);
    if (!(edges & 3)) return 1;
    gpio_acknowledge_irq((uint)pin, EDGES);                           /* edges from before */
    s_watched |= 1u << pin;
    gpio_set_irq_enabled((uint)pin, (edges & 1 ? GPIO_IRQ_EDGE_RISE : 0) | (edges & 2 ? GPIO_IRQ_EDGE_FALL : 0),
                         true);
    return 1;
}

int64_t mg_pin_count(int32_t pin) {
    if (!pin_ok(pin)) return -1;
    uint32_t k = save_and_disable_interrupts();
    int64_t n = s_watch[pin].count;
    restore_interrupts(k);
    return n;
}

static repeating_timer_t s_rt[EV_TIMERS];
static uint8_t s_rt_on[EV_TIMERS];

static bool timer_tick(repeating_timer_t *rt) {
    ev_push(EV_TIMER_BASE + (int)(intptr_t)rt->user_data, 1, (int64_t)time_us_64());
    wake_waiters();
    return true;
}

int32_t mg_timer_every(int32_t period_us) {
    HAL_GUARD();
    if (period_us < 100) return -1;                        /* the same floor as the other boards */
    for (int k = 0; k < EV_TIMERS; k++) {
        if (s_rt_on[k]) continue;
        /* negative: every period_us from the last start, not from the last end */
        if (!add_repeating_timer_us(-(int64_t)period_us, timer_tick, (void *)(intptr_t)k, &s_rt[k]))
            return -1;
        s_rt_on[k] = 1;
        return EV_TIMER_BASE + k;
    }
    return -1;
}

void mg_timer_stop(int32_t id) {
    HAL_GUARD();
    int k = id - EV_TIMER_BASE;
    if (k < 0 || k >= EV_TIMERS || !s_rt_on[k]) return;
    cancel_repeating_timer(&s_rt[k]);
    s_rt_on[k] = 0;
    uint32_t m = save_and_disable_interrupts();
    ev_purge(EV_TIMER_BASE + k);
    restore_interrupts(m);
}

int32_t mg_event_wait(int32_t timeout_ms) {
    uint64_t t0 = time_us_64();
    for (;;) {
        IRQ_WAIT(w);
        {
            HAL_GUARD();
            uint32_t k = save_and_disable_interrupts();
            int have = s_ev_tail != s_ev_head;
            if (have) {
                s_ev_last = s_ev[s_ev_tail];
                s_ev_tail = (s_ev_tail + 1) % EV_QUEUE;
            }
            restore_interrupts(k);
            if (have) return s_ev_last.src;
        }
        if (timeout_ms >= 0 && time_us_64() - t0 >= (uint64_t)timeout_ms * 1000u) return -1;
        irq_sleep(&w);                                     /* an event, or the 1 ms tick */
    }
}

int64_t mg_event_us(void) { return s_ev_last.us; }
int32_t mg_event_level(void) { return s_ev_last.level; }
int32_t mg_event_pending(void) { return (int32_t)((s_ev_head + EV_QUEUE - s_ev_tail) % EV_QUEUE); }
int64_t mg_event_dropped(void) {
    uint32_t k = save_and_disable_interrupts();
    int64_t n = s_ev_dropped;
    restore_interrupts(k);
    return n;
}

/* ======================================================================
   Sensors and system
   ====================================================================== */
uint32_t mg_random(void) { return get_rand_32(); }
int32_t mg_free_heap(void) {
    extern char __StackLimit, __bss_end__;
    struct mallinfo mi = mallinfo();
    return (int32_t)((&__StackLimit - &__bss_end__) - (ptrdiff_t)mi.uordblks);
}
int32_t mg_cpu_mhz(void) { return (int32_t)(clock_get_hz(clk_sys) / 1000000u); }
int32_t mg_core_id(void) { return (int32_t)get_core_num(); }
/* Not on this board yet. task_priority() returns the level it set, and here
   that is always 0: every thread stays at GOOSE_PRIO. stack_report() says
   so, and --stack-report stops the build (core.py looks for the switch a
   port reads when it measures stacks, and this one has none). The H7's are
   the ones to follow (mg_h7.c). */
int32_t mg_task_priority(int32_t up) { (void)up; return 0; }
void mg_stack_report(void) {
    printf("[microgoose] stack report: this board doesn't measure its stacks yet\n");
    fflush(stdout);
}
