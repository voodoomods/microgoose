// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 voodoomods
/* MicroGoose HAL: the hardware Goose programs reach through `extern fn`.
   Kept to plain scalar signatures so they cross the Goose/C boundary as-is. */
#include <string.h>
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

/* ---- ADC ----------------------------------------------------------------- */
static adc_oneshot_unit_handle_t s_adc[2];
static adc_cali_handle_t s_cali[2];

int32_t mg_adc_read_mv(int32_t pin) {
    adc_unit_t unit;
    adc_channel_t chan;
    if (adc_oneshot_io_to_channel(pin, &unit, &chan) != ESP_OK) return -1;
    if (!s_adc[unit]) {
        adc_oneshot_unit_init_cfg_t uc = { .unit_id = unit };
        if (adc_oneshot_new_unit(&uc, &s_adc[unit]) != ESP_OK) return -1;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED          /* S3, C3, C6, ... */
        adc_cali_curve_fitting_config_t cc = { .unit_id = unit, .atten = ADC_ATTEN_DB_12,
                                               .bitwidth = ADC_BITWIDTH_DEFAULT };
        adc_cali_create_scheme_curve_fitting(&cc, &s_cali[unit]);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED         /* classic ESP32 */
        adc_cali_line_fitting_config_t lc = { .unit_id = unit, .atten = ADC_ATTEN_DB_12,
                                              .bitwidth = ADC_BITWIDTH_DEFAULT };
        adc_cali_create_scheme_line_fitting(&lc, &s_cali[unit]);
#endif
    }
    adc_oneshot_chan_cfg_t cfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_config_channel(s_adc[unit], chan, &cfg);
    int raw = 0, mv = -1;
    if (adc_oneshot_read(s_adc[unit], chan, &raw) != ESP_OK) return -1;
    if (s_cali[unit] && adc_cali_raw_to_voltage(s_cali[unit], raw, &mv) == ESP_OK) return mv;
    return raw;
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
