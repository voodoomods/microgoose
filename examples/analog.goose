// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// The ADC and DAC. Where the board has a DAC, the program drives a voltage
// out of it and reads it back on the same pin with the ADC: no wire needed.
// The ESP32-S3 and the Pico 2 W have none, so there it only reads a pin:
// GPIO4 on the S3, GPIO26 on the Pico.
//   microgoose new analog --example analog
//   microgoose run analog/main.goose --target esp32   (or s3, h7, pico2w)
import mcu;

fn main() {
    // The DAC pins: GPIO25 on the ESP32, PA4 (pin 4) on the STM32H7. The
    // Pico 2 W (150 MHz) reads GPIO26, its first ADC pin.
    let pico = cpu_mhz() == 150;
    let pin: i32 = if dac_bits() == 12 { 4 } else if dac_bits() == 8 { 25 } else if pico { 26 } else { 4 };
    print("ADC: ", adc_bits(), " bits, pin ", pin, " reads up to ", adc_range(pin, 5000), " mV");
    if dac_bits() > 0 {
        print("DAC: ", dac_bits(), " bits on the same pin");
        for step: i32 in 6 {
            let want = 300 + step * 500;
            dac_write_mv(pin, want);
            delay_ms(2);
            print("  wrote ", want, " mV, read ", adc_average_mv(pin, 16), " mV");
        }
        dac_write_mv(pin, 800);
        // A narrower range reads small voltages more finely.
        let top = adc_range(pin, 1000);
        print("  on the ", top, " mV range: ", adc_average_mv(pin, 16), " mV");
        adc_range(pin, 5000);
    } else {
        print("no DAC on this board; pin ", pin, " reads ", adc_average_mv(pin, 16), " mV");
    }

    // A capture: 200 readings, 1 ms apart, then their spread.
    var wave: u16[>..] = [];
    for i in 200 { wave.push(0); }
    let hz = adc_capture(pin, 1000, wave);
    var lo: i32 = 1 << 30;
    var hi: i32 = 0;
    for v in wave {
        let x = v as i32;
        if x < lo { lo = x; }
        if x > hi { hi = x; }
    }
    print("capture at ", hz, " Hz: ", adc_to_mv(pin, lo), " to ", adc_to_mv(pin, hi), " mV");
    if dac_bits() > 0 { dac_off(pin); }
    print("chip temperature: ", chip_temp_c(), " C");
}
