# MicroGoose

Embedded [Goose](https://github.com/aardappel/goose): an experiment that runs
stock Goose programs on microcontrollers. It is tested on the ESP32-S3,
ESP32 WROOM-32 and WROVER-E (all on ESP-IDF), and on an STM32H743 (bare
metal).

Goose compiles a whole program into a single C file plus a separately emitted
C runtime. MicroGoose leaves the Goose compiler alone. It adds a thin layer
underneath:

```
app.goose ──goose -o──▶ app.c ─┐
lib/esp.goose (extern fns)     ├─ mg.py fixes ─▶ ESP-IDF (PlatformIO) ─▶ firmware
goose --emit-runtime ─▶ runtime┘                  │
                                 components/microgoose:
                                   mg_compat.c  POSIX shim (mmap, signals, dl*)
                                   mg_hal.c     GPIO, RGB LED, ADC, temp, time
                                   mg_main.c    app_main → Goose main task
```

## Quick start

```bash
python -m pip install platformio            # once; pulls ESP-IDF + toolchain on first build
python mg.py run examples/hello.goose       # build, flash, show output
python mg.py run examples/blink.goose       # RGB LED + temperature sensor
python tests/conformance.py                 # stock Goose samples: PC vs board
python mg.py run examples/hello.goose --target h7   # STM32H743 via ST-Link (RTT console)
python tests/conformance.py --target h7
```

Targets: `s3` (default), `esp32` (WROOM-32 / WROVER-E) and `h7` (STM32H743
DevEBox, `ports/stm32h7/`). `MG_TARGET` sets the default.

`MG_PORT=COM5` selects the serial port for the ESP32 targets. Without it,
`mg.py` uses the single Espressif, CH343, CP210x or FTDI port it finds. It
skips CH340s, because Arduino clones use them, and asks you to choose when
there is more than one. `--reserve 32K` changes the size of each data stack.
The default is 16K.

## Writing hardware code

```goose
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

`lib/esp.goose` declares `extern fn`s that bind directly to C in
`components/microgoose/mg_hal.c`. Adding hardware means one C function plus
one `extern fn` line. Goose passes scalars and flat structs to C unchanged,
and slices as `{data, len}`.

Documentation lives in [`docs/`](docs/) and is built into the site at
[microgoose.dev](https://microgoose.dev). Run `mkdocs serve` to preview it locally.
[docs/findings.md](docs/findings.md) covers what works, what doesn't, and the
compiler bug this project turned up.

## Contributing

`main` only takes changes through pull requests that pass CI. CI runs lint,
unit tests, a 32-bit host conformance run, firmware builds for every target,
and a strict docs build. See [docs/contributing.md](docs/contributing.md).

## License

Apache-2.0. Goose itself is a separate project by its own authors, and
MicroGoose is not affiliated with it.
