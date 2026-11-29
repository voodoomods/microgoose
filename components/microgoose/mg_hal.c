// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose HAL: the hardware Goose programs reach through `extern fn`.
   Kept to plain scalar signatures so they cross the Goose/C boundary as-is. */
#include <string.h>
#include <sys/lock.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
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
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "microgoose.h"

static const char *TAG = "mg_hal";

/* ---- time ---------------------------------------------------------------- */
void mg_delay_ms(int32_t ms) {
    if (ms <= 0) { taskYIELD(); return; }
    vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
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

/* ---- WS2812 RGB LED via RMT ---------------------------------------------- */
static rmt_channel_handle_t s_rmt;
static rmt_encoder_handle_t s_enc;

void mg_rgb_init(int32_t pin) {
    if (s_rmt) return;
    rmt_tx_channel_config_t ch = {
        .gpio_num = (gpio_num_t)pin,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,   /* 0.1 us ticks */
        .mem_block_symbols = 64,
        .trans_queue_depth = 2,
    };
    if (rmt_new_tx_channel(&ch, &s_rmt) != ESP_OK) { ESP_LOGE(TAG, "rmt channel"); s_rmt = NULL; return; }
    rmt_bytes_encoder_config_t bc = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },
        .flags.msb_first = 1,
    };
    rmt_new_bytes_encoder(&bc, &s_enc);
    rmt_enable(s_rmt);
}

void mg_rgb(int32_t r, int32_t g, int32_t b) {
    if (!s_rmt) return;
    uint8_t grb[3] = { (uint8_t)g, (uint8_t)r, (uint8_t)b };
    rmt_transmit_config_t tc = { .loop_count = 0 };
    rmt_transmit(s_rmt, s_enc, grb, sizeof grb, &tc);
    rmt_tx_wait_all_done(s_rmt, 100);
    esp_rom_delay_us(60);   /* latch */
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
