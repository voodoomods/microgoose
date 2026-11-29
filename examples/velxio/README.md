# Examples you can watch: Velxio

These run in [Velxio](https://velxio.dev), a free simulator in the browser,
wired to parts on a canvas. They also run on a classic ESP32 (WROOM-32)
with the same wiring.

| Example | What you see | What it uses |
|---|---|---|
| `traffic` | red, yellow and green LEDs cycling; the **cross** button cuts green short | `pin_write`, `pin_watch` and `event_wait` (interrupts) |
| `dimmer` | turn the knob: the LED brightens and the servo swings 0 to 180 degrees | `adc_read_raw`, `pwm_duty`, `pwm_pulse_us` at two rates |
| `rainbow` | a NeoPixel walking the colour wheel | `rgb_init` and `rgb` (the RMT peripheral) |

## Run one

```bash
microgoose new lights --example velxio/traffic
microgoose velxio lights/main.goose
```

`microgoose velxio` builds the program for the classic ESP32 and writes
two files to `./velxio`: the circuit (`lights-circuit.zip`, made from the
`diagram.json` beside the program) and the firmware (`lights-esp32.bin`, the
whole flash chip). Then, at [velxio.dev/editor](https://velxio.dev/editor):

1. **File > Import project**: the circuit. The ESP32 board and its parts
   appear on the canvas.
2. **File > Upload firmware**: the firmware.
3. **Run**. The Serial tab shows what the program prints. Click the button
   or drag the knob while it runs.

## Your own circuit

Any program can go to Velxio: without a `diagram.json`, add an *ESP32 DevKit
V1* board yourself before uploading the firmware. To keep a circuit you
drew, use **File > Export project (.zip)** and save the `diagram.json` from
inside it beside your program. Pins are the board's GPIO numbers (`esp32:25`),
plus `GND`, `GND2`, `3V3` and `VIN`.

## Where Velxio differs from a board

- When you upload firmware, Velxio may say it "uses WiFi but does not name
  any network". The firmware contains WiFi code, which is what Velxio looks
  for. A program without `import net;` never turns WiFi on, so you can
  ignore the message.
- A PWM pin at 100% duty shows as off. MicroGoose stops the wave and holds
  the pin high, which a chip does but Velxio doesn't model. `dimmer` stays
  at 99.9% at most for that reason.
- Its LEDs are simulated electrically: a white or blue LED (about 3 V)
  barely lights from a 3.3 V pin through 220 ohms, as on a real bench.
- Timing is approximate, as in any emulator: `millis()` follows the
  emulated chip, not the wall clock.
