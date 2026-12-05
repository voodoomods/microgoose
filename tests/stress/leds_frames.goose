// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// LED strips (leds_open, leds_set, leds_show, leds_write, leds_timing,
// leds_close, rgb_init and rgb), checked on the board with no strip and no
// wiring. At a slow timing (a bit every 500 us, highs of 100 and 250 us)
// each frame is read back from the data pin's own edge events and compared
// bit for bit with the bytes it should be, and the reset time between two
// frames is timed. The WS2812 timing is too fast to watch: there, a frame
// of 300 LEDs has to take 200 x 30 us longer than a frame of 100. Ends with
// "fails: 0".
//   ESP32s: GPIO13, 14, 18 and 21 (and 12 for a fifth strip, which can't open).
//   H7: PB10 (TIM2), PB0 (TIM3), PE9 (TIM1) and PB7 (TIM4); PB11 is TIM2's too.
//   Pico 2 W: GPIO2 to GPIO5 (and GPIO6 for a fifth).
// Nothing may be wired to them.
//   microgoose run tests/stress/leds_frames.goose --target s3 --seconds 30
import mcu;

let T0H_US = 100;
let T1H_US = 250;
let BIT_US = 500;
let RESET_US = 5000;

var FAILS: i64 = 0;

fn check(ok: bool, what: const u8[:]) {
    if ok { print("ok   ", what); }
    else { FAILS += 1; print("FAIL ", what); }
}

fn near(got: i64, want: i64, by: i64) -> bool {
    return got - want <= by && want - got <= by;
}

// The edges of `pin` until it has been quiet for 30 ms: their times and the
// level each one left.
fn edges(pin: i32, at: i64[>..]&, level: i32[>..]&) {
    at.clear();
    level.clear();
    while true {
        let src, us, lv = event_next(30);
        if src < 0 { break; }
        if src != pin { continue; }
        at.push(us);
        level.push(lv);
    }
}

// The bytes the edges carry: each rising edge starts a bit, and its high
// time says 0 or 1. A low longer than two bits ends a frame; `gaps` gets
// each such low, in us. False if an edge is out of place, a high or a bit
// is more than 25 us off, or a frame isn't whole bytes.
fn decode(at: const i64[:], level: const i32[:], out: u8[>..]&, gaps: i64[>..]&) -> bool {
    out.clear();
    gaps.clear();
    var ok = at.len % 2 == 0;
    var byte: i32 = 0;
    var nbits: i32 = 0;
    var i: i64 = 0;
    while i + 1 < at.len {
        if level[i] != 1 || level[i + 1] != 0 { ok = false; }
        if i > 0 && at[i] - at[i - 1] > 2 * BIT_US {
            gaps.push(at[i] - at[i - 1]);
            if nbits != 0 { ok = false; }
        } else if i > 0 && !near(at[i] - at[i - 2], BIT_US, 25) {
            ok = false;
        }
        let high = at[i + 1] - at[i];
        if near(high, T1H_US, 25) {
            byte = byte * 2 + 1;
        } else {
            if !near(high, T0H_US, 25) { ok = false; }
            byte = byte * 2;
        }
        nbits += 1;
        if nbits == 8 {
            out.push(byte as u8);
            byte = 0;
            nbits = 0;
        }
        i += 2;
    }
    if nbits != 0 { ok = false; }
    return ok;
}

fn same(got: const u8[:], want: const u8[:]) -> bool {
    if got.len != want.len { return false; }
    for i in got.len { if got[i] != want[i] { return false; } }
    return true;
}

// Sends what `send` says on strip `s` (0: leds_show once, 1: leds_show
// twice, 2: leds_write of `raw`), reads it back from `pin` and compares it
// with `want`. `gaps` gets the lows between frames, in us.
fn frames(name: const u8[:], s: i32, pin: i32, send: i32, raw: const u8[:], want: const u8[:], gaps: i64[>..]&) {
    var at: i64[>..] = [];
    var level: i32[>..] = [];
    var got: u8[>..] = [];
    pin_watch(pin, CHANGE, 0);
    var sent = true;
    if send == 2 { sent = leds_write(s, raw); }
    else {
        sent = leds_show(s);
        if send == 1 { sent = sent && leds_show(s); }
    }
    edges(pin, at, level);
    pin_watch(pin, 0, 0);
    let ok = decode(at, level, got, gaps);
    let fits = sent && ok && same(got, want);
    if !fits { print("     ", at.len, " edges; sent ", sent, ", on time ", ok, "; got ", got, ", want ", want); }
    check(fits, name);
}

