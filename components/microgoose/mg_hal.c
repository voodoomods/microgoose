// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose HAL: the hardware Goose programs reach through `extern fn`.
   Kept to plain scalar signatures so they cross the Goose/C boundary as-is. */
#include <string.h>
#include <sys/lock.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"
#include "freertos/idf_additions.h"
#include "hal/gpio_ll.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "driver/rmt_tx.h"
#include "driver/ledc.h"
#if !SOC_LEDC_SUPPORT_FADE_STOP
#include "soc/ledc_struct.h"
#endif
#include "soc/soc_caps.h"
#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#if SOC_DAC_SUPPORTED
#include "driver/dac_oneshot.h"
#include "soc/dac_channel.h"
#endif
#include "driver/uart.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "soc/spi_periph.h"
#include "driver/i2s_std.h"
#if CONFIG_IDF_TARGET_ESP32
#include "hal/i2s_ll.h"             /* the TX DMA's EOF mode (see I2S) */
#endif
#include "hal/i2s_hal.h"
#include "esp_clk_tree.h"
#include "esp_rom_gpio.h"
#include "esp_private/esp_gpio_reserve.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "microgoose.h"

static const char *TAG = "mg_hal";

/* ---- time ---------------------------------------------------------------- */
/* Never shorter than asked. vTaskDelay(n) counts the tick already under way
   as its first, so by itself it returns up to a tick before n ms have
   passed. Here it blocks for the whole ticks, so other tasks run, and what
   is left of the wait, always under a tick, is waited out on the clock
   micros() reads. */
void mg_delay_ms(int32_t ms) {
    if (ms <= 0) { taskYIELD(); return; }
    const int64_t tick_us = portTICK_PERIOD_MS * 1000;
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    TickType_t ticks = pdMS_TO_TICKS(ms);
    for (;;) {
        if (ticks) vTaskDelay(ticks);
        int64_t left = end - esp_timer_get_time();
        if (left <= 0) return;
        ticks = (TickType_t)(left / tick_us);
    }
}
int64_t mg_millis(void) { return esp_timer_get_time() / 1000; }
int64_t mg_micros(void) { return esp_timer_get_time(); }
void mg_yield(void) { taskYIELD(); }

/* ---- GPIO ---------------------------------------------------------------- */
void mg_pin_output(int32_t pin) {
    gpio_reset_pin((gpio_num_t)pin);
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT_OUTPUT);
}
void mg_pin_input(int32_t pin, int32_t pull) {
    gpio_reset_pin((gpio_num_t)pin);
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode((gpio_num_t)pin, pull == 1 ? GPIO_PULLUP_ONLY
                                      : pull == 2 ? GPIO_PULLDOWN_ONLY : GPIO_FLOATING);
}
void mg_pin_write(int32_t pin, int32_t level) { gpio_set_level((gpio_num_t)pin, level ? 1 : 0); }
int32_t mg_pin_read(int32_t pin) { return gpio_get_level((gpio_num_t)pin); }

/* ---- LED strips (WS2812 and the like) via RMT ----------------------------
   A TX channel and a bytes encoder per strip, all at 20 MHz (50 ns ticks;
   channels in a group share a clock, so one resolution suits them all). The
   S3's first strip takes its DMA channel, which no interrupt has to refill,
   and the others a channel with one memory block each, so its 4 TX channels
   make 4 strips. The ESP32 has 8 channels, so a strip takes two blocks (one
   when they run out). An interrupt refills them as the bits go out, every
   half block: 24 bits on the S3, 64 on the ESP32. rgb_init's LED is a strip
   too. */
#define LEDS_MAX 4
#define LEDS_RES_HZ 20000000
typedef struct {
    rmt_channel_handle_t ch;
    rmt_encoder_handle_t enc;
    uint8_t *buf;
    int32_t count, pin, reset_us;
    int32_t t0h, t1h, bit;           /* in ticks */
    int64_t ready_us;                /* the reset time is over */
} strip_t;
static strip_t s_strip[LEDS_MAX];
static _lock_t s_leds_lock;
static int s_rgb = -1;

static int32_t ns_ticks(int32_t ns) { return (int32_t)(((int64_t)ns * (LEDS_RES_HZ / 1000000) + 500) / 1000); }
static int near10(int32_t ticks, int32_t ns) {
    int64_t got = (int64_t)ticks * 1000 / (LEDS_RES_HZ / 1000000), d = got - ns;
    return (d < 0 ? -d : d) * 10 <= ns;
}
static int leds_times_ok(int32_t t0h, int32_t t1h, int32_t bit, int32_t reset_us) {
    return t0h >= 100 && t1h - t0h >= 100 && bit - t1h >= 100 && bit <= 1000000
        && reset_us >= 0 && reset_us <= 1000000;
}
static rmt_bytes_encoder_config_t leds_symbols(const strip_t *s) {
    return (rmt_bytes_encoder_config_t){
        .bit0 = { .level0 = 1, .duration0 = (uint16_t)s->t0h, .level1 = 0, .duration1 = (uint16_t)(s->bit - s->t0h) },
        .bit1 = { .level0 = 1, .duration0 = (uint16_t)s->t1h, .level1 = 0, .duration1 = (uint16_t)(s->bit - s->t1h) },
        .flags.msb_first = 1,
    };
}
static strip_t *strip_at(int32_t n) {
    return n >= 0 && n < LEDS_MAX && s_strip[n].ch ? &s_strip[n] : NULL;
}

static void strip_free(strip_t *s) {
    rmt_disable(s->ch);
    rmt_del_channel(s->ch);
    rmt_del_encoder(s->enc);
    free(s->buf);
    int32_t pin = s->pin;
    *s = (strip_t){ 0 };
    mg_pin_write(pin, 0);
    mg_pin_output(pin);
}

int32_t mg_leds_open(int32_t pin, int32_t count) {
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin) || count < 1 || count > 65535) return -1;
    _lock_acquire(&s_leds_lock);
    int32_t got = -1;
    for (int n = 0; n < LEDS_MAX; n++)                  /* the same pin again: open it anew */
        if (s_strip[n].ch && s_strip[n].pin == pin) { strip_free(&s_strip[n]); if (s_rgb == n) s_rgb = -1; }
    for (int n = 0; n < LEDS_MAX && got < 0; n++) {
        strip_t *s = &s_strip[n];
        if (s->ch) continue;
        s->buf = calloc((size_t)count, 3);
        if (!s->buf) break;
        static const struct { uint8_t dma; uint16_t symbols; } k_try[] = {
#if SOC_RMT_SUPPORT_DMA
            { 1, 1024 },
#else
            { 0, 2 * SOC_RMT_MEM_WORDS_PER_CHANNEL },
#endif
            { 0, SOC_RMT_MEM_WORDS_PER_CHANNEL },
        };
        for (unsigned k = 0; k < sizeof k_try / sizeof k_try[0] && !s->ch; k++) {
            rmt_tx_channel_config_t c = {
                .gpio_num = (gpio_num_t)pin, .clk_src = RMT_CLK_SRC_DEFAULT,
                .resolution_hz = LEDS_RES_HZ, .mem_block_symbols = k_try[k].symbols,
                .trans_queue_depth = 1, .flags.with_dma = k_try[k].dma,
            };
            if (rmt_new_tx_channel(&c, &s->ch) != ESP_OK) s->ch = NULL;
        }
        s->t0h = ns_ticks(350); s->t1h = ns_ticks(700); s->bit = ns_ticks(1250);
        s->reset_us = 300;
        rmt_bytes_encoder_config_t bc = leds_symbols(s);
        if (s->ch && rmt_new_bytes_encoder(&bc, &s->enc) == ESP_OK && rmt_enable(s->ch) == ESP_OK) {
            s->count = count;
            s->pin = pin;
            s->ready_us = 0;
            got = n;
        } else {
            if (s->ch) rmt_del_channel(s->ch);
            if (s->enc) rmt_del_encoder(s->enc);
            free(s->buf);
            *s = (strip_t){ 0 };
            break;
        }
    }
    _lock_release(&s_leds_lock);
    if (got < 0) ESP_LOGE(TAG, "leds_open(%d): no RMT channel or memory", (int)pin);
    return got;
}

