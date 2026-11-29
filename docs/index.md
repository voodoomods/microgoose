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
microgoose run blinky/main.goose                 # build, flash, show the output
```

## Tested boards

Goose ships 32 sample programs. 26 of them can run on a microcontroller
(the rest open desktop windows or need over 8 MB of RAM). Every one that fits
a board prints exactly what it prints on a PC, byte for byte. That includes
files, stdin, JSON, a ray tracer, threads, and C called from Goose.

| Board | Core | Samples that run and match | App size | Overflow guard | Threads |
|---|---|---|---|---|---|
| ESP32-S3 | 2× Xtensa LX7, 240 MHz, 8 MB PSRAM | 24 / 24 | 185–250 KB | hardware watchpoints | both cores |
| ESP32 WROOM-32 | 2× Xtensa LX6, 240 MHz | **21 / 21** | 163–217 KB | hardware watchpoints | both cores |
| ESP32 WROVER-E | 2× Xtensa LX6, 240 MHz, PSRAM | 12 / 12 (earlier set) | 163–217 KB | hardware watchpoints | both cores |
| STM32H743 | Cortex-M7, 400 MHz | 20 / 20 | 33–73 KB | MPU regions | not yet |

The ones a board skips need more RAM than it has, or threads, which the H7
port doesn't have yet. [Findings](findings.md#conformance) lists them.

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
- **On the network.** `import net;` gives ESP32 programs WiFi, HTTP(S), an
  HTTP server, MQTT and sockets, and the board takes updates, SSH logins and
  SFTP over WiFi; see [Networking](networking.md).

## Status

MicroGoose is an experiment that works. It is not yet a product. The
pipeline, the four boards above and the overflow guards are tested. The
hardware API is small. Packaging (`pip install microgoose`) and more boards
are next. To get started, see [Getting started](getting-started.md).
