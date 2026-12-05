---
description: >-
  MicroGoose compiles unmodified Goose programs into native firmware for
  ESP32, ESP32-S3, STM32H7 and Raspberry Pi Pico 2 W microcontrollers:
  C-level float speed, hardware-guarded memory, FreeRTOS threads, WiFi,
  MQTT, CAN and signed OTA updates. Open source, Apache-2.0.
title: MicroGoose
hide:
  - navigation
  - toc
---

<div class="mg-hero" markdown>
<img class="mg-hero__logo" src="assets/logo.webp" width="384" height="384" alt="The MicroGoose logo: a goose sitting on a microcontroller chip" fetchpriority="high">
<div class="mg-hero__text" markdown>

<h1>MicroGoose: the Goose language on microcontrollers</h1>

<p class="mg-hero__lead">Write firmware in the <a href="https://github.com/aardappel/goose">Goose programming language</a>. MicroGoose compiles unmodified Goose into native firmware for <strong>ESP32</strong>, <strong>ESP32-S3</strong>, <strong>STM32H7</strong> and <strong>Raspberry Pi Pico 2 W</strong> microcontrollers, with memory sized at build time, hardware-guarded data stacks, FreeRTOS threads, WiFi, MQTT, CAN and signed over-the-air updates.</p>

[Get started](getting-started.md){ .md-button .md-button--primary }
[Tutorials](tutorials/index.md){ .md-button }
[For engineering teams](evaluate.md){ .md-button }
[View on GitHub](https://github.com/voodoomods/microgoose){ .md-button }

</div>
</div>

<div class="mg-stats" markdown>
<div class="mg-stat"><strong>1.00×</strong><span>C's time on double-precision Mandelbrot, ESP32-S3 (<a href="benchmarks/results/">results</a>)</span></div>
<div class="mg-stat"><strong>67 / 67</strong><span>stock Goose sample runs that print byte for byte what the PC prints</span></div>
<div class="mg-stat"><strong>10–579×</strong><span>faster than MicroPython 1.29 on the compute benchmarks, ESP32-S3</span></div>
<div class="mg-stat"><strong>Apache-2.0</strong><span>MicroGoose and the Goose compiler alike, with a patent grant</span></div>
</div>

## Firmware in a few lines

```rust
import mcu;

fn main() {
    rgb_init(48);
    for i: i32 in 10 {
        rgb(if i % 2 == 0 { 32 } else { 0 }, 0, 0);
        print("t=", millis(), " temp=", chip_temp_c());
        delay_ms(250);
    }
}
```

```bash
pip install microgoose
microgoose new blinky --example blink
microgoose run blinky/main.goose                 # build, flash, show the output (ESP32-S3)
```

Or open the `blinky` folder in VS Code, which checks the program as you
type, and press **Ctrl+Shift+B** to do the same:
[Start here: VS Code](tutorials/vscode.md) sets it up.

If your shell can't find `microgoose` after the install, or pip refuses to
install it, [Getting started](getting-started.md#install) has the fix for
each. It also has the first steps on the other boards. New to
microcontrollers, or to Goose? The [tutorials](tutorials/index.md) go step
by step, with a board or without one.

## See it run, no board needed

<figure class="mg-shot" markdown>
<img src="assets/velxio-traffic.webp" width="1600" height="884" loading="lazy" alt="A MicroGoose traffic light running in the Velxio browser simulator: an ESP32 wired to red, yellow and green LEDs and a button, with the red LED lit and the serial monitor showing the program's output">
<figcaption markdown>The [traffic light example](https://github.com/voodoomods/microgoose/blob/main/examples/velxio/traffic/main.goose), built with `microgoose velxio` and running in the [Velxio](boards.md#in-a-browser-velxio) browser simulator. The button is a pin interrupt that cuts green short.</figcaption>
</figure>

```bash
microgoose new lights --example velxio/traffic
microgoose velxio lights/main.goose        # writes the firmware and circuit Velxio loads
```

## Why teams look at MicroGoose

<div class="grid cards" markdown>

-   :material-speedometer:{ .lg } **Native speed, no interpreter**

    ---

    Goose compiles to one C file, and the board's own GCC builds it.
    Double-precision loops and multicore scaling run within 4% of
    hand-written C on the same chips. [Benchmarks](benchmarks/results.md)

-   :material-memory:{ .lg } **Memory you know before you flash**

    ---

    No heap, no garbage collector, no allocator pauses. The compiler counts
    the data stacks a program needs, and MicroGoose prints the total
    before it builds. [How it works](how-it-works.md#data-stacks)

-   :material-shield-check:{ .lg } **Faults caught by hardware**

    ---

    Data stack overflows trap on the first store past the end, through
    watchpoints on the ESP32s and MPU regions on the STM32H7. A worker's
    out-of-bounds write ends that worker, not the device.
    [Findings](findings.md#overflow-protection)

-   :material-chip:{ .lg } **The peripherals products use**

    ---

    GPIO, ADC, DAC, PWM, UART, I2C, SPI, CAN (TWAI and FDCAN) and pin and
    timer interrupts, with the same names on every board. A new binding is
    one C function and one line of Goose. [Hardware API](hardware-api.md)

-   :material-wifi:{ .lg } **Connected and updatable**

    ---

    WiFi, HTTPS, an HTTP server, MQTT, TCP and UDP. Updates over WiFi are
    signed, written to the spare slot, and rolled back if the new firmware
    can't come up. Ed25519
    SSH and SFTP are built in. [Networking](networking.md)

-   :material-check-decagram:{ .lg } **Verified on every change**

    ---

    CI builds every target, runs Goose's own samples on emulated chips
    (QEMU, Renode and picoem), diffs them byte for byte against the PC, and checks
    the hardware overflow guards. [Contributing](contributing.md#what-ci-checks)

</div>

## Tested boards

Goose ships 32 sample programs. 26 of them can run on a microcontroller
(the rest open desktop windows or need over 8 MB of RAM). Every one that fits
a board prints exactly what it prints on a PC, byte for byte. That includes
files, stdin, JSON, a ray tracer, threads, and C called from Goose.

| Board | Core | Samples that run and match | App size | Overflow guard | Threads |
|---|---|---|---|---|---|
| ESP32-S3 | 2× Xtensa LX7, 240 MHz, 8 MB PSRAM | **24 / 24** | 214–279 KB | hardware watchpoints | both cores |
| ESP32 WROOM-32 | 2× Xtensa LX6, 240 MHz | **21 / 21** | 200–253 KB | hardware watchpoints | both cores |
| ESP32 WROVER-E | 2× Xtensa LX6, 240 MHz, PSRAM | **21 / 21** | 203–260 KB | hardware watchpoints | both cores |
| STM32H743 | Cortex-M7, 400 MHz, hardware FPU | **22 / 22** | 38–78 KB | MPU regions | one core, FreeRTOS |
| Raspberry Pi Pico 2 W (early port) | Cortex-M33, 150 MHz, single-precision FPU | **22 / 22** | 61–101 KB | MPU regions | one core, FreeRTOS |

The samples a board skips need more RAM than it has;
[Findings](findings.md#conformance) lists them. Each board's details are in
[Boards](boards.md). Any 32-bit MCU with about 64 KB of flash and 64 KB of
RAM is a candidate for a port ([Adding a board](boards.md#adding-a-board)).
The 8-bit Arduino Nano is out of reach for stock Goose, and
[Findings](findings.md#arduino-nano-atmega328p-not-feasible) explains why.

## Performance, wins and losses

MicroGoose is measured against optimized C, Rust (Embassy), TinyGo and
MicroPython running the same algorithms on the same boards, with every
result published, losses included. Goose's time divided by C's (lower is
better):

<figure class="mg-chart" markdown="0">
--8<-- "docs/benchmarks/charts/vs-c.svg"
</figure>

??? note "The same figures as a table"

    | Benchmark | ESP32-S3 | ESP32 WROOM-32 | ESP32 WROVER-E | STM32H743 (vs C with FPU) | Pico 2 W |
    |---|---|---|---|---|---|
    | Mandelbrot, `f64` | 1.00 | 1.00 | 1.00 | 1.04 | 1.02 |
    | CRC-32 | **0.90** | **0.89** | **0.89** | **0.69** | 1.17 |
    | Typed queue, 2,000 messages | **0.81** | **0.61** | **0.63** | 1.35 | **0.87** |
    | Matrix multiply, `f32` | 1.31 | 1.37 | 1.37 | 1.01 | 1.12 |
    | Heapsort | 1.93 | 1.94 | 1.92 | 2.12 | 1.52 |
    | Spawn and join a worker | 1.71 | 1.60 | 1.62 | **0.66** | 1.01 |

Where Goose is slower, the gap is published with it, with what is known
of its cause. Heapsort takes about twice C's time on the ESP32s and the
H7, and 1.5 times on the Pico 2 W: Goose indexes arrays with 64-bit
integers, and in C on the ESP32s and the H7, 64-bit indexes alone take
1.5 to 1.8 times as long. On the ESP32s, matrix multiply's remaining gap
is C's fused multiply-add, which Goose doesn't emit. On the Pico 2 W,
CRC-32 takes 1.17 times C's time: Goose counts its inner loop in a 64-bit
integer, and the compiler then spends a cycle more on each bit. The [methodology](benchmarks/methodology.md)
says how each number is taken, the [results](benchmarks/results.md) link
every run's raw data, the [optimizations](benchmarks/optimizations.md)
log what each change gained and cost, and the
[report](benchmarks/report.md) sums it up.

## Where it fits

- **Connected devices and sensors** on the ESP32 family: WiFi, MQTT,
  HTTPS, files that survive a reset, and updates over the air without a
  cable.
- **CAN bus tools, test fixtures and lab equipment**: CAN on all three
  boards, interrupts, UART, I2C and SPI, with output you can diff in CI.
- **Firmware for teams that want a higher-level language** without a
  garbage collector or an interpreter on the chip.
- **Evaluation without hardware**: the same firmware image runs in QEMU,
  Renode or picoem, and in the [Velxio](boards.md#in-a-browser-velxio) browser
  simulator with LEDs, buttons and servos.

## Status

MicroGoose is at version 0.2, released as alpha software. The compiler
pipeline, the boards above, the overflow guards and the APIs on these
pages are tested on hardware and in CI. It has no safety certification, and
APIs may change before 1.0. [For engineering teams](evaluate.md) sets out
what is ready, what is not, and how to evaluate it in a day.