static uint8_t byte_of(int32_t v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

uint8_t mg_leds_set(int32_t strip, int32_t i, int32_t r, int32_t g, int32_t b) {
    _lock_acquire(&s_leds_lock);
    strip_t *s = strip_at(strip);
    uint8_t ok = s && i >= 0 && i < s->count;
    if (ok) {
        uint8_t *p = s->buf + 3 * i;
        p[0] = byte_of(g); p[1] = byte_of(r); p[2] = byte_of(b);
    }
    _lock_release(&s_leds_lock);
    return ok;
}

static uint8_t leds_send(strip_t *s, const uint8_t *data, size_t len) {
    for (int64_t left; (left = s->ready_us - esp_timer_get_time()) > 0;) {
        if (left > 2000) mg_delay_ms((int32_t)(left / 1000 - 1));
        else esp_rom_delay_us((uint32_t)left);
    }
    if (!len) { s->ready_us = esp_timer_get_time() + s->reset_us; return 1; }
    rmt_transmit_config_t tc = { .loop_count = 0 };
    uint64_t ms = (uint64_t)len * 8 * (uint64_t)s->bit / (LEDS_RES_HZ / 1000) + 100;
    uint8_t ok = rmt_transmit(s->ch, s->enc, data, len, &tc) == ESP_OK
              && rmt_tx_wait_all_done(s->ch, ms > 0x7FFFFFFF ? -1 : (int)ms) == ESP_OK;
    s->ready_us = esp_timer_get_time() + s->reset_us;
    return ok;
}

uint8_t mg_leds_show(int32_t strip) {
    _lock_acquire(&s_leds_lock);
    strip_t *s = strip_at(strip);
    uint8_t ok = s ? leds_send(s, s->buf, 3 * (size_t)s->count) : 0;
    _lock_release(&s_leds_lock);
    return ok;
}

uint8_t mg_leds_write(int32_t strip, mg_sl_u8 data) {
    if (data.len < 0) return 0;
    _lock_acquire(&s_leds_lock);
    strip_t *s = strip_at(strip);
    uint8_t ok = s ? leds_send(s, data.data, (size_t)data.len) : 0;
    _lock_release(&s_leds_lock);
    return ok;
}

uint8_t mg_leds_timing(int32_t strip, int32_t t0h_ns, int32_t t1h_ns, int32_t bit_ns, int32_t reset_us) {
    if (!leds_times_ok(t0h_ns, t1h_ns, bit_ns, reset_us)) return 0;
    int32_t t0h = ns_ticks(t0h_ns), t1h = ns_ticks(t1h_ns), bit = ns_ticks(bit_ns);
    if (!near10(t0h, t0h_ns) || !near10(t1h, t1h_ns) || !near10(bit, bit_ns)
        || t0h < 1 || t1h <= t0h || bit <= t1h) return 0;
    _lock_acquire(&s_leds_lock);
    strip_t *s = strip_at(strip);
    uint8_t ok = 0;
    if (s) {
        strip_t was = *s;
        s->t0h = t0h; s->t1h = t1h; s->bit = bit; s->reset_us = reset_us;
        rmt_bytes_encoder_config_t bc = leds_symbols(s);
        ok = rmt_bytes_encoder_update_config(s->enc, &bc) == ESP_OK;
        if (!ok) *s = was;
    }
    _lock_release(&s_leds_lock);
    return ok;
}

void mg_leds_close(int32_t strip) {
    _lock_acquire(&s_leds_lock);
    strip_t *s = strip_at(strip);
    if (s) {
        strip_free(s);
        if (s_rgb == strip) s_rgb = -1;
    }
    _lock_release(&s_leds_lock);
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

/* ---- ADC -----------------------------------------------------------------
   One-shot reads on both units. Each pin keeps the range (attenuation) it
   was given, full scale until adc_range() narrows it, and each unit and
   range has its own calibration. On the classic ESP32, ADC2 is WiFi's while
   WiFi runs: reads there fail (-1). */
#define ADC_MAX ((1 << SOC_ADC_RTC_MAX_BITWIDTH) - 1)
#if CONFIG_IDF_TARGET_ESP32
static const int32_t k_adc_top_mv[4] = { 950, 1250, 1750, 2450 };   /* 0, 2.5, 6, 12 dB */
#else
static const int32_t k_adc_top_mv[4] = { 950, 1250, 1750, 3100 };
#endif
static _lock_t s_adc_lock;
static adc_oneshot_unit_handle_t s_adc[SOC_ADC_PERIPH_NUM];
static adc_cali_handle_t s_cali[SOC_ADC_PERIPH_NUM][4];
static uint8_t s_cali_tried[SOC_ADC_PERIPH_NUM][4];
static uint8_t s_atten[SOC_ADC_PERIPH_NUM][SOC_ADC_MAX_CHANNEL_NUM];   /* attenuation + 1 */

typedef struct { adc_unit_t unit; adc_channel_t chan; } adc_pin_t;

static int adc_configure(adc_pin_t p, adc_atten_t atten) {
    adc_oneshot_chan_cfg_t cfg = { .atten = atten, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_oneshot_config_channel(s_adc[p.unit], p.chan, &cfg) != ESP_OK) return 0;
    s_atten[p.unit][p.chan] = (uint8_t)(atten + 1);
    return 1;
}

/* Call with s_adc_lock held. False when the pin has no ADC. */
static int adc_pin(int32_t pin, adc_pin_t *p) {
    if (!GPIO_IS_VALID_GPIO(pin)) return 0;       /* ESP-IDF would log an error */
    if (adc_oneshot_io_to_channel(pin, &p->unit, &p->chan) != ESP_OK) return 0;
    if (!s_adc[p->unit]) {
        adc_oneshot_unit_init_cfg_t uc = { .unit_id = p->unit };
        if (adc_oneshot_new_unit(&uc, &s_adc[p->unit]) != ESP_OK) return 0;
    }
    return s_atten[p->unit][p->chan] || adc_configure(*p, ADC_ATTEN_DB_12);
}

static adc_cali_handle_t adc_cali(adc_pin_t p) {
    int a = s_atten[p.unit][p.chan] - 1;
    if (!s_cali_tried[p.unit][a]) {
        s_cali_tried[p.unit][a] = 1;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED          /* S3, C3, C6, ... */
        adc_cali_curve_fitting_config_t cc = { .unit_id = p.unit, .atten = (adc_atten_t)a,
                                               .bitwidth = ADC_BITWIDTH_DEFAULT };
        adc_cali_create_scheme_curve_fitting(&cc, &s_cali[p.unit][a]);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED         /* classic ESP32 */
        adc_cali_line_fitting_config_t lc = { .unit_id = p.unit, .atten = (adc_atten_t)a,
                                              .bitwidth = ADC_BITWIDTH_DEFAULT };
        adc_cali_create_scheme_line_fitting(&lc, &s_cali[p.unit][a]);
#endif
    }
    return s_cali[p.unit][a];
}

/* Raw to mV with the pin's calibration; uncalibrated chips scale linearly. */
static int32_t adc_mv(adc_pin_t p, int raw) {
    int mv;
    adc_cali_handle_t c = adc_cali(p);
    if (c && adc_cali_raw_to_voltage(c, raw, &mv) == ESP_OK) return mv;
    return (int32_t)((int64_t)raw * k_adc_top_mv[s_atten[p.unit][p.chan] - 1] / ADC_MAX);
}

int32_t mg_adc_read_raw(int32_t pin) {
    adc_pin_t p;
    int raw = -1;
    _lock_acquire(&s_adc_lock);
    if (!adc_pin(pin, &p) || adc_oneshot_read(s_adc[p.unit], p.chan, &raw) != ESP_OK) raw = -1;
    _lock_release(&s_adc_lock);
    return raw;
}

int32_t mg_adc_read_mv(int32_t pin) {
    adc_pin_t p;
    int raw;
    int32_t mv = -1;
    _lock_acquire(&s_adc_lock);
    if (adc_pin(pin, &p) && adc_oneshot_read(s_adc[p.unit], p.chan, &raw) == ESP_OK)
        mv = adc_mv(p, raw);
    _lock_release(&s_adc_lock);
    return mv;
}

int32_t mg_adc_to_mv(int32_t pin, int32_t raw) {
    adc_pin_t p;
    int32_t mv = -1;
    if (raw < 0 || raw > ADC_MAX) return -1;
    _lock_acquire(&s_adc_lock);
    if (adc_pin(pin, &p)) mv = adc_mv(p, (int)raw);
    _lock_release(&s_adc_lock);
    return mv;
}

int32_t mg_adc_bits(void) { return SOC_ADC_RTC_MAX_BITWIDTH; }

int32_t mg_adc_range(int32_t pin, int32_t max_mv) {
    adc_pin_t p;
    int a = 0;
    while (a < 3 && k_adc_top_mv[a] < max_mv) a++;
    _lock_acquire(&s_adc_lock);
    int ok = adc_pin(pin, &p) && adc_configure(p, (adc_atten_t)a);
    _lock_release(&s_adc_lock);
    return ok ? k_adc_top_mv[a] : -1;
}

int32_t mg_adc_capture(int32_t pin, int32_t rate_hz, mg_sl_u16 out) {
    adc_pin_t p;
    if (rate_hz <= 0 || out.len <= 0) return -1;
    int32_t got = -1;
    _lock_acquire(&s_adc_lock);
    if (adc_pin(pin, &p)) {
        int64_t t0 = esp_timer_get_time(), last = t0;
        int64_t k;
        for (k = 0; k < out.len; k++) {
            int64_t due = t0 + k * 1000000 / rate_hz, now;
            while ((now = esp_timer_get_time()) < due) {
                if (due - now > 2000) vTaskDelay(1);     /* slow rates let other tasks run */
            }
            int raw;
            if (adc_oneshot_read(s_adc[p.unit], p.chan, &raw) != ESP_OK) break;
            out.data[k] = (uint16_t)raw;
            last = now;
        }
        if (k == out.len)
            got = k < 2 || last == t0 ? rate_hz
                : (int32_t)(((k - 1) * 1000000 + (last - t0) / 2) / (last - t0));
    }
    _lock_release(&s_adc_lock);
    return got;
}

/* ---- DAC (classic ESP32: GPIO25 and GPIO26, 8 bits; the S3 has none) ------ */
#if SOC_DAC_SUPPORTED
static dac_oneshot_handle_t s_dac[2];
static _lock_t s_dac_lock;

static int dac_chan(int32_t pin) {
    return pin == DAC_CHAN0_GPIO_NUM ? 0 : pin == DAC_CHAN1_GPIO_NUM ? 1 : -1;
}
int32_t mg_dac_bits(void) { return 8; }
uint8_t mg_dac_write(int32_t pin, int32_t value) {
    int c = dac_chan(pin);
    if (c < 0) return 0;
    value = value < 0 ? 0 : value > 255 ? 255 : value;
    _lock_acquire(&s_dac_lock);
    if (!s_dac[c]) {
        dac_oneshot_config_t cfg = { .chan_id = (dac_channel_t)c };
        if (dac_oneshot_new_channel(&cfg, &s_dac[c]) != ESP_OK) s_dac[c] = NULL;
    }
    int ok = s_dac[c] && dac_oneshot_output_voltage(s_dac[c], (uint8_t)value) == ESP_OK;
    _lock_release(&s_dac_lock);
    return (uint8_t)ok;
}
uint8_t mg_dac_write_mv(int32_t pin, int32_t mv) {
    return mg_dac_write(pin, (int32_t)(((int64_t)mv * 255 + 1650) / 3300));   /* 0..VDD3P3_RTC */
}
void mg_dac_off(int32_t pin) {
    int c = dac_chan(pin);
    if (c < 0) return;
    _lock_acquire(&s_dac_lock);
    if (s_dac[c]) dac_oneshot_del_channel(s_dac[c]);
    s_dac[c] = NULL;
    _lock_release(&s_dac_lock);
}
#else
int32_t mg_dac_bits(void) { return 0; }
uint8_t mg_dac_write(int32_t pin, int32_t value) { (void)pin; (void)value; return 0; }
uint8_t mg_dac_write_mv(int32_t pin, int32_t mv) { (void)pin; (void)mv; return 0; }
void mg_dac_off(int32_t pin) { (void)pin; }
#endif

/* ---- PWM -----------------------------------------------------------------
   LEDC in low-speed mode, which both chips have: 8 channels on 4 timers.
   Pins asked for the same frequency share a timer, so up to 4 frequencies
   run at once. Each timer gets as many duty bits as its frequency allows
   (80 MHz / hz, at most SOC_LEDC_TIMER_BIT_WIDTH). The pin keeps its input
   buffer on, so pin_read() sees the signal.

   A duty change takes effect at the end of the period. Before the next one,
   the classic ESP32's driver spins with interrupts off until it has: at 1 Hz
   up to a second, past the interrupt watchdog, and forever on a paused
   timer. So timers are never paused (a free one keeps running until it is
   reused), and pwm_settle() waits for the change first, interrupts on. */
typedef struct { int16_t pin1; int8_t timer; } pwm_ch_t;        /* pin1: pin + 1, 0 = free */
typedef struct { uint32_t asked, hz; uint8_t bits, refs; } pwm_tim_t;
static pwm_ch_t s_pwm[SOC_LEDC_CHANNEL_NUM];
static pwm_tim_t s_tim[SOC_LEDC_TIMER_NUM];
static _lock_t s_pwm_lock;

static int pwm_channel(int32_t pin) {
    for (int c = 0; c < SOC_LEDC_CHANNEL_NUM; c++)
        if (s_pwm[c].pin1 == pin + 1) return c;
    return -1;
}

/* The frequency timer t runs at, asked `hz`. On a chip, ledc_get_freq()
   says, within the divider's rounding. QEMU's LEDC (in Velxio, for one)
   doesn't keep the clock select, so the readback assumes the 8 MHz clock
   for the 80 MHz one and says a tenth; servo pulses figured from that came
   out a tenth as long. A readback that far off is believed no further than
   what was asked. */
static uint32_t pwm_actual_hz(int t, uint32_t hz) {
    uint32_t got = ledc_get_freq(LEDC_LOW_SPEED_MODE, (ledc_timer_t)t);
    return got > hz - hz / 8 && got < hz + hz / 8 ? got : hz;
}

/* A timer running at `hz`, configured now if no timer is; -1 when all four
   run at other frequencies or LEDC can't make this one. */
static int pwm_timer(uint32_t hz) {
    for (int t = 0; t < SOC_LEDC_TIMER_NUM; t++)
        if (s_tim[t].refs && s_tim[t].asked == hz) return t;
    for (int t = 0; t < SOC_LEDC_TIMER_NUM; t++) {
        if (s_tim[t].refs) continue;
        int bits = 0;
        while (bits < SOC_LEDC_TIMER_BIT_WIDTH && (1ull << (bits + 1)) <= 80000000ull / hz) bits++;
        esp_log_level_set("ledc", ESP_LOG_NONE);     /* each try that fails would log an error */
        for (; bits >= 1; bits--) {
            ledc_timer_config_t tc = { .speed_mode = LEDC_LOW_SPEED_MODE,
                                       .duty_resolution = (ledc_timer_bit_t)bits,
                                       .timer_num = (ledc_timer_t)t, .freq_hz = hz,
                                       .clk_cfg = LEDC_AUTO_CLK };
            if (ledc_timer_config(&tc) == ESP_OK) {
                s_tim[t] = (pwm_tim_t){ hz, pwm_actual_hz(t, hz), (uint8_t)bits, 0 };
                return t;
            }
        }
        return -1;
    }
    return -1;
}

static void pwm_settle(int c) {
#if !SOC_LEDC_SUPPORT_FADE_STOP
    int64_t t0 = esp_timer_get_time();
    while (LEDC.channel_group[LEDC_LOW_SPEED_MODE].channel[c].conf1.duty_start
           && esp_timer_get_time() - t0 < 1100000)       /* one period at 1 Hz */
        vTaskDelay(1);
#else
    (void)c;
#endif
}

static void pwm_release(int c) {
    int t = s_pwm[c].timer;
    ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)c, 0);
    s_pwm[c].pin1 = 0;
    if (--s_tim[t].refs == 0) s_tim[t].asked = 0;    /* free, still running: see above */
}

static uint8_t pwm_set(int32_t pin, uint64_t ticks_num, uint64_t ticks_den) {
    _lock_acquire(&s_pwm_lock);
    int c = pwm_channel(pin);
    int ok = 0;
    if (c >= 0) {
        pwm_tim_t *t = &s_tim[s_pwm[c].timer];
        uint64_t full = 1ull << t->bits;
        if (ticks_num > ticks_den) ticks_num = ticks_den;           /* at most always high */
        uint64_t d = ticks_den ? (ticks_num * full + ticks_den / 2) / ticks_den : 0;
        pwm_settle(c);
        if (d >= full)       /* always high: duty 2^bits isn't, on the S3 at 14 bits */
            ok = ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)c, 1) == ESP_OK;
        else                 /* ledc_update_duty turns the output back on after a stop */
            ok = ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)c, (uint32_t)d) == ESP_OK
              && ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)c) == ESP_OK;
    }
    _lock_release(&s_pwm_lock);
    return (uint8_t)ok;
}

