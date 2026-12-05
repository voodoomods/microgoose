// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// Interrupts as events, with no wiring:
//  - a pin watching itself: the program toggles an output and gets each
//    edge back, stamped to the microsecond
//  - counting: a 1 kHz PWM wave on the same pin, counted without queueing
//  - a timer: a tick every 100 ms, which ends the count after a second
// A button works the same way: pin_input(pin, PULL_UP), then
// pin_watch(pin, FALLING, 20000) to skip 20 ms of contact bounce.
import mcu;

fn main() {
    let h7 = adc_bits() == 16;
    var pin: i32 = 4;                  // ESP32s, Pico 2 W: GPIO4. H7: PB0
    if h7 { pin = 16; }

    pin_output(pin);
    pin_write(pin, 0);
    pin_watch(pin, CHANGE, 0);
    for i: i32 in 0..4 {
        pin_write(pin, (i + 1) % 2);
        delay_ms(5);
    }
    var last: i64 = -1;
    while true {
        let src, us, level = event_next(0);
        if src < 0 { break; }
        if last < 0 {
            print("pin ", src, " went to ", level);
        } else {
            print("pin ", src, " went to ", level, ", ", us - last, " us later");
        }
        last = us;
    }

    pwm_start(pin, 1000);
    pwm_duty(pin, 0.5);
    pin_watch(pin, RISING | COUNT_ONLY, 0);
    let tick = timer_every(100000);
    var ticks: i32 = 0;
    while ticks < 10 {
        if event_wait(1000) == tick { ticks++; }
    }
    timer_stop(tick);
    pin_watch(pin, 0, 0);
    print("in 10 ticks of 100 ms, the 1 kHz wave rose ", pin_count(pin), " times");
    pwm_stop(pin);
}
