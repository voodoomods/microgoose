// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// A knob that dims an LED and turns a servo: the ADC reads a
// potentiometer, and two PWM outputs at different rates follow it.
// Runs in Velxio (see README.md beside this file) or on a WROOM-32 with
// the same wiring:
//   potentiometer: ends to 3V3 and GND, wiper to GPIO34
//   LED on GPIO18 through 220 ohms to GND
//   servo signal on GPIO19
import mcu;

let KNOB = 34;      // ADC1: still readable with WiFi on
let LED = 18;
let SERVO = 19;

// The pulse a hobby servo reads as 0 and 180 degrees (Arduino's Servo range).
let SERVO_MIN_US = 544;
let SERVO_MAX_US = 2400;

fn main() {
    let top = (1 << adc_bits()) - 1;
    print("MicroGoose dimmer: turn the knob");
    print("LED PWM at ", pwm_start(LED, 5000), " Hz, servo at ", pwm_start(SERVO, 50), " Hz");
    var shown: i32 = -1000;
    while true {
        let raw = adc_read_raw(KNOB);
        let share = raw as f32 / top;
        // Squared: the eye's response is closer to that than to linear. At
        // most 99.9%: a 100% duty stops the wave with the pin held high,
        // which a chip does but Velxio's emulator shows as off.
        pwm_duty(LED, if share > 0.999 { 0.999 } else { share * share });
        let us = SERVO_MIN_US + ((SERVO_MAX_US - SERVO_MIN_US) * share) as i32;
        pwm_pulse_us(SERVO, us);
        if raw - shown > 40 || shown - raw > 40 {
            print("knob ", (share * 100.0 + 0.5) as i32, "%: LED ",
                  (share * share * 100.0 + 0.5) as i32, "%, servo ",
                  (share * 180.0 + 0.5) as i32, " degrees (", us, " us)");
            shown = raw;
        }
        delay_ms(20);
    }
}