int32_t mg_pwm_start(int32_t pin, int32_t freq_hz) {
    if (freq_hz <= 0 || !GPIO_IS_VALID_OUTPUT_GPIO(pin)) return -1;
    int32_t got = -1;
    _lock_acquire(&s_pwm_lock);
    int c = pwm_channel(pin);
    if (c >= 0) pwm_release(c);                      /* restarting: maybe a new frequency */
    for (c = 0; c < SOC_LEDC_CHANNEL_NUM && s_pwm[c].pin1; c++) {}
    int t = c < SOC_LEDC_CHANNEL_NUM ? pwm_timer((uint32_t)freq_hz) : -1;
    if (t >= 0) {
        ledc_channel_config_t cc = { .gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE,
                                     .channel = (ledc_channel_t)c, .timer_sel = (ledc_timer_t)t,
                                     .duty = 0, .hpoint = 0 };
        pwm_settle(c);                               /* the channel's last user may have left one */
        if (ledc_channel_config(&cc) == ESP_OK) {
            gpio_input_enable((gpio_num_t)pin);
            s_tim[t].refs++;
            s_pwm[c] = (pwm_ch_t){ (int16_t)(pin + 1), (int8_t)t };
            got = (int32_t)s_tim[t].hz;
        } else if (!s_tim[t].refs) {
            s_tim[t].refs = 1;                       /* let pwm_release free the timer */
            s_pwm[c] = (pwm_ch_t){ (int16_t)(pin + 1), (int8_t)t };
            pwm_release(c);
        }
    }
    _lock_release(&s_pwm_lock);
    return got;
}

uint8_t mg_pwm_duty(int32_t pin, float duty) {
    if (!(duty >= 0.0f)) duty = 0.0f;                /* NaN too */
    if (duty > 1.0f) duty = 1.0f;
    return pwm_set(pin, (uint64_t)(duty * 1048576.0f + 0.5f), 1048576);
}

uint8_t mg_pwm_pulse_us(int32_t pin, int32_t us) {
    _lock_acquire(&s_pwm_lock);
    int c = pwm_channel(pin);
    uint32_t hz = c >= 0 ? s_tim[s_pwm[c].timer].hz : 0;
    _lock_release(&s_pwm_lock);
    if (c < 0 || us < 0) return 0;
    return pwm_set(pin, (uint64_t)us * hz, 1000000);
}

void mg_pwm_stop(int32_t pin) {
    _lock_acquire(&s_pwm_lock);
    int c = pwm_channel(pin);
    if (c >= 0) pwm_release(c);
    _lock_release(&s_pwm_lock);
    if (c >= 0) {                                    /* a plain output again, low */
        mg_pin_output(pin);
        mg_pin_write(pin, 0);
    }
}

/* A pin the chip keeps for itself (flash, PSRAM) or a driver holds: taking
   it would stop the chip, or another bus. -1 (no pin) is free. */
static int pin_free(int32_t pin) { return pin < 0 || !esp_gpio_is_reserved(BIT64(pin)); }

/* ---- UART ----------------------------------------------------------------
   UART1 and UART2 (UART0 is the console), on any pins, 8N1 until
   uart_format(). The driver's interrupt fills a 1 KB buffer, so bytes that
   arrive while the program is busy wait for uart_read(). tx == rx makes a
   one-wire link: the pin is open-drain with the pull-up on, and the port
   hears what it sends. A break inverts TX for its length. The RS-485
   direction pin is a plain GPIO, high from before the first byte until the
   driver says the last stop bit is out, as on the other boards. */
typedef struct { int16_t tx, rx, de; uint8_t open, inv; int32_t baud; } uart_t;   /* inv: 1 TX, 2 RX */
static uart_t s_uart[SOC_UART_HP_NUM];
static _lock_t s_uart_lock;

static int uart_port(int32_t port) {
    return port >= 1 && port < SOC_UART_HP_NUM && s_uart[port].open;
}

static void uart_free(int p) {
    uart_driver_delete((uart_port_t)p);
    if (s_uart[p].tx >= 0) gpio_reset_pin((gpio_num_t)s_uart[p].tx);
    if (s_uart[p].rx >= 0 && s_uart[p].rx != s_uart[p].tx) gpio_reset_pin((gpio_num_t)s_uart[p].rx);
    s_uart[p].open = 0;
}

int32_t mg_uart_open(int32_t tx, int32_t rx, int32_t baud) {
    if (baud <= 0 || (tx < 0 && rx < 0)) return -1;
    if (tx >= 0 && !GPIO_IS_VALID_OUTPUT_GPIO(tx)) return -1;
    if (rx >= 0 && !GPIO_IS_VALID_GPIO(rx)) return -1;
    int32_t got = -1;
    _lock_acquire(&s_uart_lock);
    for (int p = 1; p < SOC_UART_HP_NUM; p++)                 /* the same pins again: reopen */
        if (s_uart[p].open && s_uart[p].tx == tx && s_uart[p].rx == rx) uart_free(p);
    int p = 1;
    while (p < SOC_UART_HP_NUM && s_uart[p].open) p++;
    if (!pin_free(tx) || !pin_free(rx)) p = SOC_UART_HP_NUM;
    if (p < SOC_UART_HP_NUM && uart_driver_install((uart_port_t)p, 1024, 0, 0, NULL, 0) == ESP_OK) {
        uart_config_t c = { .baud_rate = baud, .data_bits = UART_DATA_8_BITS,
                            .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
                            .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT };
        s_uart[p] = (uart_t){ (int16_t)tx, (int16_t)rx, -1, 1, 0, baud };
        /* a pin fresh from boot can be in a state uart_set_pin() doesn't undo
           (on the ESP32, GPIO4 then never receives): plain GPIO first */
        if (tx >= 0) gpio_reset_pin((gpio_num_t)tx);
        if (rx >= 0 && rx != tx) gpio_reset_pin((gpio_num_t)rx);
        if (uart_param_config((uart_port_t)p, &c) == ESP_OK
            && uart_set_pin((uart_port_t)p, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK) {
            if (tx >= 0 && tx == rx) {                            /* one wire, shared */
                gpio_od_enable((gpio_num_t)tx);
                gpio_pullup_en((gpio_num_t)tx);
            }
            /* hand bytes to uart_read after 1 idle character, not ESP-IDF's
               10: at 300 baud that's a third of a second */
            uart_set_rx_timeout((uart_port_t)p, 1);
            uart_set_line_inverse((uart_port_t)p, 0);         /* nothing left from the last user */
            got = p;
        } else {
            uart_free(p);
        }
    }
    _lock_release(&s_uart_lock);
    return got;
}

int32_t mg_uart_write(int32_t port, mg_sl_u8 data) {
    if (!uart_port(port) || s_uart[port].tx < 0 || data.len < 0) return -1;
    if (data.len == 0) return 0;
    int de = s_uart[port].de;
    if (de >= 0) gpio_set_level((gpio_num_t)de, 1);
    int n = uart_write_bytes((uart_port_t)port, data.data, (size_t)data.len);
    if (de >= 0) {
        uart_wait_tx_done((uart_port_t)port, portMAX_DELAY);
        gpio_set_level((gpio_num_t)de, 0);
    }
    return n;
}

int32_t mg_uart_read(int32_t port, mg_sl_u8 out, int32_t timeout_ms) {
    if (!uart_port(port) || out.len < 0) return -1;
    if (out.len == 0) return 0;
    TickType_t ticks = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    if (timeout_ms > 0 && ticks == 0) ticks = 1;
    int n = uart_read_bytes((uart_port_t)port, out.data, (uint32_t)out.len, ticks);
    return n < 0 ? -1 : n;
}

int32_t mg_uart_available(int32_t port) {
    size_t n = 0;
    if (!uart_port(port) || uart_get_buffered_data_len((uart_port_t)port, &n) != ESP_OK) return -1;
    return (int32_t)n;
}

void mg_uart_close(int32_t port) {
    _lock_acquire(&s_uart_lock);
    if (uart_port(port)) uart_free(port);
    _lock_release(&s_uart_lock);
}

/* Waits until the bytes written have left the pin, then takes the lock:
   a port still open afterwards is the caller's. */
static int uart_idle_lock(int32_t port) {
    if (!uart_port(port)) return 0;
    if (s_uart[port].tx >= 0) uart_wait_tx_done((uart_port_t)port, portMAX_DELAY);
    _lock_acquire(&s_uart_lock);
    if (uart_port(port)) return 1;
    _lock_release(&s_uart_lock);
    return 0;
}

static uint32_t uart_inv_mask(int32_t port, int brk) {
    return (((s_uart[port].inv & 1) ^ (brk ? 1 : 0)) ? UART_SIGNAL_TXD_INV : 0)
         | (s_uart[port].inv & 2 ? UART_SIGNAL_RXD_INV : 0);
}

uint8_t mg_uart_format(int32_t port, int32_t bits, int32_t parity, int32_t stop_bits) {
    if (bits < 5 || bits > 8 || parity < 0 || parity > 2 || (stop_bits != 1 && stop_bits != 2)) return 0;
    if (!uart_idle_lock(port)) return 0;
    uart_port_t p = (uart_port_t)port;
    uint8_t ok = uart_set_word_length(p, (uart_word_length_t)(UART_DATA_5_BITS + (bits - 5))) == ESP_OK
              && uart_set_parity(p, parity == 1 ? UART_PARITY_EVEN
                                  : parity == 2 ? UART_PARITY_ODD : UART_PARITY_DISABLE) == ESP_OK
              && uart_set_stop_bits(p, stop_bits == 2 ? UART_STOP_BITS_2 : UART_STOP_BITS_1) == ESP_OK;
    _lock_release(&s_uart_lock);
    return ok;
}

uint8_t mg_uart_invert(int32_t port, uint8_t tx, uint8_t rx) {
    if (!uart_idle_lock(port)) return 0;
    uart_t *s = &s_uart[port];
    s->inv = (uint8_t)((tx ? 1 : 0) | (rx ? 2 : 0));
    uint8_t ok = uart_set_line_inverse((uart_port_t)port, uart_inv_mask(port, 0)) == ESP_OK;
    if (s->rx >= 0 && s->rx != s->tx)              /* the pull holds an idle line */
        gpio_set_pull_mode((gpio_num_t)s->rx, rx ? GPIO_PULLDOWN_ONLY : GPIO_PULLUP_ONLY);
    _lock_release(&s_uart_lock);
    return ok;
}

/* At least `us` microseconds: the task sleeps through all but the last
   millisecond or two. */
static void hold_us(int32_t us) {
    int64_t end = esp_timer_get_time() + us;
    if (us >= 3000) vTaskDelay(pdMS_TO_TICKS(us / 1000 - 2));
    while (esp_timer_get_time() < end) {}
}

/* The idle after a break before the next byte: a bit time, and at least
   DMX512's 12 us mark. */
static int32_t break_mark_us(int32_t baud) {
    int32_t bit = (1000000 + baud - 1) / baud;
    return bit > 12 ? bit : 12;
}

uint8_t mg_uart_break(int32_t port, int32_t us) {
    if (us < 0 || !uart_port(port) || s_uart[port].tx < 0) return 0;
    if (!uart_idle_lock(port)) return 0;
    uart_port_t p = (uart_port_t)port;
    int de = s_uart[port].de;
    if (de >= 0) gpio_set_level((gpio_num_t)de, 1);
    uart_set_line_inverse(p, uart_inv_mask(port, 1));
    hold_us(us);
    uart_set_line_inverse(p, uart_inv_mask(port, 0));
    hold_us(break_mark_us(s_uart[port].baud));
    if (de >= 0) gpio_set_level((gpio_num_t)de, 0);
    _lock_release(&s_uart_lock);
    return 1;
}

uint8_t mg_uart_rs485(int32_t port, int32_t pin) {
    if (pin >= 0 && !GPIO_IS_VALID_OUTPUT_GPIO(pin)) return 0;
    if (!uart_idle_lock(port)) return 0;
    uart_t *s = &s_uart[port];
    uint8_t ok = pin < 0 || pin == s->de || (pin != s->tx && pin != s->rx && pin_free(pin));
    if (ok && pin != s->de) {
        if (s->de >= 0) gpio_set_level((gpio_num_t)s->de, 0);
        if (pin >= 0) {                            /* low before it drives: no glitch */
            gpio_set_level((gpio_num_t)pin, 0);
            mg_pin_output(pin);
            gpio_set_level((gpio_num_t)pin, 0);
        }
        s->de = (int16_t)pin;
    }
    _lock_release(&s_uart_lock);
    return ok;
}

/* ---- I2C -----------------------------------------------------------------
   Both I2C controllers, as masters, on any pins, with the internal pull-ups
   on (weak: real buses want 2.2-10 kOhm resistors too). One device handle
   per bus follows the address of each call. An address that doesn't answer
   is an ordinary false, so the driver's NACK errors aren't logged. A call
   gives up 100 ms past the time its bytes take on the bus. */
#define I2C_TIMEOUT_MS 100
typedef struct { i2c_master_bus_handle_t bus; i2c_master_dev_handle_t dev;
                 int16_t sda, scl; uint16_t addr; uint32_t hz; } i2c_t;

static i2c_t s_i2c[SOC_HP_I2C_NUM];
static _lock_t s_i2c_lock;
/* For n bytes (and the address) at the bus's rate, twice over, plus 100 ms. */
static int i2c_ms(int bus, int64_t n) {
    return I2C_TIMEOUT_MS + (int)((n + 2) * 9 * 2000 / s_i2c[bus].hz);
}

static void i2c_free(int b) {
    i2c_master_bus_rm_device(s_i2c[b].dev);
    i2c_del_master_bus(s_i2c[b].bus);
    gpio_reset_pin((gpio_num_t)s_i2c[b].sda);
    gpio_reset_pin((gpio_num_t)s_i2c[b].scl);
    s_i2c[b] = (i2c_t){0};
}

int32_t mg_i2c_open(int32_t sda, int32_t scl, int32_t hz) {
    if (hz <= 0 || sda == scl || !GPIO_IS_VALID_OUTPUT_GPIO(sda) || !GPIO_IS_VALID_OUTPUT_GPIO(scl))
        return -1;
    int32_t got = -1;
    _lock_acquire(&s_i2c_lock);
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    for (int b = 0; b < SOC_HP_I2C_NUM; b++)
        if (s_i2c[b].bus && s_i2c[b].sda == sda && s_i2c[b].scl == scl) i2c_free(b);
    int b = 0;
    while (b < SOC_HP_I2C_NUM && s_i2c[b].bus) b++;
    if (b < SOC_HP_I2C_NUM && pin_free(sda) && pin_free(scl)) {
        i2c_master_bus_config_t bc = { .i2c_port = b, .sda_io_num = sda, .scl_io_num = scl,
                                       .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                       .flags.enable_internal_pullup = 1 };
        i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x08,
                                   .scl_speed_hz = (uint32_t)hz,
                                   /* devices may hold SCL low while they work: wait
                                      10 ms (the classic ESP32's longest is 13) */
                                   .scl_wait_us = 10000 };
        i2c_t *t = &s_i2c[b];
        if (i2c_new_master_bus(&bc, &t->bus) == ESP_OK) {
            if (i2c_master_bus_add_device(t->bus, &dc, &t->dev) == ESP_OK) {
                t->sda = (int16_t)sda; t->scl = (int16_t)scl; t->addr = 0x08; t->hz = (uint32_t)hz;
                got = b;
            } else {
                i2c_del_master_bus(t->bus);
                *t = (i2c_t){0};
            }
        }
    }
    _lock_release(&s_i2c_lock);
    return got;
}

