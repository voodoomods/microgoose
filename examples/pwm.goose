// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// PWM: a square wave on one pin, measured on the same pin with pin_read(),
// so no wire is needed. An LED on the pin (through a resistor) dims and
// brightens with the duty.
//   microgoose new pwm --example pwm
//   microgoose run pwm/main.goose --target s3   (or esp32, h7, pico2w)
import mcu;

// Rising edges per second and the share of the time the pin read high,
// over `ms`. Time, not samples: a loop pass that sees the pin high does
// more work, so counting samples would under-count the high time.
fn measure(pin: i32, ms: i64) -> i64, f32 {
    let t0 = micros();
    let end = t0 + ms * 1000;
    var prev = t0;
    var last = pin_read(pin);
    var high_us: i64 = 0;
    var edges: i64 = 0;
    while prev < end {
        let v = pin_read(pin);
        let now = micros();
        if last == 1 { high_us += now - prev; }
        if v == 1 && last == 0 { edges++; }
        last = v;
        prev = now;
    }
    return edges * 1000 / ms, high_us as f32 / (prev - t0);
}

fn main() {
    // GPIO4 on the ESP32s and the Pico 2 W; PB0 (pin 16, TIM3 channel 3) on
    // the STM32H7.
    let pin: i32 = if adc_bits() == 16 { 16 } else { 4 };
    let hz = pwm_start(pin, 1000);
    print("pin ", pin, ": asked for 1000 Hz, the timer runs at ", hz, " Hz");
    for step: i32 in 5 {
        let percent = 10 + step * 20;
        pwm_duty(pin, percent / 100.0);
        delay_ms(5);
        let edges, share = measure(pin, 100);
        print("  duty ", percent, "%: measured ", edges, " Hz, high ", (share * 100.0 + 0.5) as i32, "%");
    }
    // A servo's pulse: 1.5 ms of each 20 ms period is its middle.
    print("50 Hz: ", pwm_start(pin, 50), " Hz");
    pwm_pulse_us(pin, 1500);
    delay_ms(50);
    let edges, share = measure(pin, 200);
    print("  1500 us pulses: measured ", edges, " Hz, high ", (share * 20000.0 + 0.5) as i32, " us");
    pwm_stop(pin);
    print("stopped: pin reads ", pin_read(pin));
}
