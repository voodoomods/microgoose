// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// Blink + sensors: the on-board RGB LED cycles colours while the program
// reports chip temperature, uptime and heap, all through `extern fn`.
import esp;

struct Color { r: i32, g: i32, b: i32 }

fn main() {
    print("MicroGoose blink: ", cpu_mhz(), " MHz, core ", core_id(), ", free heap ", free_heap());
    let led: i32 = 48;                        // DevKitC-1 v1.0 (v1.1 boards: 38)
    rgb_init(led);
    let palette: Color[4] = [Color { 32, 0, 0 }, Color { 0, 32, 0 }, Color { 0, 0, 32 }, Color { 16, 16, 16 }];
    for round: i32 in 12 {
        let c = palette[round % 4];
        rgb(c.r, c.g, c.b);
        print("t=", millis(), "ms  led=(", c.r, ",", c.g, ",", c.b, ")  temp=", chip_temp_c(), "C");
        delay_ms(500);
    }
    rgb(0, 0, 0);
    print("done");
}