/* Call with s_i2c_lock held: the bus's device, pointed at addr; NULL if not. */
static i2c_master_dev_handle_t i2c_dev(int32_t bus, int32_t addr) {
    if (bus < 0 || bus >= SOC_HP_I2C_NUM || !s_i2c[bus].bus || addr < 0 || addr > 0x7F) return NULL;
    i2c_t *t = &s_i2c[bus];
    if (t->addr != addr) {
        if (i2c_master_device_change_address(t->dev, (uint16_t)addr, I2C_TIMEOUT_MS) != ESP_OK)
            return NULL;
        t->addr = (uint16_t)addr;
    }
    return t->dev;
}

uint8_t mg_i2c_write(int32_t bus, int32_t addr, mg_sl_u8 data) {
    if (data.len <= 0) return mg_i2c_probe(bus, addr);
    _lock_acquire(&s_i2c_lock);
    i2c_master_dev_handle_t d = i2c_dev(bus, addr);
    int ok = d && i2c_master_transmit(d, data.data, (size_t)data.len, i2c_ms(bus, data.len)) == ESP_OK;
    _lock_release(&s_i2c_lock);
    return (uint8_t)ok;
}

uint8_t mg_i2c_read(int32_t bus, int32_t addr, mg_sl_u8 out) {
    if (out.len <= 0) return mg_i2c_probe(bus, addr);
    _lock_acquire(&s_i2c_lock);
    i2c_master_dev_handle_t d = i2c_dev(bus, addr);
    int ok = d && i2c_master_receive(d, out.data, (size_t)out.len, i2c_ms(bus, out.len)) == ESP_OK;
    _lock_release(&s_i2c_lock);
    return (uint8_t)ok;
}

uint8_t mg_i2c_write_read(int32_t bus, int32_t addr, mg_sl_u8 data, mg_sl_u8 out) {
    if (data.len <= 0) return mg_i2c_read(bus, addr, out);
    if (out.len <= 0) return mg_i2c_write(bus, addr, data);
    _lock_acquire(&s_i2c_lock);
    i2c_master_dev_handle_t d = i2c_dev(bus, addr);
    int ok = d && i2c_master_transmit_receive(d, data.data, (size_t)data.len, out.data,
                                              (size_t)out.len, i2c_ms(bus, data.len + out.len)) == ESP_OK;
    _lock_release(&s_i2c_lock);
    return (uint8_t)ok;
}

uint8_t mg_i2c_probe(int32_t bus, int32_t addr) {
    if (bus < 0 || bus >= SOC_HP_I2C_NUM || addr < 0 || addr > 0x7F) return 0;
    _lock_acquire(&s_i2c_lock);
    int ok = s_i2c[bus].bus && i2c_master_probe(s_i2c[bus].bus, (uint16_t)addr, I2C_TIMEOUT_MS) == ESP_OK;
    _lock_release(&s_i2c_lock);
    return (uint8_t)ok;
}

void mg_i2c_close(int32_t bus) {
    _lock_acquire(&s_i2c_lock);
    if (bus >= 0 && bus < SOC_HP_I2C_NUM && s_i2c[bus].bus) i2c_free(bus);
    _lock_release(&s_i2c_lock);
}

/* ---- SPI -----------------------------------------------------------------
   SPI2 and SPI3 as masters, on any pins, MSB first. Transfers go through a
   DMA-capable buffer of SPI_CHUNK bytes each way, so any Goose array works;
   the chip select (a plain GPIO, low for the whole call) spans the chunks.
   miso == mosi reads back what the bus sends: the MISO input is routed
   from the MOSI pin. */
#define SPI_CHUNK 512
typedef struct { spi_device_handle_t dev; uint8_t *buf; int16_t sck, mosi, miso; } spi_t;
static const spi_host_device_t k_spi_host[2] = { SPI2_HOST, SPI3_HOST };
static spi_t s_spi[2];
static uint64_t s_cs_ready;
static _lock_t s_spi_lock;

static void spi_free(int b) {
    spi_bus_remove_device(s_spi[b].dev);
    spi_bus_free(k_spi_host[b]);
    heap_caps_free(s_spi[b].buf);
    gpio_reset_pin((gpio_num_t)s_spi[b].sck);
    if (s_spi[b].mosi >= 0) gpio_reset_pin((gpio_num_t)s_spi[b].mosi);
    if (s_spi[b].miso >= 0 && s_spi[b].miso != s_spi[b].mosi) gpio_reset_pin((gpio_num_t)s_spi[b].miso);
    s_spi[b] = (spi_t){0};
}

int32_t mg_spi_open(int32_t sck, int32_t mosi, int32_t miso, int32_t hz, int32_t mode) {
    if (hz <= 0 || mode < 0 || mode > 3 || !GPIO_IS_VALID_OUTPUT_GPIO(sck)) return -1;
    if (mosi >= 0 && !GPIO_IS_VALID_OUTPUT_GPIO(mosi)) return -1;
    if (miso >= 0 && !GPIO_IS_VALID_GPIO(miso)) return -1;
    int loop = miso >= 0 && miso == mosi;
    int32_t got = -1;
    _lock_acquire(&s_spi_lock);
    for (int b = 0; b < 2; b++)
        if (s_spi[b].dev && s_spi[b].sck == sck && s_spi[b].mosi == mosi && s_spi[b].miso == miso)
            spi_free(b);
    int b = 0;
    while (b < 2 && s_spi[b].dev) b++;
    if (b < 2 && pin_free(sck) && pin_free(mosi) && pin_free(miso)) {
        spi_bus_config_t bc = { .sclk_io_num = sck, .mosi_io_num = mosi, .miso_io_num = loop ? -1 : miso,
                                .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = SPI_CHUNK };
#if CONFIG_IDF_TARGET_ESP32
        /* Above the ESP32's full-duplex limit ESP-IDF refuses the device and
           leaks a bus-lock slot, so that spi_bus_free() later asserts:
           clamp first. Native (IO_MUX) pins only if all of them are. */
        const spi_signal_conn_t *sig = &spi_periph_signal[k_spi_host[b]];
        int native = sck == sig->spiclk_iomux_pin && (mosi < 0 || mosi == sig->spid_iomux_pin)
                  && (miso < 0 || (!loop && miso == sig->spiq_iomux_pin));
        int limit = spi_get_freq_limit(!native, 0);
        if (limit > 0 && hz > limit) hz = limit;
#endif
        if (hz > 80000000) hz = 80000000;
        spi_device_interface_config_t dc = { .clock_speed_hz = hz, .mode = (uint8_t)mode,
                                             .spics_io_num = -1, .queue_size = 1 };
        uint8_t *buf = heap_caps_malloc(2 * SPI_CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (buf && spi_bus_initialize(k_spi_host[b], &bc, SPI_DMA_CH_AUTO) == ESP_OK) {
            if (spi_bus_add_device(k_spi_host[b], &dc, &s_spi[b].dev) == ESP_OK) {
                s_spi[b].buf = buf; buf = NULL;
                s_spi[b].sck = (int16_t)sck; s_spi[b].mosi = (int16_t)mosi; s_spi[b].miso = (int16_t)miso;
                if (loop) {
                    gpio_input_enable((gpio_num_t)mosi);
                    esp_rom_gpio_connect_in_signal((uint32_t)mosi, spi_periph_signal[k_spi_host[b]].spiq_in, false);
                }
                got = b;
            } else {
                s_spi[b].dev = NULL;
                spi_bus_free(k_spi_host[b]);
            }
        }
        heap_caps_free(buf);
    }
    _lock_release(&s_spi_lock);
    return got;
}

/* Sends ntx bytes of tx, then 0xFF, for n bytes in all; the bytes received
   from rx_at on go to rx (nrx of them). */
static uint8_t spi_run(int32_t bus, int32_t cs, const uint8_t *tx, int64_t ntx,
                       uint8_t *rx, int64_t nrx, int64_t rx_at, int64_t n) {
    if (bus < 0 || bus > 1 || ntx < 0 || nrx < 0 || cs >= 64 || (cs >= 0 && !GPIO_IS_VALID_OUTPUT_GPIO(cs)))
        return 0;
    _lock_acquire(&s_spi_lock);
    spi_t *s = &s_spi[bus];
    int ok = s->dev != NULL && (cs < 0 || (s_cs_ready >> cs & 1) || pin_free(cs));
    if (ok && cs >= 0) {
        if (!(s_cs_ready >> cs & 1)) {                         /* idle high, from the start */
            gpio_reset_pin((gpio_num_t)cs);
            gpio_set_level((gpio_num_t)cs, 1);
            gpio_set_direction((gpio_num_t)cs, GPIO_MODE_INPUT_OUTPUT);
            s_cs_ready |= 1ull << cs;
        }
        gpio_set_level((gpio_num_t)cs, 0);
    }
    for (int64_t at = 0; ok && at < n; at += SPI_CHUNK) {
        int64_t m = n - at < SPI_CHUNK ? n - at : SPI_CHUNK;
        for (int64_t k = 0; k < m; k++) s->buf[k] = at + k < ntx ? tx[at + k] : 0xFF;
        spi_transaction_t t = { .length = (size_t)m * 8, .tx_buffer = s->buf, .rx_buffer = s->buf + SPI_CHUNK };
        ok = spi_device_polling_transmit(s->dev, &t) == ESP_OK;
        for (int64_t k = 0; ok && k < m; k++) {
            int64_t r = at + k - rx_at;
            if (r >= 0 && r < nrx) rx[r] = s->buf[SPI_CHUNK + k];
        }
    }
    if (s->dev && cs >= 0) gpio_set_level((gpio_num_t)cs, 1);
    _lock_release(&s_spi_lock);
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
    _lock_acquire(&s_spi_lock);
    if (bus >= 0 && bus < 2 && s_spi[bus].dev) spi_free(bus);
    _lock_release(&s_spi_lock);
}

/* ---- I2S -----------------------------------------------------------------
   I2S0 and I2S1 through ESP-IDF's standard-mode driver, on any pins. The
   hardware always runs stereo frames of two `bits`-bit slots (Philips);
   mono is done here, each sample sent in both slots and the left slot of
   each frame read. A port that sends and receives is a TX and an RX channel
   of one unit, on its one set of clocks; dout == din is the driver's
   loopback, the data routed back inside the chip.
   Clock: the 160 MHz PLL, MCLK at 256 times the rate (512 at 32 bits, so a
   bit is 8 MCLK cycles at least). A rate too slow for that divider (it
   stops at 255) takes a larger multiple, then the 40 MHz crystal (S3) or
   the APLL (ESP32): down to about 140 Hz.
   DMA: I2S_DESC buffers of 10 ms each way, I2S_DMA_MIN bytes at least.
   Once the program stops writing, the driver sends zeros (auto clear);
   when it doesn't read, the driver drops the oldest buffer received. Each
   call waits for one buffer at a time, so a timeout holds across a long
   write.
   The driver counts a TX buffer free once its DMA interrupt says so, then
   clears it and hands it to the next write. The ESP32's I2S DMA says so by
   default only once the buffer's data has left the FIFO (64 words), by
   which time the DMA has read up to 256 bytes further on: a write that
   lands there is cleared unsent, and short writes were lost outright
   (tests/stress/i2s_frames.goose). So on the ESP32 the interrupt comes as
   the DMA finishes reading the buffer (out_eof_mode 0), as the S3's GDMA
   does. Buffers smaller than the FIFO still lost a write made just after
   open, as the DMA ran through several at once to fill it: hence
   I2S_DMA_MIN. What the DMA has read reaches the pin up to a FIFO later,
   64 ms at 1000 16-bit frames a second; close waits for I2S_FIFO_BYTES of
   frames more, twice the I2S FIFO, which covers the GDMA's own FIFO too. */
#define I2S_UNITS 2
#define I2S_DESC 6
#define I2S_DMA_MIN 256
#define I2S_FIFO_BYTES 512
typedef struct {
    i2s_chan_handle_t tx, rx;
    int16_t bclk, ws, dout, din;
    uint8_t bits, channels;
    uint32_t frames;                 /* per DMA buffer */
    int32_t rate;                    /* what the clocks make */
    int64_t quiet_us;                /* by then, what has been written is all out */
    uint8_t *tx_conv, *rx_conv;      /* a buffer of stereo frames, for mono */
    uint8_t apll;                    /* clocked by the APLL (ESP32) */
} i2sp_t;
static i2sp_t s_i2s[I2S_UNITS];
static _lock_t s_i2s_lock, s_i2s_tx_lock[I2S_UNITS], s_i2s_rx_lock[I2S_UNITS];

/* The clock for `rate` frames of two `bits`-bit slots in `c`, and the rate it
   makes, or 0 if none reaches. The ESP32 has one APLL, and ESP-IDF leaves
   it at the first port's frequency for a second: `apll_busy` keeps a
   second port off it. */
static int32_t i2s_clock(uint32_t rate, uint32_t bits, int apll_busy, i2s_std_clk_config_t *c) {
    static const uint16_t k_mul16[] = { 256, 512, 1024, 1152 };
    static const uint16_t k_mul32[] = { 512, 1024, 1152, 256 };   /* 256: a 4-cycle bit, for fast rates */
    static const i2s_clock_src_t k_src[] = { I2S_CLK_SRC_DEFAULT,
#if SOC_I2S_SUPPORTS_APLL
                                             I2S_CLK_SRC_APLL };
#else
                                             I2S_CLK_SRC_XTAL };
#endif
    const uint16_t *mul = bits == 16 ? k_mul16 : k_mul32;
    for (int s = 0; s < 2; s++) {
        for (int m = 0; m < 4; m++) {
            uint64_t mclk = (uint64_t)rate * mul[m];
            if (mclk > UINT32_MAX) continue;
            double made = rate;
#if SOC_I2S_SUPPORTS_APLL
            if (k_src[s] == I2S_CLK_SRC_APLL) {
                /* ESP-IDF sets the APLL to a whole multiple (2 to 255) of MCLK
                   above its lowest frequency, and hits it within ppm */
                if (apll_busy || mclk < 5303031u / 255u + 1 || mclk * 2 > 125000000u) continue;
            } else
#endif
            {
                uint32_t sclk = 0;
                if (esp_clk_tree_src_get_freq_hz((soc_module_clk_t)k_src[s],
                                                 ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &sclk) != ESP_OK
                    || (double)sclk <= mclk * 1.99 || sclk / mclk >= I2S_LL_CLK_FRAC_DIV_N_MAX) continue;
                hal_utils_clk_div_t div = {0};
                i2s_hal_calc_mclk_precise_division(sclk, (uint32_t)mclk, &div);
                double d = div.integer + (div.denominator ? (double)div.numerator / div.denominator : 0);
                if (d <= 0) continue;
                made = sclk / d / mul[m];
            }
            *c = (i2s_std_clk_config_t)I2S_STD_CLK_DEFAULT_CONFIG(rate);
            c->clk_src = k_src[s];
            c->mclk_multiple = (i2s_mclk_multiple_t)mul[m];
            return (int32_t)(made + 0.5);
        }
    }
    return 0;
}

