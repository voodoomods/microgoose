# MicroGoose

Run [Goose](https://github.com/aardappel/goose) language programs on
microcontrollers. You write ordinary Goose, the unmodified Goose compiler
turns it into C, and MicroGoose builds that C into firmware for your board.

Tested on the ESP32-S3, the ESP32 WROOM-32 and WROVER-E (ESP-IDF), and the
STM32H743 (FreeRTOS). 26 of Goose's 32 stock samples can run on a
microcontroller. Every one that fits a board's memory prints exactly what it
prints on a PC: 24 of 24 on the S3, 21 of 21 on the WROOM-32, and 22 of 22
on the H7.

## Install

```bash
pip install microgoose
```

On first use, MicroGoose downloads the Goose compiler v2026.4 from its
official release and checks its SHA-256. The first build for each board
fetches that board's toolchain through PlatformIO, which takes a few minutes.

## Quick start

```bash
microgoose new blinky --example blink
microgoose run blinky/main.goose                 # ESP32-S3 (the default target)
microgoose run blinky/main.goose --target esp32  # WROOM-32 / WROVER-E
microgoose run blinky/main.goose --target h7     # STM32H743 over ST-Link
```

`run` compiles, builds the firmware, flashes it, then shows the board's
output until the program exits. `build` stops after the firmware.
`--reserve 32K` changes the size of each data stack (the default is 16K).
`--data data/` gives the program files to `read_file`, and `--stdin
input.txt` gives `read_line` its input. `MG_PORT=COM5` picks the serial
port when there is more than one. With no board, `--emulate` runs the same
firmware in an emulator of the chip: Espressif's QEMU for the ESP32s,
[Renode](https://renode.io) for the H7. To watch the pins as well,
`microgoose velxio` builds for [Velxio](https://velxio.dev), which runs an
ESP32 in the browser wired to LEDs, buttons, knobs and servos; the
`velxio/` examples come with their circuits.

## Writing hardware code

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

`import mcu;` provides time, GPIO, interrupts, PWM, UART, I2C, SPI and CAN, the RGB LED, the
ADC and DAC, the chip temperature and system information. Each function is a one-line `extern fn` bound
directly to C, so adding a peripheral means one C function plus one line of
Goose.

On the ESP32s, `import net;` adds WiFi, `.local` names, NTP time, an HTTP
and HTTPS client, an HTTP server the program answers itself, MQTT, and TCP
and UDP sockets. Save your network once with `microgoose wifi YOUR-SSID`; after one
USB flash, `microgoose run main.goose --ota` updates the board over WiFi and
shows its output from there. `microgoose ssh` logs in to the board (a small
shell: `ls`, `cat`, `log`, `info`, `restart`) and `microgoose sftp` moves
files in and out of it, with a key the PC makes for itself. Files a program
or SFTP writes under `flash/` survive resets and new firmware.

## How it works

```
app.goose ──goose -o──▶ app.c ──┐
lib/mcu.goose (extern fns)      ├─ fixes ─▶ PlatformIO ─▶ firmware
goose --emit-runtime ─▶ runtime ┘               │
                                  port: POSIX shim, HAL, main
```

Goose has no heap: dynamic data lives on bump-pointer *data stacks*.
MicroGoose sizes those stacks to fit SRAM. It guards the end of each one with
whatever the chip has: hardware watchpoints on the ESP32s, MPU regions on the
STM32. It also applies two source fixes, one for Goose's 64-bit struct
layout and one for an Xtensa GCC calling-convention bug this project found.

## Documentation

- [Getting started](https://github.com/voodoomods/microgoose/blob/main/docs/getting-started.md)
- [Boards](https://github.com/voodoomods/microgoose/blob/main/docs/boards.md)
- [Hardware API](https://github.com/voodoomods/microgoose/blob/main/docs/hardware-api.md)
- [Networking](https://github.com/voodoomods/microgoose/blob/main/docs/networking.md)
- [How it works](https://github.com/voodoomods/microgoose/blob/main/docs/how-it-works.md)
- [Findings](https://github.com/voodoomods/microgoose/blob/main/docs/findings.md): what works,
  what doesn't (the Arduino Nano), and the compiler bug

The same pages will be published at [microgoose.dev](https://microgoose.dev).

## Developing MicroGoose

```bash
git clone https://github.com/voodoomods/microgoose && cd microgoose
pip install -e . -r requirements-dev.txt
microgoose run examples/hello.goose     # builds in the checkout; `python -m microgoose` works uninstalled
python -m pytest && ruff check .
```

`main` only takes changes through pull requests that pass CI. CI runs lint,
unit tests, a 32-bit host conformance run, firmware builds for every target,
an install test of the built package, and a strict docs build. See
[Contributing](https://github.com/voodoomods/microgoose/blob/main/docs/contributing.md).

## License

MicroGoose's code is licensed under Apache-2.0 and is © 2026 VoodooMods. If
you redistribute it, keep the [NOTICE](https://github.com/voodoomods/microgoose/blob/main/NOTICE)
file.

Goose is a separate project by its own authors, and MicroGoose is not
affiliated with it. MicroGoose downloads Goose; it does not redistribute it.
