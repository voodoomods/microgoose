# Getting started

## What you need

- Python 3.10 or newer.
- The Goose compiler, v2026.4. Unpack the
  [release](https://github.com/aardappel/goose/releases/tag/v2026.4) for your
  OS into `tools/goose/`, or point the `GOOSE` environment variable at the
  `goose` binary.
- One of the [supported boards](boards.md). For the STM32H7 you also need an
  ST-Link.

```bash
git clone https://github.com/voodoomods/microgoose
cd microgoose
python -m pip install -r requirements-dev.txt
```

The first build of each target downloads its toolchain through PlatformIO:
ESP-IDF for the ESP32s and arm-none-eabi-gcc for the STM32. That takes a few
minutes. Later builds are incremental.

## Your first program

```bash
python mg.py run examples/hello.goose                 # ESP32-S3 (default target)
python mg.py run examples/hello.goose --target esp32  # WROOM-32 / WROVER-E
python mg.py run examples/hello.goose --target h7     # STM32H743 over ST-Link
```

`run` compiles, builds the firmware, flashes it, then shows the board's
output until the program exits:

```text
[microgoose] starting Goose program (free heap 298284, internal 378892, psram 0)
hello from Goose on a microcontroller
p = 3,4  sum_to(10) = 55
pushed 100 squares, last 9801

[microgoose] program exited with code 0 (free heap 244712)
```

## Commands

| Command | What it does |
|---|---|
| `mg.py build FILE` | Goose → C → firmware, without flashing |
| `mg.py run FILE` | build, flash, and show the output until the program ends |
| `mg.py flash` | flash the last build |
| `mg.py monitor` | reset the board and show its console |

| Option | Meaning |
|---|---|
| `--target s3\|esp32\|h7` | which board (`MG_TARGET` sets the default) |
| `--reserve 16K` | bytes per data stack (see [How it works](how-it-works.md#data-stacks)) |
| `--debug` | Goose's own range and overflow checks on |
| `--seconds N` | how long `run` and `monitor` wait for output |

## Choosing the serial port

For the ESP32 targets, `mg.py` uses the one Espressif, CH343, CP210x or FTDI
port it finds. It deliberately skips CH340 adapters, because Arduino clones
use them too. If it finds none or several, set the port yourself:

```bash
MG_PORT=COM7 python mg.py run examples/hello.goose --target esp32
```

The STM32H7 has no serial port to choose: its console is
[SEGGER RTT](boards.md#stm32h743) over the ST-Link.

## Sizing data stacks

`mg.py` prints how much memory a program's data stacks take before it builds:

```text
[mg] sieve.goose: 2 data stacks, 2 main regions, 0 per worker; 200 KB each -> 400 KB for main
```

If a program stops with `goose runtime error: data stack overflow ... raise
mg.py --reserve`, give it more with `--reserve 64K` (or more, up to what the
board has). If it stops with `cannot reserve data stack address space`, the
total doesn't fit: use a smaller `--reserve`, or a board with PSRAM.