static void i2s_pins_free(const i2sp_t *p) {
    mg_pin_input(p->bclk, 0);
    mg_pin_input(p->ws, 0);
    if (p->dout >= 0) mg_pin_input(p->dout, 0);
    if (p->din >= 0 && p->din != p->dout) mg_pin_input(p->din, 0);
}

/* Sends what is queued and a frame of zeros, then frees unit u. */
static void i2s_free(int u) {
    _lock_acquire(&s_i2s_tx_lock[u]);
    _lock_acquire(&s_i2s_rx_lock[u]);
    i2sp_t *p = &s_i2s[u];
    if (p->tx) {
        int64_t until = p->quiet_us + 2 * (1000000 / p->rate + 1), now = esp_timer_get_time();
        if (until > now) vTaskDelay(pdMS_TO_TICKS((until - now + 999) / 1000) + 1);
        i2s_channel_disable(p->tx);
        i2s_del_channel(p->tx);
    }
    if (p->rx) {
        i2s_channel_disable(p->rx);
        i2s_del_channel(p->rx);
    }
    heap_caps_free(p->tx_conv);
    heap_caps_free(p->rx_conv);
    i2s_pins_free(p);
    *p = (i2sp_t){0};
    _lock_release(&s_i2s_rx_lock[u]);
    _lock_release(&s_i2s_tx_lock[u]);
}

