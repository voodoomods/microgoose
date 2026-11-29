// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// A traffic light with a crossing button: three LEDs and a pushbutton.
// The button is an interrupt (pin_watch), so a press cuts green short
// without polling. Runs in Velxio (see README.md beside this file) or on a
// WROOM-32 with the same wiring:
//   red LED GPIO25, yellow GPIO26, green GPIO27 (each through 220 ohms to GND)
//   button between GPIO14 and GND
import mcu;

let RED = 25;
let YELLOW = 26;
let GREEN = 27;
let BUTTON = 14;

fn lights(r: i32, y: i32, g: i32) {
    pin_write(RED, r);
    pin_write(YELLOW, y);
    pin_write(GREEN, g);
}

// Waits `ms`, or less if the button is pressed first: true if it was.
fn wait_for_button(ms: i32) -> bool {
    let end = millis() + ms;
    while true {
        let left = end - millis();
        if left <= 0 { return false; }
        if event_wait(left as i32) == BUTTON { return true; }
    }
    return false;
}

fn main() {
    pin_output(RED);
    pin_output(YELLOW);
    pin_output(GREEN);
    pin_input(BUTTON, PULL_UP);
    pin_watch(BUTTON, FALLING, 20000);     // 20 ms of contact bounce ignored
    print("MicroGoose traffic light: press the button to cross");
    var cycle: i32 = 0;
    while true {
        cycle++;
        while event_wait(0) >= 0 {}        // presses while it was red don't count
        lights(0, 0, 1);
        print("cycle ", cycle, ": green");
        let t0 = millis();
        if wait_for_button(8000) {
            print("  button pressed after ", millis() - t0, " ms: changing");
            delay_ms(800);
        }
        lights(0, 1, 0);
        print("  yellow");
        delay_ms(1500);
        lights(1, 0, 0);
        print("  red: walk");
        delay_ms(4000);
        lights(1, 1, 0);
        print("  red and yellow");
        delay_ms(1000);
    }
}
