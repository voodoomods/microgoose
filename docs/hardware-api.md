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

## ADC

| Function | Returns |
|---|---|
| `adc_read_mv(pin: i32)` | the pin's voltage in mV |
| `adc_read_raw(pin: i32)` | the reading, 0 to 2^`adc_bits()` − 1 |
| `adc_to_mv(pin: i32, raw: i32)` | a raw reading of that pin in mV |
| `adc_average_mv(pin: i32, n: i32)` | the mean of `n` readings in mV, steadier than one |
| `adc_bits()` | 12 on the ESP32s, 16 on the H7 |
| `adc_range(pin: i32, max_mv: i32)` | sets the narrowest range that reaches `max_mv`; returns its top in mV |
| `adc_capture(pin: i32, rate_hz: i32, out: u16[:])` | fills `out` with raw readings `rate_hz` apart; returns the rate it kept, in Hz |

Every call returns −1 on a pin without an ADC.

| | ESP32-S3 | ESP32 | STM32H7 |
|---|---|---|---|
| Pins | GPIO1–10 (ADC1), 11–20 (ADC2) | GPIO32–39 (ADC1); 0, 2, 4, 12–15, 25–27 (ADC2) | PA0–PA7, PB0, PB1, PC0, PC1, PC4, PC5 (pins 0–7, 16, 17, 32, 33, 36, 37) |
| Ranges (`adc_range`) | 950, 1250, 1750, 3100 mV | 950, 1250, 1750, 2450 mV | 0 to VDDA, measured |
| mV from | the chip's eFuse calibration | the chip's eFuse calibration | VDDA, measured against the factory-calibrated VREFINT |
| Fastest capture | about 21 kHz | about 21 kHz | about 230 kHz |

Each pin starts at full range. The classic ESP32 reads nothing below about
130 mV: lower voltages read as raw 0. Narrowing the range reads small voltages more
finely: a 1 V signal on the 1250 mV range uses most of the 12 bits.

On the classic ESP32, ADC2 belongs to WiFi while WiFi runs: reads on ADC2
pins return −1 in a networked program. Use the ADC1 pins (GPIO32–39) there.

`adc_capture` paces its readings with the microsecond clock, polling the
ADC, so it holds the program until `out` is full. If the ADC can't keep up,
the readings come back to back and the call returns the rate it reached.
`adc_to_mv` turns them into millivolts:

```goose
var wave: u16[>..] = [];
for i in 500 { wave.push(0); }
let hz = adc_capture(34, 10000, wave);   // 50 ms of GPIO34 at 10 kHz
print(hz, " Hz, first ", adc_to_mv(34, wave[0] as i32), " mV");
```

## DAC

| Function | Notes |
|---|---|
| `dac_write(pin: i32, value: i32)` | 0 to 2^`dac_bits()` − 1; `false` on a pin without a DAC |
| `dac_write_mv(pin: i32, mv: i32)` | the same, in mV |
| `dac_off(pin: i32)` | stops driving the pin |
| `dac_bits()` | 8 on the ESP32, 12 on the H7, 0 on the ESP32-S3 |

| | ESP32-S3 | ESP32 | STM32H7 |
|---|---|---|---|
| Pins | none | GPIO25, GPIO26 | PA4, PA5 (pins 4 and 5) |
| Output | — | 0 to about 3.3 V | about 20 mV to VDDA; most linear from 0.2 V to VDDA − 0.2 V |

A DAC pin can be read back with the ADC, without a wire: GPIO25 and 26 are
ADC2 pins on the ESP32, and PA4 and PA5 are ADC1 pins on the H7.
[`examples/analog.goose`](https://github.com/voodoomods/microgoose/blob/main/examples/analog.goose)
does this.

## PWM

| Function | Notes |
|---|---|
| `pwm_start(pin: i32, freq_hz: i32)` | starts a square wave, low until a duty is set; returns the frequency the hardware hit, or −1 |
| `pwm_duty(pin: i32, duty: f32)` | the share of each period spent high: 0.0 to 1.0 |
| `pwm_pulse_us(pin: i32, us: i32)` | the high time of each period instead: servos take 1000–2000 µs at 50 Hz |
| `pwm_stop(pin: i32)` | ends the wave; the pin stays an output, low |

```goose
pwm_start(4, 50);          // a servo on GPIO4
pwm_pulse_us(4, 1500);     // to its middle
```

| | ESP32-S3 | ESP32 | STM32H7 |
|---|---|---|---|
| Pins | any output GPIO | any output GPIO | PA0–PA3, PA5–PA8, PA15, PB0, PB1, PB3–PB11, PC6–PC9, PD12–PD15, PE9, PE11, PE13, PE14 |
| At once | 8 pins, 4 frequencies | 8 pins, 4 frequencies | one frequency per timer (TIM1–TIM4) |
| Frequencies | 2 Hz to 40 MHz | 1 Hz to 40 MHz | about 0.05 Hz to 100 MHz |
| Duty steps | 80 MHz / freq, at most 2^14 | 80 MHz / freq, at most 2^20 | 200 MHz / freq |

The returned frequency can differ a little from the one asked for: 998 Hz
for 1000 on the ESP32. Pins started at the same frequency share a timer. On
the ESP32s a fifth frequency returns −1 while four run. On the H7 the pins
of one timer share its frequency, so starting one at another frequency
returns −1 while the others run. Pins on one timer channel (PA0, PA5 and
PA15 are all TIM2 channel 1) can't run at once. Calling `pwm_start` on a
running pin changes its frequency.

| H7 timer | Pins (channels 1, 2, 3, 4) |
|---|---|
| TIM1 | PA8 or PE9, PE11, PE13, PE14 |
| TIM2 (32-bit) | PA0, PA5 or PA15; PA1 or PB3; PA2 or PB10; PA3 or PB11 |
| TIM3 | PA6, PB4 or PC6; PA7, PB5 or PC7; PB0 or PC8; PB1 or PC9 |
| TIM4 | PB6 or PD12; PB7 or PD13; PB8 or PD14; PB9 or PD15 |

A new duty or frequency takes effect at the end of the current period, so
at low frequencies it shows only after a while.

`pin_read()` reads a PWM pin's level, so a program can check its own wave
without a wire.
[`examples/pwm.goose`](https://github.com/voodoomods/microgoose/blob/main/examples/pwm.goose)
measures the frequency and duty that way.

## Sensors and system

| Function | Returns | ESP32-S3 | ESP32 | STM32H7 |
|---|---|---|---|---|
| `chip_temp_c()` | `f32` | °C | −273 (no sensor) | °C, from the factory calibration |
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