int32_t mg_i2s_open(int32_t bclk, int32_t ws, int32_t dout, int32_t din, int32_t rate_hz,
                    int32_t bits, int32_t channels) {
    if ((bits != 16 && bits != 32) || (channels != 1 && channels != 2) || rate_hz <= 0) return -1;
    if (!GPIO_IS_VALID_OUTPUT_GPIO(bclk) || !GPIO_IS_VALID_OUTPUT_GPIO(ws) || bclk == ws) return -1;
    if (dout < 0 && din < 0) return -1;
    if (dout >= 0 && (!GPIO_IS_VALID_OUTPUT_GPIO(dout) || dout == bclk || dout == ws)) return -1;
    if (din >= 0 && (!GPIO_IS_VALID_GPIO(din) || din == bclk || din == ws)) return -1;
    int32_t got = -1;
    _lock_acquire(&s_i2s_lock);
    esp_log_level_set("i2s_common", ESP_LOG_NONE);  /* "rx switched to slave for full-duplex"; -1 says the rest */
    for (int u = 0; u < I2S_UNITS; u++)                    /* a port on the same bclk closes first */
        if ((s_i2s[u].tx || s_i2s[u].rx) && s_i2s[u].bclk == bclk) i2s_free(u);
    int apll_busy = 0;
    for (int k = 0; k < I2S_UNITS; k++) apll_busy |= (s_i2s[k].tx || s_i2s[k].rx) && s_i2s[k].apll;
    i2s_std_clk_config_t clk;
    int32_t made = i2s_clock((uint32_t)rate_hz, (uint32_t)bits, apll_busy, &clk);
    int u = 0;
    while (u < I2S_UNITS && (s_i2s[u].tx || s_i2s[u].rx)) u++;
    if (made > 0 && u < I2S_UNITS && pin_free(bclk) && pin_free(ws) && pin_free(dout) && pin_free(din)) {
        uint32_t fbytes = (uint32_t)bits / 4;              /* two slots */
        uint32_t frames = (uint32_t)rate_hz / 100;         /* 10 ms */
        if (frames < I2S_DMA_MIN / fbytes) frames = I2S_DMA_MIN / fbytes;
        if (frames > 4092 / fbytes) frames = 4092 / fbytes;
        i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(u, I2S_ROLE_MASTER);
        cc.dma_desc_num = I2S_DESC;
        cc.dma_frame_num = frames;
        cc.auto_clear_after_cb = true;
        i2sp_t p = { .bclk = (int16_t)bclk, .ws = (int16_t)ws, .dout = (int16_t)dout, .din = (int16_t)din,
                     .bits = (uint8_t)bits, .channels = (uint8_t)channels, .frames = frames, .rate = made };
#if SOC_I2S_SUPPORTS_APLL
        p.apll = clk.clk_src == I2S_CLK_SRC_APLL;
#endif
        int ok = i2s_new_channel(&cc, dout >= 0 ? &p.tx : NULL, din >= 0 ? &p.rx : NULL) == ESP_OK;
        if (ok) {
            /* a variable: the ESP32's macro tests its width in a ?: of its own */
            i2s_data_bit_width_t width = bits == 16 ? I2S_DATA_BIT_WIDTH_16BIT : I2S_DATA_BIT_WIDTH_32BIT;
            i2s_std_config_t sc = {
                .clk_cfg = clk,
                .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(width, I2S_SLOT_MODE_STEREO),
                .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = (gpio_num_t)bclk, .ws = (gpio_num_t)ws,
                              .dout = dout >= 0 ? (gpio_num_t)dout : I2S_GPIO_UNUSED,
                              .din = din >= 0 ? (gpio_num_t)din : I2S_GPIO_UNUSED },
            };
            if (channels == 1) {
                if (p.tx) p.tx_conv = heap_caps_malloc(frames * fbytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                if (p.rx) p.rx_conv = heap_caps_malloc(frames * fbytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                ok = (!p.tx || p.tx_conv) && (!p.rx || p.rx_conv);
            }
            /* Nothing preloaded hands the driver every buffer but the first
               as free, so the first write needn't wait for one to be sent. */
            size_t none = 0;
            ok = ok && (!p.tx || i2s_channel_init_std_mode(p.tx, &sc) == ESP_OK)
                    && (!p.rx || i2s_channel_init_std_mode(p.rx, &sc) == ESP_OK)
                    && (!p.tx || i2s_channel_preload_data(p.tx, &none, 0, &none) == ESP_OK);
#if CONFIG_IDF_TARGET_ESP32
            if (ok && p.tx) I2S_LL_GET_HW(u)->lc_conf.out_eof_mode = 0;   /* see above */
#endif
            ok = ok && (!p.tx || i2s_channel_enable(p.tx) == ESP_OK)
                    && (!p.rx || i2s_channel_enable(p.rx) == ESP_OK);
            if (ok) {
                if (din >= 0 && din != dout) gpio_pulldown_en((gpio_num_t)din);
                s_i2s[u] = p;
                got = u;
            } else {
                if (p.tx) { i2s_channel_disable(p.tx); i2s_del_channel(p.tx); }
                if (p.rx) { i2s_channel_disable(p.rx); i2s_del_channel(p.rx); }
                heap_caps_free(p.tx_conv);
                heap_caps_free(p.rx_conv);
                i2s_pins_free(&p);
            }
        }
    }
    _lock_release(&s_i2s_lock);
    return got;
}

int32_t mg_i2s_rate(int32_t port) {
    return port >= 0 && port < I2S_UNITS && (s_i2s[port].tx || s_i2s[port].rx) ? s_i2s[port].rate : -1;
}

/* What is left of a wait that ends at `deadline` (INT64_MAX: none), in ms. */
static uint32_t i2s_ms_left(int64_t deadline) {
    if (deadline == INT64_MAX) return UINT32_MAX;
    int64_t left = (deadline - esp_timer_get_time()) / 1000;
    return left > 0 ? (uint32_t)left : 0;
}
static int64_t i2s_deadline(int32_t timeout_ms) {
    return timeout_ms < 0 ? INT64_MAX : esp_timer_get_time() + (int64_t)timeout_ms * 1000;
}

/* Sends `len` samples of `width` bits: the samples taken, or -1. */
static int32_t i2s_send(int32_t port, const void *data, int64_t len, int width, int32_t timeout_ms) {
    if (port < 0 || port >= I2S_UNITS || len < 0) return -1;
    _lock_acquire(&s_i2s_tx_lock[port]);
    i2sp_t *p = &s_i2s[port];
    int64_t took = -1;
    if (p->tx && p->bits == width) {
        int bytes = width / 8, ch = p->channels;
        size_t fb = 2u * (size_t)bytes;
        int64_t n = len / ch, done = 0, deadline = i2s_deadline(timeout_ms);
        if (n > INT32_MAX / 2) n = INT32_MAX / 2;
        while (done < n) {
            int64_t k = n - done < (int64_t)p->frames ? n - done : (int64_t)p->frames;
            const uint8_t *src = (const uint8_t *)data + done * ch * bytes;
            if (ch == 1) {                                 /* each sample in both slots */
                for (int64_t i = 0; i < k; i++) {
                    memcpy(p->tx_conv + i * fb, src + i * bytes, (size_t)bytes);
                    memcpy(p->tx_conv + i * fb + bytes, src + i * bytes, (size_t)bytes);
                }
                src = p->tx_conv;
            }
            size_t w = 0;
            i2s_channel_write(p->tx, src, (size_t)k * fb, &w, i2s_ms_left(deadline));
            done += (int64_t)(w / fb);
            if (w < (size_t)k * fb) break;                /* out of time */
        }
        if (done)
            p->quiet_us = esp_timer_get_time()
                        + ((int64_t)(I2S_DESC + 1) * p->frames + I2S_FIFO_BYTES / fb) * 1000000 / p->rate;
        took = done * ch;
    }
    _lock_release(&s_i2s_tx_lock[port]);
    return (int32_t)took;
}

/* Reads up to `len` samples of `width` bits: the samples read, or -1. */
static int32_t i2s_take(int32_t port, void *out, int64_t len, int width, int32_t timeout_ms) {
    if (port < 0 || port >= I2S_UNITS || len < 0) return -1;
    _lock_acquire(&s_i2s_rx_lock[port]);
    i2sp_t *p = &s_i2s[port];
    int64_t got = -1;
    if (p->rx && p->bits == width) {
        int bytes = width / 8, ch = p->channels;
        size_t fb = 2u * (size_t)bytes;
        int64_t n = len / ch, done = 0, deadline = i2s_deadline(timeout_ms);
        if (n > INT32_MAX / 2) n = INT32_MAX / 2;
        while (done < n) {
            int64_t k = n - done < (int64_t)p->frames ? n - done : (int64_t)p->frames;
            uint8_t *dst = (uint8_t *)out + done * ch * bytes;
            size_t r = 0;
            i2s_channel_read(p->rx, ch == 1 ? p->rx_conv : dst, (size_t)k * fb, &r, i2s_ms_left(deadline));
            int64_t f = (int64_t)(r / fb);
            if (ch == 1)                                   /* the left slot of each frame */
                for (int64_t i = 0; i < f; i++) memcpy(dst + i * bytes, p->rx_conv + i * fb, (size_t)bytes);
            done += f;
            if (r < (size_t)k * fb) break;
        }
        got = done * ch;
    }
    _lock_release(&s_i2s_rx_lock[port]);
    return (int32_t)got;
}

int32_t mg_i2s_write(int32_t port, mg_sl_i16 samples, int32_t timeout_ms) {
    return i2s_send(port, samples.data, samples.len, 16, timeout_ms);
}
int32_t mg_i2s_write32(int32_t port, mg_sl_i32 samples, int32_t timeout_ms) {
    return i2s_send(port, samples.data, samples.len, 32, timeout_ms);
}
int32_t mg_i2s_read(int32_t port, mg_sl_i16 out, int32_t timeout_ms) {
    return i2s_take(port, out.data, out.len, 16, timeout_ms);
}
int32_t mg_i2s_read32(int32_t port, mg_sl_i32 out, int32_t timeout_ms) {
    return i2s_take(port, out.data, out.len, 32, timeout_ms);
}

void mg_i2s_close(int32_t port) {
    _lock_acquire(&s_i2s_lock);
    if (port >= 0 && port < I2S_UNITS && (s_i2s[port].tx || s_i2s[port].rx)) i2s_free(port);
    _lock_release(&s_i2s_lock);
}

/* ---- interrupts: pin edges and timers, as events ------------------------
   Goose has no runtime function pointers, so no Goose code runs in an
   interrupt. The ISR (in IRAM, so flash writes don't hold it up) stamps
   each edge with esp_timer's microseconds and passes it on; event_wait()
   hands events to the program in order. A task asleep in event_wait()
   gets the event written into its own ev_wait_t and is woken on its
   task-notification slot EV_NOTE, so it has the event without taking
   s_ev_mux again; an event that finds no task asleep is queued. A binary
   semaphore woke the task before, and it then took s_ev_mux to dequeue:
   2 us of a wake that took 10 on the S3 and 12 on the WROOM, where C's
   FreeRTOS queue took 8 and 10 (docs/benchmarks/optimizations.md,
   section 14). Timers are hardware timers
   (GPTimer, one each, counting microseconds) whose alarm interrupts stamp
   and queue the same way. A timer's interrupt is taken on the core of the
   task that started it, which is the core of the task waiting when the
   program itself starts it and waits: the program then has the tick 12
   to 14 us after it was due, against 23 to 28 through esp_timer, whose
   callbacks run in a task on core 0 (tests/stress/timer_wake.goose). A
   full queue drops new events and counts them. Each pin also counts its
   edges, queue or not. Each edge costs the ISR 2-4 us: a pin edging at
   500 kHz starved the S3 into its interrupt watchdog, and 350 kHz hung the
   ESP32. So a pin that edges more than EV_STORM_EDGES times in
   EV_STORM_US (100 kHz) stops its own watch and queues an event of level
   -1. */
#define EV_KEEP 255             /* events the queue holds */
#define EV_QUEUE (EV_KEEP + 17) /* the ring: 16 more for watches the guard stops */
#define EV_TIMERS 4
#define EV_TIMER_BASE 1000
#define EV_STORM_US 10000
#define EV_STORM_EDGES 1000
/* `kept`: what the interrupt saw as it queued the event. Bit 0 is set if
   the interrupt's core kept its task: no task of a lower priority was
   running there for the waiting task to take the core from. The other
   bits are that core's number. ev_hand_over() reads it. */
typedef struct { int64_t us; int16_t src; int8_t level; uint8_t kept; } ev_t;
typedef struct { int64_t count, last_us, win_us; uint32_t win_n, debounce_us; uint8_t edges; } watch_t;
static ev_t s_ev[EV_QUEUE];
static volatile uint32_t s_ev_head, s_ev_tail;
static volatile int64_t s_ev_dropped;
static watch_t s_watch[SOC_GPIO_PIN_COUNT];
static gptimer_handle_t s_timer[EV_TIMERS];
static portMUX_TYPE s_ev_mux = portMUX_INITIALIZER_UNLOCKED;
static _lock_t s_ev_lock;
static ev_t s_ev_last;
static int s_isr_installed;
static uint8_t s_timer_on[EV_TIMERS];          /* under s_ev_mux, for callbacks in flight */

/* Tasks asleep in event_wait(), first come first served, under s_ev_mux.
   There are any only while the queue is empty: a task goes to sleep only
   when it finds the queue empty, and the next event goes to it. Each
   sleeps on its task-notification slot EV_NOTE (mg_sync's waits use slot
   0). */
#define EV_NOTE 1
#if CONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES <= EV_NOTE
#error "event_wait() sleeps on task-notification slot 1: CONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES must be 2 or more"
#endif
#define EV_WAITERS 4
/* A waiter's record is one of s_ev_slot, in internal RAM: the interrupt
   writes it with the flash cache off, when a worker's stack in PSRAM
   couldn't be written. A slot is its task's from the time it takes it,
   under s_ev_mux, until it has read the event; `task` is NULL while it is
   free. */
typedef struct { TaskHandle_t task; ev_t ev; volatile uint32_t handed; } ev_wait_t;
static DRAM_ATTR ev_wait_t s_ev_slot[EV_WAITERS];
static DRAM_ATTR ev_wait_t *s_ev_wait[EV_WAITERS];  /* the slots asleep, first asleep first */
static DRAM_ATTR uint32_t s_ev_nwait;

/* Takes `w` off the waiters; 0 if it wasn't on them. Under s_ev_mux. */
static int ev_unwait(ev_wait_t *w) {
    for (uint32_t i = 0; i < s_ev_nwait; i++)
        if (s_ev_wait[i] == w) {
            for (s_ev_nwait--; i < s_ev_nwait; i++) s_ev_wait[i] = s_ev_wait[i + 1];
            return 1;
        }
    return 0;
}

/* Callers hold s_ev_mux. */
static IRAM_ATTR void ev_push(int src, int level, int64_t us, int queue, BaseType_t *woken) {
    if (!queue) return;
    BaseType_t w = pdFALSE;
    ev_wait_t *t = NULL;
    if (s_ev_nwait) {                               /* the first task asleep */
        t = s_ev_wait[0];
        for (uint32_t i = 1; i < s_ev_nwait; i++) s_ev_wait[i - 1] = s_ev_wait[i];
        s_ev_nwait--;
    }
    if (t) {
        t->ev = (ev_t){ us, (int16_t)src, (int8_t)level, 0 };
        vTaskNotifyGiveIndexedFromISR(t->task, EV_NOTE, &w);
        t->ev.kept = (uint8_t)((unsigned)xPortGetCoreID() << 1 | (w == pdFALSE));
        /* last: a task woken on the other core waits for this, then returns */
        __atomic_store_n(&t->handed, 1, __ATOMIC_RELEASE);
        if (w) *woken = pdTRUE;
        return;
    }
    uint32_t used = (s_ev_head + EV_QUEUE - s_ev_tail) % EV_QUEUE;
    if (used >= (level < 0 ? EV_QUEUE - 1 : EV_KEEP)) { s_ev_dropped++; return; }
    uint32_t next = (s_ev_head + 1) % EV_QUEUE;
    s_ev[s_ev_head] = (ev_t){ us, (int16_t)src, (int8_t)level,
                              (uint8_t)((unsigned)xPortGetCoreID() << 1 | (w == pdFALSE)) };
    s_ev_head = next;
    if (w) *woken = pdTRUE;
}

static IRAM_ATTR void pin_isr(void *arg) {
    int pin = (int)(intptr_t)arg;
    int64_t us = esp_timer_get_time();
    /* the register itself: gpio_get_level() is in flash unless
       CONFIG_GPIO_CTRL_FUNC_IN_IRAM, and this handler runs with the cache off */
    int level = gpio_ll_get_level(GPIO_LL_GET_HW(0), (uint32_t)pin);
    BaseType_t woken = pdFALSE;
    portENTER_CRITICAL_ISR(&s_ev_mux);
    watch_t *w = &s_watch[pin];
    if (w->edges) {
        if (us - w->win_us >= EV_STORM_US) { w->win_us = us; w->win_n = 0; }
        if (++w->win_n > EV_STORM_EDGES) {                   /* too fast: stop */
            /* int_ena alone left the S3 re-entering at 1 MHz: stop the edge detection too */
            gpio_ll_intr_disable(GPIO_LL_GET_HW(0), (uint32_t)pin);
            gpio_ll_set_intr_type(GPIO_LL_GET_HW(0), (uint32_t)pin, GPIO_INTR_DISABLE);
            w->edges = 0;
            ev_push(pin, -1, us, 1, &woken);
        } else if (!w->debounce_us || us - w->last_us >= w->debounce_us) {
            w->last_us = us;
            w->count++;
            ev_push(pin, level, us, !(w->edges & 4), &woken);
        }
    }
    portEXIT_CRITICAL_ISR(&s_ev_mux);
    if (woken) portYIELD_FROM_ISR();
}

/* Drops a source's queued events, keeping the rest in order. Under s_ev_mux.
   An event already handed to a task asleep isn't queued: it came before
   the call, and that task returns it. */
static void ev_purge(int src) {
    uint32_t w = s_ev_tail;
    for (uint32_t r = s_ev_tail; r != s_ev_head; r = (r + 1) % EV_QUEUE)
        if (s_ev[r].src != src) { s_ev[w] = s_ev[r]; w = (w + 1) % EV_QUEUE; }
    s_ev_head = w;
}

uint8_t mg_pin_watch(int32_t pin, int32_t edges, int32_t debounce_us) {
    if (!GPIO_IS_VALID_GPIO(pin) || edges < 0 || edges > 7 || debounce_us < 0) return 0;
    _lock_acquire(&s_ev_lock);
    int ok = 1;
    if (!s_isr_installed) {
        esp_err_t e = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
        ok = e == ESP_OK || e == ESP_ERR_INVALID_STATE;          /* another driver's is fine */
        s_isr_installed = ok;
    }
    if (ok) {
        gpio_isr_handler_remove((gpio_num_t)pin);
        gpio_intr_disable((gpio_num_t)pin);
        int e = edges & 3;
        portENTER_CRITICAL(&s_ev_mux);
        if (e) s_watch[pin] = (watch_t){ .last_us = INT64_MIN / 2, .win_us = INT64_MIN / 2,
                                         .debounce_us = (uint32_t)debounce_us, .edges = (uint8_t)edges };
        else s_watch[pin].edges = 0;                              /* 0: stop; the count stays */
        ev_purge(pin);
        portEXIT_CRITICAL(&s_ev_mux);
        if (e) {
            gpio_input_enable((gpio_num_t)pin);                  /* an output pin can watch itself */
            ok = gpio_set_intr_type((gpio_num_t)pin, e == 1 ? GPIO_INTR_POSEDGE
                                    : e == 2 ? GPIO_INTR_NEGEDGE : GPIO_INTR_ANYEDGE) == ESP_OK
              && gpio_isr_handler_add((gpio_num_t)pin, pin_isr, (void *)(intptr_t)pin) == ESP_OK
              && gpio_intr_enable((gpio_num_t)pin) == ESP_OK;
            if (!ok) s_watch[pin].edges = 0;
        }
    }
    _lock_release(&s_ev_lock);
    return (uint8_t)ok;
}

int64_t mg_pin_count(int32_t pin) {
    if (!GPIO_IS_VALID_GPIO(pin)) return -1;
    portENTER_CRITICAL(&s_ev_mux);
    int64_t n = s_watch[pin].count;
    portEXIT_CRITICAL(&s_ev_mux);
    return n;
}

static IRAM_ATTR bool timer_cb(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *arg) {
    (void)t; (void)e;
    int k = (int)(intptr_t)arg;
    BaseType_t woken = pdFALSE;
    int64_t us = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_ev_mux);
    ev_push(EV_TIMER_BASE + k, 1, us, s_timer_on[k], &woken);
    portEXIT_CRITICAL_ISR(&s_ev_mux);
    return woken == pdTRUE;
}

