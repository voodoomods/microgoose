---
description: >-
  Step-by-step MicroGoose tutorials: run firmware in your browser with no
  board, learn the Goose language from Arduino or MicroPython, then blink
  LEDs, read buttons, dim lights and turn a servo on an ESP32.
seo_title: "Tutorials: your first Goose firmware, step by step | MicroGoose"
---

# Tutorials

Four tutorials take you from nothing installed to a program that reads a
knob and turns a servo. Each one works three ways, and the programs are the
same in all of them:

- **On a board**: an ESP32 or ESP32-S3 on your desk, with LEDs and a button
  on a breadboard.
- **In your browser**, with no board: [Velxio](https://velxio.dev) is a
  free ESP32 simulator, where you see the LEDs light and click the button.
- **In an emulator**, with no board: QEMU runs the same firmware in your
  terminal. It shows what a program prints, not the pins, so it suits
  [tutorial 2](goose-basics.md) best.

| Tutorial | You learn | Time |
|---|---|---|
| [1. Your first program: a traffic light](first-program.md) | install MicroGoose, build a program, run it, change it | 20 minutes |
| [2. Goose for Arduino and MicroPython programmers](goose-basics.md) | the language: values, loops, functions, structs, arrays, text | 30 minutes |
| [3. LEDs and a button](led-and-button.md) | outputs, inputs, and events that wake the program when a button is pressed | 30 minutes |
| [4. A knob, a dimmer and a servo](knob-and-servo.md) | reading a voltage, PWM brightness, servo pulses | 30 minutes |

Do them in order: each one uses what the one before set up. The first
build for a board takes a few minutes while MicroGoose downloads its
toolchain. After that, a build takes seconds.

## What you need

- A computer with Windows, macOS or Linux, and
  [Python](https://www.python.org/downloads/) 3.10 or newer.
- A web browser, for Velxio.
- Nothing else. You don't need a board, a C compiler or an IDE: MicroGoose
  downloads its toolchains itself.

## If you have a board

Each tutorial has an **On a board** tab beside the **In Velxio** one,
written for two boards:

- **ESP32 DevKit V1**, or any board with an ESP32 WROOM-32 or WROVER-E
  module. This is the board Velxio simulates, so its pin numbers are the
  ones in the tutorials.
- **ESP32-S3-DevKitC-1**. Its pins are numbered differently: each tutorial
  gives the S3's pin numbers in a table.

For tutorials 3 and 4 you also need a few parts, all in most starter kits:

| Part | For |
|---|---|
| a breadboard and jumper wires | connecting the parts without soldering |
| 3 LEDs (red, yellow, green) and 3 resistors of 220 Ω | tutorial 3; one LED and resistor in tutorial 4 |
| a push button | tutorial 3 |
| a 10 kΩ potentiometer (a knob) | tutorial 4 |
| a hobby servo (SG90 or similar) | tutorial 4 |

The STM32H743 runs these programs too, with its own pin numbers
(`port × 16 + n`: see [Boards](../boards.md#stm32h743)).

## Stuck?

- **The `microgoose` command isn't found, or Windows blocks it:** type
  `python -m microgoose` wherever these pages say `microgoose`.
  [Getting started](../getting-started.md#install) explains why.
- **A board isn't found:** [Choosing the serial port](../getting-started.md#choosing-the-serial-port).
  A USB cable that only charges, with no data lines, is a common cause.
- **Something else, or a step that doesn't do what the page says:** open an
  [issue](https://github.com/voodoomods/microgoose/issues). Say which
  tutorial and step, and paste what the command printed.
