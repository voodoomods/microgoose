---
hide:
  - navigation
---

# MicroGoose

**Run stock [Goose](https://github.com/aardappel/goose) programs on
microcontrollers.** You write ordinary Goose, the unmodified Goose compiler
turns it into C, and MicroGoose builds that C into firmware for your board.
Hardware is reached through one-line `extern fn` bindings.

```rust
import esp;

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
microgoose run blinky/main.goose                 # build, flash, show the output
```

## Tested boards

All twelve of Goose's stock samples tested print exactly what they print on
a PC, byte for byte, on every board below.

| Board | Core | Samples | App size | Overflow guard | Threads |
|---|---|---|---|---|---|
| ESP32-S3 | 2× Xtensa LX7, 240 MHz | 12 / 12 | 180–240 KB | hardware watchpoints | both cores |
| ESP32 WROOM-32 | 2× Xtensa LX6, 240 MHz | 12 / 12 | 163–217 KB | hardware watchpoints | both cores |
| ESP32 WROVER-E | 2× Xtensa LX6, 240 MHz, PSRAM | 12 / 12 | 163–217 KB | hardware watchpoints | both cores |
| STM32H743 | Cortex-M7, 400 MHz | 12 / 12 | 30–55 KB | MPU regions | — |

More detail on each is in [Boards](boards.md). The 8-bit Arduino Nano was
evaluated and is out of reach for stock Goose; [Findings](findings.md)
explains why.

## Why Goose fits small machines

- **No heap, no garbage collector.** Dynamic data lives on compiler-managed
  bump-pointer *data stacks*, so there are no allocator pauses and no
  fragmentation.
- **Memory is known at build time.** The compiler counts the data stacks a
  program needs, and MicroGoose prints the total before you flash.
- **One C file out.** Any C toolchain is a backend: ESP-IDF, STM32Cube,
  bare-metal newlib.
- **Plain C interop.** An `extern fn` is a direct call with no marshalling, so
  binding a peripheral takes one line of Goose and one C function.
- **Share-nothing threads with typed queues.** These map onto FreeRTOS tasks
  on both ESP32 cores.

## Status

MicroGoose is an experiment that works. It is not yet a product. The
pipeline, the four boards above and the overflow guards are tested. The
hardware API is small. Packaging (`pip install microgoose`) and more boards
are next. To get started, see [Getting started](getting-started.md).