/* Stops and frees a timer that got as far as `stage`: 1 made, 2 enabled,
   3 started. */
static void timer_free(gptimer_handle_t t, int stage) {
    if (stage >= 3) gptimer_stop(t);
    if (stage >= 2) gptimer_disable(t);
    gptimer_del_timer(t);
}

int32_t mg_timer_every(int32_t period_us) {
    if (period_us < 100) return -1;              /* an interrupt each period: the H7's limit too */
    int32_t got = -1;
    _lock_acquire(&s_ev_lock);
    for (int k = 0; k < EV_TIMERS; k++) {
        if (s_timer[k]) continue;
        portENTER_CRITICAL(&s_ev_mux);
        s_timer_on[k] = 1;
        portEXIT_CRITICAL(&s_ev_mux);
        /* The count starts again at each alarm, so ticks stay a whole
           number of periods apart however late an interrupt is taken. */
        gptimer_config_t c = { .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP,
                               .resolution_hz = 1000000 };
        gptimer_event_callbacks_t cb = { .on_alarm = timer_cb };
        gptimer_alarm_config_t a = { .alarm_count = (uint64_t)period_us, .reload_count = 0,
                                     .flags.auto_reload_on_alarm = true };
        gptimer_handle_t t = NULL;
        int stage = 0;
        if (gptimer_new_timer(&c, &t) == ESP_OK) stage = 1;
        if (stage == 1 && gptimer_register_event_callbacks(t, &cb, (void *)(intptr_t)k) == ESP_OK
            && gptimer_set_alarm_action(t, &a) == ESP_OK && gptimer_enable(t) == ESP_OK) stage = 2;
        if (stage == 2 && gptimer_start(t) == ESP_OK) stage = 3;
        if (stage < 3) {                             /* no hardware timer free, or it wouldn't start */
            if (stage) timer_free(t, stage);
            break;
        }
        s_timer[k] = t;
        got = EV_TIMER_BASE + k;
        break;
    }
    _lock_release(&s_ev_lock);
    return got;
}

void mg_timer_stop(int32_t id) {
    int k = id - EV_TIMER_BASE;
    if (k < 0 || k >= EV_TIMERS) return;
    _lock_acquire(&s_ev_lock);
    if (s_timer[k]) {
        portENTER_CRITICAL(&s_ev_mux);
        s_timer_on[k] = 0;                         /* a callback running now queues nothing */
        ev_purge(EV_TIMER_BASE + k);
        portEXIT_CRITICAL(&s_ev_mux);
        timer_free(s_timer[k], 3);
        s_timer[k] = NULL;
    }
    _lock_release(&s_ev_lock);
}

/* A task that waited for an event and didn't get its core when the event
   came: a task of its priority was running there, and FreeRTOS lets that
   one finish its time slice. If the other core is idle meanwhile, that
   task could have been there all along, but FreeRTOS only moves a task to
   an idle core at that core's tick, if the task isn't running at that
   moment; and once this task waits again, the other task has this core
   back. So every event comes up to a tick late, for as long as that lasts
   (tests/stress/timer_wake.goose, `busy_on1`). Here the other core is
   told to pick its next task now, while this task has this core, and
   this task goes on only once it has, or after EV_HAND_US. The next
   event finds this core idle. The other core took its task 6 to 35 us
   after the wake was found late on the S3 and 7 to 51 on the ESP32, the
   longest when it hadn't done so for a while; EV_HAND_US is twice that.
   Two things say a task was in the way. The event is more than
   EV_LATE_US old: one taken on an idle core reaches its task in 10 to
   13 us. And its interrupt, if it was on this core, found a task there
   it couldn't take the core from (`kept`). Age alone isn't enough: the
   first event after a pause took 33 to 36 us on the ESP32 with nothing
   else running, and in one build every event took 32
   (docs/benchmarks/optimizations.md, section 8). An interrupt on the
   other core can't tell what this core was doing, so there age decides.
   So the interrupt's answer comes first (ev_in_the_way()), and the clock
   is read only for a wake it doesn't clear: a read costs 0.6 to 0.9 us.
   A try can still find nothing to hand over: the task in the way was
   tied to this core, or is gone. It then waits its whole EV_HAND_US for
   nothing, so the next try comes no sooner than EV_HAND_AGAIN_US later,
   and twice as long after each try that fails as soon as it is allowed,
   up to EV_HAND_AGAIN_MAX_US. `now` is the time the caller found the
   wake late. */
#define EV_LATE_US 30
#define EV_HAND_US 100
#define EV_HAND_AGAIN_US 10000
#define EV_HAND_AGAIN_MAX_US 2560000
static inline int ev_in_the_way(unsigned kept) {
#if portNUM_PROCESSORS > 1
    return (BaseType_t)(kept >> 1) != xPortGetCoreID() || (kept & 1);
#else
    (void)kept;
    return 0;                               /* one core: nowhere to hand a task over to */
#endif
}
static void ev_hand_over(int64_t now) {
#if portNUM_PROCESSORS > 1
    static int64_t not_before;              /* one task waits for events, as a rule */
    static uint32_t again_us;
    BaseType_t me = xPortGetCoreID();
    if (now < not_before) return;
    TaskHandle_t idle = xTaskGetIdleTaskHandleForCore(!me);
    if (xTaskGetCurrentTaskHandleForCore(!me) != idle) return;
    vPortYieldOtherCore(!me);
    while (xTaskGetCurrentTaskHandleForCore(!me) == idle) {
        if (esp_timer_get_time() - now >= EV_HAND_US) {
            again_us = again_us && now - not_before < again_us
                     ? (again_us < EV_HAND_AGAIN_MAX_US ? again_us * 2 : EV_HAND_AGAIN_MAX_US)
                     : EV_HAND_AGAIN_US;
            not_before = now + again_us;
            return;
        }
    }
    again_us = 0;
#else
    (void)now;
#endif
}

int32_t mg_event_wait(int32_t timeout_ms) {
    int64_t until = timeout_ms < 0 ? INT64_MAX : esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    ev_wait_t *me = NULL;
    int waited = 0;
    for (;;) {
        int got = 0, asleep = 0;
        portENTER_CRITICAL(&s_ev_mux);
        if (s_ev_tail != s_ev_head) {
            s_ev_last = s_ev[s_ev_tail];
            s_ev_tail = (s_ev_tail + 1) % EV_QUEUE;
            got = 1;
        } else if (timeout_ms) {                    /* the next event comes to `me`, if a slot is free */
            for (int i = 0; i < EV_WAITERS && !me; i++)   /* a slot is taken while asleep or being read */
                if (!s_ev_slot[i].task) me = &s_ev_slot[i];
            if (me) {
                me->task = self;
                me->handed = 0;
                s_ev_wait[s_ev_nwait++] = me;
                asleep = 1;
            }
        }
        portEXIT_CRITICAL(&s_ev_mux);
        if (!got) {
            int64_t left = until - esp_timer_get_time();
            uint32_t woke = 0;
            if (asleep && left > 0) {
                TickType_t t = timeout_ms < 0 ? portMAX_DELAY
                             : (TickType_t)((left + 999) / 1000 / portTICK_PERIOD_MS + 1);
                woke = ulTaskNotifyTakeIndexed(EV_NOTE, pdTRUE, t);
                waited = 1;
            } else if (!asleep) {
                if (left <= 0) return -1;
                vTaskDelay(1);                      /* no slot free: look again at the next tick */
                continue;
            }
            if (!woke) {                            /* timed out, unless an event came just then */
                portENTER_CRITICAL(&s_ev_mux);
                int still = ev_unwait(me);
                if (still) { me->task = NULL; me = NULL; }
                portEXIT_CRITICAL(&s_ev_mux);
                if (still) {
                    if (until - esp_timer_get_time() <= 0) return -1;
                    continue;
                }
                ulTaskNotifyTakeIndexed(EV_NOTE, pdTRUE, 0);      /* the event's notification */
            }
            while (!__atomic_load_n(&me->handed, __ATOMIC_ACQUIRE)) {}  /* an interrupt on the other core finishing */
            s_ev_last = me->ev;
            __atomic_store_n(&me->task, NULL, __ATOMIC_RELEASE);        /* the slot is free */
            me = NULL;
            got = 1;
        }
        if (got) {
            if (waited && ev_in_the_way(s_ev_last.kept)) {
                int64_t now = esp_timer_get_time();
                if (now - s_ev_last.us > EV_LATE_US) ev_hand_over(now);
            }
            return s_ev_last.src;
        }
    }
}

int64_t mg_event_us(void) { return s_ev_last.us; }
int32_t mg_event_level(void) { return s_ev_last.level; }
int32_t mg_event_pending(void) {
    portENTER_CRITICAL(&s_ev_mux);
    int32_t n = (int32_t)((s_ev_head + EV_QUEUE - s_ev_tail) % EV_QUEUE);
    portEXIT_CRITICAL(&s_ev_mux);
    return n;
}
int64_t mg_event_dropped(void) {
    portENTER_CRITICAL(&s_ev_mux);                 /* 64 bits: two loads on these cores */
    int64_t n = s_ev_dropped;
    portEXIT_CRITICAL(&s_ev_mux);
    return n;
}

/* ---- CAN (TWAI) -----------------------------------------------------------
   Classic CAN on the chip's one TWAI controller, bus 0. ESP-IDF's driver
   hands received frames only to an ISR callback, which copies them into a
   ring here; it also keeps a pointer to each sent frame's data until the
   frame is done, so sending uses a pool of slots, each freed by the TX-done
   callback. Loopback is the driver's self test (no ACK needed) with the
   controller hearing its own frames: with tx == rx it needs no transceiver,
   as ESP-IDF's own tests do it. tx == rx is open-drain with the pull-up,
   so boards that each do that can share one wire as a bus, for testing.
   Listen-only reads error passive (REC 128): ESP-IDF sets that to keep an
   erratum from sending a dominant error frame. */
#define CAN_RXQ 64              /* frames the receive ring holds */
#define CAN_TXS 16              /* frames waiting to go out */
#define CAN_FLAG_EXT 1
#define CAN_FLAG_RTR 2
typedef struct { uint32_t id; uint8_t flags, len, data[8]; } can_frame_t;
static struct {
    twai_node_handle_t node;
    can_frame_t rx[CAN_RXQ + 1];
    volatile uint32_t rx_head, rx_tail;
    volatile int64_t dropped;
    twai_frame_t tx[CAN_TXS];
    uint8_t txbuf[CAN_TXS][8];
    volatile uint32_t tx_busy;              /* a bit per slot */
    SemaphoreHandle_t rx_sem, tx_sem;
    can_frame_t last;
    int mode;
} s_can;
static portMUX_TYPE s_can_mux = portMUX_INITIALIZER_UNLOCKED;
static _lock_t s_can_lock;

static IRAM_ATTR bool can_rx_cb(twai_node_handle_t h, const twai_rx_done_event_data_t *e, void *u) {
    (void)e; (void)u;
    uint8_t buf[8];
    twai_frame_t f = { .buffer = buf, .buffer_len = sizeof buf };
    if (twai_node_receive_from_isr(h, &f) != ESP_OK) return false;
    BaseType_t woken = pdFALSE;
    portENTER_CRITICAL_ISR(&s_can_mux);
    uint32_t next = (s_can.rx_head + 1) % (CAN_RXQ + 1);
    if (next == s_can.rx_tail) {
        s_can.dropped++;
    } else {
        can_frame_t *c = &s_can.rx[s_can.rx_head];
        c->id = f.header.id;
        c->flags = (uint8_t)((f.header.ide ? CAN_FLAG_EXT : 0) | (f.header.rtr ? CAN_FLAG_RTR : 0));
        c->len = (uint8_t)(f.header.dlc > 8 ? 8 : f.header.dlc);
        if (!f.header.rtr) for (int i = 0; i < c->len; i++) c->data[i] = buf[i];
        s_can.rx_head = next;
    }
    portEXIT_CRITICAL_ISR(&s_can_mux);
    xSemaphoreGiveFromISR(s_can.rx_sem, &woken);
    return woken == pdTRUE;
}

