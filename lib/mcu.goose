// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// MicroGoose: the board's hardware for Goose programs. `import mcu;`
// The names are the same on every board. Each extern binds straight to a C
// function in the board's HAL: components/microgoose/mg_hal.c on the ESP32s,
// ports/stm32h7/src/mg_h7.c on the STM32H7.

// --- time ---------------------------------------------------------------
extern fn delay_ms(ms: i32) = "mg_delay_ms";     // sleeps the task (other tasks run)
extern fn millis() -> i64 = "mg_millis";          // since boot
extern fn micros() -> i64 = "mg_micros";
extern fn yield_now() = "mg_yield";

// --- GPIO ---------------------------------------------------------------
let PULL_NONE = 0;
let PULL_UP = 1;
let PULL_DOWN = 2;
extern fn pin_output(pin: i32) = "mg_pin_output";
extern fn pin_input(pin: i32, pull: i32) = "mg_pin_input";
extern fn pin_write(pin: i32, level: i32) = "mg_pin_write";
extern fn pin_read(pin: i32) -> i32 = "mg_pin_read";

// --- on-board WS2812 RGB LED (GPIO48 on DevKitC-1 v1.0, GPIO38 on v1.1) ---
extern fn rgb_init(pin: i32) = "mg_rgb_init";
extern fn rgb(r: i32, g: i32, b: i32) = "mg_rgb";

// --- sensors and system -------------------------------------------------
extern fn adc_read_mv(pin: i32) -> i32 = "mg_adc_read_mv";
extern fn chip_temp_c() -> f32 = "mg_chip_temp_c";
extern fn hw_random() -> u32 = "mg_random";
extern fn free_heap() -> i32 = "mg_free_heap";
extern fn cpu_mhz() -> i32 = "mg_cpu_mhz";
extern fn core_id() -> i32 = "mg_core_id";
