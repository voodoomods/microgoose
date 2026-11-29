# Hardware API

`import mcu;` brings in `lib/mcu.goose`. Every function there is an
`extern fn` bound to a C function in the target's HAL:
`components/microgoose/mg_hal.c` on the ESP32s and `ports/stm32h7/src/mg_h7.c`
on the H7. The names are the same on every board. A function a board can't
support returns a harmless value instead of failing to build.

MicroGoose 0.1 called the module `esp`. `import esp;` still works and brings
in the same functions, but the build prints a note to switch to `import mcu;`.

## Time

| Function | Returns | Notes |
|---|---|---|
| `delay_ms(ms: i32)` | — | sleeps; on the ESP32s other tasks run meanwhile |
| `millis()` | `i64` | milliseconds since boot |
| `micros()` | `i64` | microseconds since boot |
| `yield_now()` | — | lets other tasks run (no-op on bare metal) |

## GPIO

| Function | Notes |
|---|---|
| `pin_output(pin: i32)` | |
| `pin_input(pin: i32, pull: i32)` | `PULL_NONE`, `PULL_UP`, `PULL_DOWN` |
| `pin_write(pin: i32, level: i32)` | 0 or 1 |
| `pin_read(pin: i32) -> i32` | 0 or 1 |

Pin numbers are the chip's GPIO numbers on the ESP32s. On the STM32 they are
`port × 16 + n` (PA0 = 0, PB0 = 16, …).

## On-board RGB LED (WS2812)

| Function | Notes |
|---|---|
| `rgb_init(pin: i32)` | ESP32s: drives a WS2812 through the RMT peripheral. H7: no-op |
| `rgb(r: i32, g: i32, b: i32)` | 0–255 each |

## Sensors and system

| Function | Returns | ESP32-S3 | ESP32 | STM32H7 |
|---|---|---|---|---|
| `adc_read_mv(pin: i32)` | `i32` | calibrated mV | calibrated mV | −1 |
| `chip_temp_c()` | `f32` | °C | −273 (no sensor) | NaN |
| `hw_random()` | `u32` | hardware RNG | hardware RNG | xorshift (not secure) |
| `free_heap()` | `i32` | bytes | bytes | bytes |
| `cpu_mhz()` | `i32` | 240 | 240 | 400 |
| `core_id()` | `i32` | 0 or 1 | 0 or 1 | 0 |

## Adding a binding

To add a binding, write one C function with plain scalar arguments:

```c
// components/microgoose/mg_hal.c
int32_t mg_hall_read(void) { return /* ... */ 0; }
```

and one line of Goose:

```rust
// lib/mcu.goose
extern fn hall_read() -> i32 = "mg_hall_read";
```

Goose passes integers, floats and flat structs to C unchanged, and slices as
`{data, len}`. Declare the C prototype in `include/microgoose.h` as well.
Every port must then provide the same symbol, even if only as a stub.