static IRAM_ATTR bool can_tx_cb(twai_node_handle_t h, const twai_tx_done_event_data_t *e, void *u) {
    (void)h; (void)u;
    int k = (int)(e->done_tx_frame - s_can.tx);
    BaseType_t woken = pdFALSE;
    if (k >= 0 && k < CAN_TXS) {
        portENTER_CRITICAL_ISR(&s_can_mux);
        s_can.tx_busy &= ~(1u << k);
        portEXIT_CRITICAL_ISR(&s_can_mux);
        xSemaphoreGiveFromISR(s_can.tx_sem, &woken);
    }
    return woken == pdTRUE;
}

int32_t mg_can_open(int32_t tx, int32_t rx, int32_t bitrate, int32_t mode) {
    if (!GPIO_IS_VALID_GPIO(rx) || bitrate <= 0 || mode < 0 || mode > 2 || !pin_free(rx) || (mode != 2 && !pin_free(tx))) return -1;
    if (mode != 2 && !GPIO_IS_VALID_OUTPUT_GPIO(tx)) return -1;
    int32_t got = -1;
    _lock_acquire(&s_can_lock);
    if (!s_can.node) {
        esp_log_level_set("esp_twai", ESP_LOG_NONE);   /* a bitrate it can't make: -1 says so */
        if (!s_can.rx_sem) s_can.rx_sem = xSemaphoreCreateBinary();
        if (!s_can.tx_sem) s_can.tx_sem = xSemaphoreCreateBinary();
        if (mode != 2) gpio_reset_pin((gpio_num_t)tx);
        if (rx != tx || mode == 2) gpio_reset_pin((gpio_num_t)rx);
        twai_onchip_node_config_t c = {
            .io_cfg = { .tx = mode == 2 ? GPIO_NUM_NC : (gpio_num_t)tx, .rx = (gpio_num_t)rx,
                        .quanta_clk_out = GPIO_NUM_NC, .bus_off_indicator = GPIO_NUM_NC },
            .bit_timing = { .bitrate = (uint32_t)bitrate },
            .fail_retry_cnt = -1,                 /* resend until acknowledged, as CAN does */
            .tx_queue_depth = CAN_TXS,
            .flags = { .enable_self_test = mode == 1, .enable_loopback = mode == 1,
                       .enable_listen_only = mode == 2 },
        };
        twai_event_callbacks_t cb = { .on_rx_done = can_rx_cb, .on_tx_done = can_tx_cb };
        twai_node_handle_t n = NULL;
        if (s_can.rx_sem && s_can.tx_sem && twai_new_node_onchip(&c, &n) == ESP_OK) {
            s_can.rx_head = s_can.rx_tail = 0;
            s_can.dropped = 0;
            s_can.tx_busy = 0;
            s_can.mode = mode;
            if (tx == rx && mode != 2) gpio_od_enable((gpio_num_t)tx);  /* a wire boards can share */
            if (twai_node_register_event_callbacks(n, &cb, NULL) == ESP_OK && twai_node_enable(n) == ESP_OK) {
                s_can.node = n;
                got = 0;
            } else {
                twai_node_delete(n);
            }
        }
    }
    _lock_release(&s_can_lock);
    return got;
}

uint8_t mg_can_send(int32_t bus, int32_t id, mg_sl_u8 data, int32_t flags, int32_t timeout_ms) {
    if (bus != 0 || !s_can.node || data.len < 0 || data.len > 8 || id < 0 || flags < 0 || flags > 3) return 0;
    if ((uint32_t)id > ((flags & CAN_FLAG_EXT) ? 0x1FFFFFFFu : 0x7FFu)) return 0;
    int64_t until = timeout_ms < 0 ? INT64_MAX : esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        int k = -1;
        portENTER_CRITICAL(&s_can_mux);
        for (int i = 0; i < CAN_TXS; i++)
            if (!(s_can.tx_busy >> i & 1)) { k = i; s_can.tx_busy |= 1u << i; break; }
        portEXIT_CRITICAL(&s_can_mux);
        if (k >= 0) {
            twai_frame_t *f = &s_can.tx[k];
            int rtr = flags & CAN_FLAG_RTR;
            memset(f, 0, sizeof *f);
            f->header.id = (uint32_t)id;
            f->header.ide = (flags & CAN_FLAG_EXT) != 0;
            f->header.rtr = rtr != 0;
            f->header.dlc = (uint16_t)data.len;
            if (!rtr) memcpy(s_can.txbuf[k], data.data, (size_t)data.len);
            f->buffer = s_can.txbuf[k];
            f->buffer_len = rtr ? 0 : (size_t)data.len;
            if (twai_node_transmit(s_can.node, f, 0) == ESP_OK) return 1;
            portENTER_CRITICAL(&s_can_mux);
            s_can.tx_busy &= ~(1u << k);
            portEXIT_CRITICAL(&s_can_mux);
            return 0;                                /* bus off, or listen-only */
        }
        int64_t left = until - esp_timer_get_time();
        if (left <= 0) return 0;
        TickType_t t = timeout_ms < 0 ? portMAX_DELAY : (TickType_t)((left + 999) / 1000 / portTICK_PERIOD_MS + 1);
        xSemaphoreTake(s_can.tx_sem, t);
    }
}

int32_t mg_can_receive(int32_t bus, mg_sl_u8 out, int32_t timeout_ms) {
    if (bus != 0 || !s_can.node) return -1;
    int64_t until = timeout_ms < 0 ? INT64_MAX : esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        int got = 0;
        portENTER_CRITICAL(&s_can_mux);
        if (s_can.rx_tail != s_can.rx_head) {
            s_can.last = s_can.rx[s_can.rx_tail];
            s_can.rx_tail = (s_can.rx_tail + 1) % (CAN_RXQ + 1);
            got = 1;
        }
        portEXIT_CRITICAL(&s_can_mux);
        if (got) {
            if (!(s_can.last.flags & CAN_FLAG_RTR))
                for (int i = 0; i < s_can.last.len && i < out.len; i++) out.data[i] = s_can.last.data[i];
            return s_can.last.len;
        }
        int64_t left = until - esp_timer_get_time();
        if (left <= 0) return -1;
        TickType_t t = timeout_ms < 0 ? portMAX_DELAY : (TickType_t)((left + 999) / 1000 / portTICK_PERIOD_MS + 1);
        xSemaphoreTake(s_can.rx_sem, t);
    }
}

int32_t mg_can_last_id(int32_t bus) { return bus == 0 ? (int32_t)s_can.last.id : -1; }
int32_t mg_can_last_flags(int32_t bus) { return bus == 0 ? s_can.last.flags : -1; }

int32_t mg_can_available(int32_t bus) {
    if (bus != 0 || !s_can.node) return 0;
    portENTER_CRITICAL(&s_can_mux);
    int32_t n = (int32_t)((s_can.rx_head + CAN_RXQ + 1 - s_can.rx_tail) % (CAN_RXQ + 1));
    portEXIT_CRITICAL(&s_can_mux);
    return n;
}

int64_t mg_can_dropped(int32_t bus) {
    if (bus != 0) return -1;
    portENTER_CRITICAL(&s_can_mux);
    int64_t n = s_can.dropped;
    portEXIT_CRITICAL(&s_can_mux);
    return n;
}

/* One filter: frames of the given kind (CAN_EXT in flags, or not) whose id
   matches `id` on the bits set in `mask`. All zero accepts everything. */
uint8_t mg_can_filter(int32_t bus, int32_t id, int32_t mask, int32_t flags) {
    if (bus != 0 || !s_can.node) return 0;
    int ext = (flags & CAN_FLAG_EXT) != 0;
    uint32_t lim = ext ? 0x1FFFFFFFu : 0x7FFu;
    if ((uint32_t)id & ~lim || (uint32_t)mask & ~lim) return 0;
    _lock_acquire(&s_can_lock);
    twai_mask_filter_config_t f = { .id = (uint32_t)id, .mask = (uint32_t)mask, .is_ext = ext };
    int ok = twai_node_disable(s_can.node) == ESP_OK;
    ok = ok && twai_node_config_mask_filter(s_can.node, 0, &f) == ESP_OK;
    ok = twai_node_enable(s_can.node) == ESP_OK && ok;
    _lock_release(&s_can_lock);
    return (uint8_t)ok;
}

static int can_info(int32_t bus, twai_node_status_t *st) {
    return bus == 0 && s_can.node && twai_node_get_info(s_can.node, st, NULL) == ESP_OK;
}
int32_t mg_can_state(int32_t bus) {
    twai_node_status_t st;
    return can_info(bus, &st) ? (int32_t)st.state : -1;
}
int32_t mg_can_tx_errors(int32_t bus) {
    twai_node_status_t st;
    return can_info(bus, &st) ? st.tx_error_count : -1;
}
int32_t mg_can_rx_errors(int32_t bus) {
    twai_node_status_t st;
    return can_info(bus, &st) ? st.rx_error_count : -1;
}

uint8_t mg_can_recover(int32_t bus) {
    if (bus != 0 || !s_can.node) return 0;
    return twai_node_recover(s_can.node) == ESP_OK;
}

/* The driver's ISR defers xEventGroupSetBitsFromISR to the timer task, and
   twai_node_delete frees that event group: closing right after a frame
   crashed the S3 in the timer task. A function queued behind those calls
   runs after them, so once it has run, the delete is safe. */
static void can_barrier(void *sem, uint32_t unused) { (void)unused; xSemaphoreGive((SemaphoreHandle_t)sem); }

void mg_can_close(int32_t bus) {
    if (bus != 0) return;
    _lock_acquire(&s_can_lock);
    if (s_can.node) {
        twai_node_transmit_wait_all_done(s_can.node, 100);   /* unacknowledged frames: give up */
        twai_node_disable(s_can.node);                       /* no more interrupts */
        xSemaphoreTake(s_can.tx_sem, 0);
        if (xTimerPendFunctionCall(can_barrier, s_can.tx_sem, 0, pdMS_TO_TICKS(100)) == pdPASS)
            xSemaphoreTake(s_can.tx_sem, pdMS_TO_TICKS(100));
        twai_node_delete(s_can.node);
        s_can.node = NULL;
        s_can.tx_busy = 0;
    }
    _lock_release(&s_can_lock);
}

/* ---- misc ---------------------------------------------------------------- */
#if SOC_TEMP_SENSOR_SUPPORTED
static temperature_sensor_handle_t s_tsens;

float mg_chip_temp_c(void) {
    if (!s_tsens) {
        temperature_sensor_config_t c = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&c, &s_tsens) != ESP_OK) return -273.0f;
        temperature_sensor_enable(s_tsens);
    }
    float t = 0;
    temperature_sensor_get_celsius(s_tsens, &t);
    return t;
}
#else
float mg_chip_temp_c(void) { return -273.0f; }     /* the classic ESP32 has none */
#endif

uint32_t mg_random(void) { return esp_random(); }
int32_t mg_free_heap(void) { return (int32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT); }
int32_t mg_cpu_mhz(void) { return CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ; }
int32_t mg_core_id(void) { return esp_cpu_get_core_id(); }
void mg_stack_report(void) { mg_stack_report_print(); }

/* The calling thread's priority, in steps above the one the main program
   and its workers start at (mg_main.c's task and pthread's default, both
   5). A thread that waits for events one step up takes its core from a
   worker the moment the event's interrupt wakes it, where at 0 it has the
   core at that core's next tick (docs/benchmarks/optimizations.md, section
   8). It stays up while it runs the program's code, so a worker on its
   core waits for it: that is the program's choice to make, not the port's.
   MG_PRIO_MAX keeps it under the tasks ESP-IDF runs its own work in
   (lwIP's at 18, esp_timer's at 22, WiFi's at 23). One above the top, on
   a board with PSRAM, mg_compat.c's reaper frees finished workers' stacks
   (MG_REAPER_PRIO): no task of the program's can hold it off. */
#define MG_PRIO_BASE 5
#define MG_PRIO_MAX 3
_Static_assert(CONFIG_PTHREAD_TASK_PRIO_DEFAULT == MG_PRIO_BASE, "workers start at MG_PRIO_BASE");
int32_t mg_task_priority(int32_t up) {
    if (up < 0) up = 0;
    if (up > MG_PRIO_MAX) up = MG_PRIO_MAX;
    vTaskPrioritySet(NULL, (UBaseType_t)(MG_PRIO_BASE + up));
    return up;
}