fn main() {
    let h7 = adc_bits() == 16;
    let pico = cpu_mhz() == 150;
    var pins: i32[>..] = [];
    if h7 { pins.push(26); pins.push(16); pins.push(73); pins.push(23); pins.push(27); }
    else if pico { for p: i32 in 2..7 { pins.push(p); } }
    else { pins.push(13); pins.push(14); pins.push(18); pins.push(21); pins.push(12); }
    print("LED strips check, ", cpu_mhz(), " MHz: pins ", pins);
    let a_pin = pins[0];
    let b_pin = pins[1];
    var gaps: i64[>..] = [];

    // --- a slow timing, read back bit for bit
    let a = leds_open(a_pin, 2);
    check(a >= 0, "a strip of 2 opens");
    check(leds_timing(a, 100000, 250000, 500000, 5000), "a 500 us bit with highs of 100 and 250 us, a 5 ms reset");
    check(leds_set(a, 0, 0x12, 0xA5, 0x3C) && leds_set(a, 1, 300, -5, 128), "colours set (300 and -5 cut to 255 and 0)");
    check(!leds_set(a, 2, 1, 1, 1) && !leds_set(a, -1, 1, 1, 1) && !leds_set(9, 0, 1, 1, 1),
          "no LED 2 or -1, no strip 9");
    let none: u8[>..] = [];
    let grb: u8[>..] = [0xA5, 0x12, 0x3C, 0x00, 0xFF, 0x80];
    frames("green, red, blue per LED, MSB first", a, a_pin, 0, none, grb, gaps);
    check(gaps.len == 0, "  in one frame");
    let twice: u8[>..] = [0xA5, 0x12, 0x3C, 0x00, 0xFF, 0x80, 0xA5, 0x12, 0x3C, 0x00, 0xFF, 0x80];
    frames("the same frame twice", a, a_pin, 1, none, twice, gaps);
    // the low after the last high: the rest of that bit, then the reset time
    let gap_ok = gaps.len == 1 && gaps[0] >= RESET_US && gaps[0] <= RESET_US + 3 * BIT_US + 1000;
    if gaps.len == 1 { print("     low between them ", gaps[0], " us; reset time ", RESET_US, " us"); }
    check(gap_ok, "  with the reset time between them");
    let rgbw: u8[>..] = [0x01, 0x80, 0xFF, 0x7E];
    frames("leds_write sends its bytes as they are", a, a_pin, 2, rgbw, rgbw, gaps);

    // --- a second strip on its own pin, at its own timing
    let b = leds_open(b_pin, 1);
    check(b >= 0 && b != a, "a second strip opens");
    check(leds_timing(b, 150000, 300000, 600000, 1000), "  at its own timing");
    check(leds_set(b, 0, 0x81, 0x7F, 0x00), "  its colour set");
    var b_want: u8[>..] = [0x7F, 0x81, 0x00];
    // decode() reads 100/250/500 us bits: put b back on those for the read
    check(leds_timing(b, 100000, 250000, 500000, 1000), "  and changed again");
    frames("  and it sends", b, b_pin, 0, none, b_want, gaps);
    frames("the first strip still sends its own", a, a_pin, 0, none, grb, gaps);

    // --- timings refused
    check(!leds_timing(a, 300, 350, 1250, 300), "a timing with highs 50 ns apart is refused");
    check(!leds_timing(a, 350, 700, 2000000, 300), "a 2 ms bit is refused");
    check(!leds_timing(a, 350, 700, 1250, 2000000), "a 2 s reset time is refused");
    check(leds_open(a_pin, 0) < 0, "a strip of 0 LEDs is refused");

    // --- four strips at once, then a fifth
    leds_close(a);
    leds_close(b);
    check(!leds_show(a) && !leds_set(a, 0, 1, 1, 1), "a closed strip refuses them");
    var open: i32[>..] = [];
    for k in 4 { open.push(leds_open(pins[k], 8)); }
    var all = true;
    for k in 4 { if open[k] < 0 { all = false; } }
    print("     four strips: ", open);
    check(all, "four strips open at once");
    var shown = true;
    for k in 4 { shown = shown && leds_show(open[k]); }
    check(shown, "  and each sends");
    check(leds_open(pins[4], 8) < 0, "  a fifth can't open");
    if h7 {
        check(pwm_start(27, 1000) < 0, "  PWM can't have the timer a strip has (PB11, TIM2)");
    }
    for k in 4 { leds_close(open[k]); }
    let fifth = leds_open(pins[4], 8);
    check(fifth >= 0, "the fifth opens once they're closed");
    leds_close(fifth);
    if h7 {
        let hz = pwm_start(27, 1000);
        check(hz > 0, "  and PWM has TIM2 back");
        pwm_stop(27);
    }

    // --- the WS2812 timing: 300 LEDs take 200 x 30 us longer than 100
    var took: i64[>..] = [];
    let counts: i32[>..] = [100, 300];
    for n in counts {
        let s = leds_open(a_pin, n);
        for i: i32 in n { leds_set(s, i, i % 256, 255 - i % 256, 0x55); }
        leds_show(s);
        delay_ms(5);
        let t0 = micros();
        let ok = leds_show(s);
        took.push(micros() - t0);
        check(ok, "a frame at the WS2812 timing");
        leds_close(s);
    }
    print("     100 LEDs ", took[0], " us, 300 LEDs ", took[1], " us");
    check(near(took[0], 3000, 400), "  100 LEDs take 3000 us, and a little more");
    check(near(took[1] - took[0], 6000, 60), "  200 LEDs more take 6000 us more (1.25 us a bit)");

    // --- rgb: a strip of one
    rgb_init(a_pin);
    let t0 = micros();
    rgb(1, 2, 3);
    let one = micros() - t0;
    print("     rgb() took ", one, " us");
    check(one < 1000, "rgb_init and rgb send one LED");
    let c = leds_open(b_pin, 1);
    rgb_init(b_pin);
    check(!leds_show(c), "rgb_init on a strip's pin opens it anew");
    rgb(0, 0, 0);
    print("fails: ", FAILS);
}
