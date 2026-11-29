// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// A WS2812 (NeoPixel) pixel walking the colour wheel, driven by the RMT
// peripheral through rgb(). Runs in Velxio (see README.md beside this
// file) or on a WROOM-32 with a WS2812 whose DIN is on GPIO18. On an
// ESP32-S3 DevKitC, rgb_init(48) drives the board's own RGB LED instead.
import mcu;

let PIXEL = 18;

// Position 0..767 on the wheel: red to green to blue and back to red.
fn wheel(pos: i32, level: i32) -> i32, i32, i32 {
    let seg = pos / 256;
    let up = pos % 256 * level / 255;
    let down = level - up;
    if seg == 0 { return down, up, 0; }
    if seg == 1 { return 0, down, up; }
    return up, 0, down;
}

fn main() {
    rgb_init(PIXEL);
    print("MicroGoose rainbow on GPIO", PIXEL);
    var lap: i32 = 0;
    while true {
        lap++;
        var pos: i32 = 0;
        while pos < 768 {
            let r, g, b = wheel(pos, 255);
            rgb(r, g, b);
            pos += 8;
            delay_ms(20);
        }
        print("lap ", lap, " at ", millis(), " ms");
    }
}
