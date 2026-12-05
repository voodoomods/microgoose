// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// uart_format, uart_invert, uart_break and uart_rs485, checked on the board
// with no wiring. Each frame is read back from the TX pin's own edge events
// and compared bit for bit with the frame it should be; the direction pin's
// edges are timed against it. On the ESP32s and the H7 the port is a
// one-wire link, so it also hears each frame and decodes it. Ends with
// "fails: 0".
//   ESP32s: GPIO13 (UART, one wire) and GPIO14 (direction).
//   H7: PB10 (USART3, one wire) and PB11 (direction).
//   Pico 2 W: GPIO0 (TX), GPIO1 (RX) and GPIO2 (direction).
// Nothing may be wired to them.
//   microgoose run tests/stress/uart_frames.goose --target s3 --seconds 30
import mcu;

let BAUD = 2400;

var FAILS: i64 = 0;
var TX: i32 = 13;
var RX: i32 = 13;
var DE: i32 = 14;

fn check(ok: bool, what: const u8[:]) {
    if ok { print("ok   ", what); }
    else { FAILS += 1; print("FAIL ", what); }
}

// The levels the TX pin should take, one per bit time: each byte's start
// bit, its data bits LSB first, its parity bit and its stop bits.
fn frame_bits(data: const u8[:], bits: i32, parity: i32, stop: i32, inv: bool, out: i32[>..]&) {
    out.clear();
    for b in data {
        let x: i32 = b;
        out.push(0);
        var ones: i32 = 0;
        for i: i32 in bits {
            let v = (x >> i) & 1;
            out.push(v);
            ones += v;
        }
        if parity == PARITY_EVEN { out.push(ones % 2); }
        if parity == PARITY_ODD { out.push(1 - ones % 2); }
        for i: i32 in stop { out.push(1); }
    }
    if inv { for i in out.len { out[i] = 1 - out[i]; } }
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

// The measured levels, one per bit time, from the first edge to the last
// (the idle after the last edge isn't counted). False if an edge falls off
// the bit grid by more than a quarter of a bit.
fn measured_bits(at: const i64[:], level: const i32[:], out: i32[>..]&) -> bool {
    out.clear();
    var ok = true;
    for i in 1..at.len {
        let span = (at[i] - at[0]) * BAUD;               // in millionths of a bit
        let whole = (span + 500000) / 1000000;
        if span - whole * 1000000 > 250000 || whole * 1000000 - span > 250000 { ok = false; }
        while out.len < whole { out.push(level[i - 1]); }
    }
    return ok;
}

fn same_start(got: const i32[:], want: const i32[:]) -> bool {
    if got.len > want.len { return false; }
    for i in got.len { if got[i] != want[i] { return false; } }
    // the rest of `want` is the idle level the line stays at
    for i in got.len..want.len { if want[i] != want[want.len - 1] { return false; } }
    return true;
}

fn show(label: const u8[:], bits: const i32[:]) {
    var s: u8[>..] = [];
    for b in bits {
        if b == 1 { s.push(49); } else { s.push(48); }
    }
    print(label, s);
}

// Sends `data` in the port's current format, then checks the TX pin's
// waveform and, on a one-wire port, what came back.
fn frame(port: i32, name: const u8[:], data: const u8[:], bits: i32, parity: i32, stop: i32, inv: bool, hears: bool) {
    var want: i32[>..] = [];
    frame_bits(data, bits, parity, stop, inv, want);
    var at: i64[>..] = [];
    var level: i32[>..] = [];
    var got: i32[>..] = [];
    pin_watch(TX, CHANGE, 0);
    uart_write(port, data);
    edges(TX, at, level);
    pin_watch(TX, 0, 0);
    let on_grid = measured_bits(at, level, got);
    let fits = on_grid && same_start(got, want);
    if !fits {
        show("     want ", want);
        show("     got  ", got);
    }
    check(fits, name);
    if hears {
        var back: u8[>..] = [];
        for i in data.len { back.push(0); }
        let n = uart_read(port, back, 200);
        var same = n == data.len;
        let mask: i32 = (1 << bits) - 1;
        for i in data.len {
            let a: i32 = back[i];
            let d: i32 = data[i];
            if a != (d & mask) { same = false; }
        }
        if !same { print("     heard ", n, " bytes: ", back); }
        check(same, "  and the port heard it");
    }
    var junk: u8[>..] = [];
    for i in 16 { junk.push(0); }
    uart_read(port, junk, 0);
}

fn formats(port: i32, hears: bool, h7: bool) {
    let msg: u8[4] = [0x00, 0x01, 0x55, 0xC3];
    let text: u8[4] = [72, 105, 33, 10];            // "Hi!\n": 7 bits are enough
    check(uart_format(port, 8, PARITY_NONE, 1), "8N1 accepted");
    frame(port, "8N1 frames", msg, 8, PARITY_NONE, 1, false, hears);
    check(uart_format(port, 8, PARITY_EVEN, 1), "8E1 accepted");
    frame(port, "8E1 frames", msg, 8, PARITY_EVEN, 1, false, hears);
    check(uart_format(port, 8, PARITY_ODD, 1), "8O1 accepted");
    frame(port, "8O1 frames", msg, 8, PARITY_ODD, 1, false, hears);
    check(uart_format(port, 8, PARITY_NONE, 2), "8N2 accepted");
    frame(port, "8N2 frames", msg, 8, PARITY_NONE, 2, false, hears);
    check(uart_format(port, 7, PARITY_EVEN, 1), "7E1 accepted");
    frame(port, "7E1 frames", text, 7, PARITY_EVEN, 1, false, hears);
    check(uart_format(port, 7, PARITY_NONE, 2), "7N2 accepted");
    frame(port, "7N2 frames", text, 7, PARITY_NONE, 2, false, hears);
    if h7 {
        check(!uart_format(port, 5, PARITY_NONE, 1) && !uart_format(port, 6, PARITY_EVEN, 1),
              "5 and 6 data bits refused (the H7 has 7 and 8)");
    } else {
        check(uart_format(port, 5, PARITY_ODD, 1), "5O1 accepted");
        frame(port, "5O1 frames", msg, 5, PARITY_ODD, 1, false, hears);
        check(uart_format(port, 6, PARITY_NONE, 2), "6N2 accepted");
        frame(port, "6N2 frames", msg, 6, PARITY_NONE, 2, false, hears);
    }
    check(!uart_format(port, 9, PARITY_NONE, 1) && !uart_format(port, 4, PARITY_NONE, 1)
          && !uart_format(port, 8, 3, 1) && !uart_format(port, 8, PARITY_NONE, 0)
          && !uart_format(port, 8, PARITY_NONE, 3), "9 or 4 bits, parity 3, 0 or 3 stop bits refused");
}

// Inverted lines, and an inverted break. On the H7 a one-wire port can't be
// inverted (it lets go of the line between bytes, and the pull-up holds it
// high), so there a TX-only port on the same pin is checked instead.
// Returns the port to go on with.
fn inverted(port: i32, hears: bool, h7: bool) -> i32 {
    let msg: u8[4] = [0x00, 0x01, 0x55, 0xC3];
    var p = port;
    var h = hears;
    if h7 {
        check(!uart_invert(p, true, true) && !uart_invert(p, true, false),
              "a one-wire port can't be inverted on the H7");
        check(uart_invert(p, false, false), "  but can be set not inverted");
        uart_close(p);
        p = uart_open(TX, -1, BAUD);
        h = false;
    }
    check(uart_format(p, 8, PARITY_EVEN, 1), "8E1");
    check(uart_invert(p, true, h), "inverted");
    frame(p, "8E1 inverted: idles low", msg, 8, PARITY_EVEN, 1, true, h);
    let b = break_us(p, 500, true);
    print("     inverted, a 500 us break measured ", b, " us");
    check(b >= 500 && b < 700, "an inverted break is high");
    check(uart_invert(p, false, false), "not inverted");
    frame(p, "8E1 again", msg, 8, PARITY_EVEN, 1, false, h);
    if h7 {
        uart_close(p);
        p = uart_open(TX, RX, BAUD);
        check(p >= 0, "the one-wire port again");
    }
    return p;
}

// The length of the last low (or, inverted, high) stretch on TX.
fn break_us(port: i32, us: i32, inv: bool) -> i64 {
    var at: i64[>..] = [];
    var level: i32[>..] = [];
    let msg: u8[1] = [0xFF];
    pin_watch(TX, CHANGE, 0);
    uart_write(port, msg);
    uart_break(port, us);
    edges(TX, at, level);
    pin_watch(TX, 0, 0);
    var junk: u8[>..] = [];
    for i in 16 { junk.push(0); }
    uart_read(port, junk, 20);
    let n = at.len;
    var space = 0;
    if inv { space = 1; }
    if n < 2 || level[n - 2] != space { return -1; }
    return at[n - 1] - at[n - 2];
}

fn breaks(port: i32) {
    let b1 = break_us(port, 100, false);
    let b2 = break_us(port, 2000, false);
    let b3 = break_us(port, 12000, false);
    print("     breaks of 100, 2000 and 12000 us measured ", b1, ", ", b2, " and ", b3, " us");
    check(b1 >= 100 && b1 < 300, "a 100 us break");
    check(b2 >= 2000 && b2 < 2200, "a 2000 us break");
    check(b3 >= 12000 && b3 < 12300, "a 12000 us break");
    check(!uart_break(port, -1), "a negative break is refused");
    // A byte written right after a break follows the break's mark: a bit.
    let bit = 1000000 / BAUD;
    let zero: u8[1] = [0x00];
    var at: i64[>..] = [];
    var lv: i32[>..] = [];
    pin_watch(TX, CHANGE, 0);
    uart_break(port, 100);
    uart_write(port, zero);
    edges(TX, at, lv);
    pin_watch(TX, 0, 0);
    var mark: i64 = -1;
    if at.len >= 3 { mark = at[2] - at[1]; }
    print("     a byte written right after a break starts ", mark, " us after it (a bit is ", bit, " us)");
    check(mark >= bit && mark < 2 * bit, "a break ends with a bit of idle");
    var junk: u8[>..] = [];
    for i in 16 { junk.push(0); }
    uart_read(port, junk, 20);
}

fn rs485(port: i32, hears: bool) {
    check(!uart_rs485(port, TX), "the TX pin can't be the direction pin");
    check(uart_rs485(port, DE), "direction pin set");
    check(pin_read(DE) == 0, "  and it starts low");
    uart_format(port, 8, PARITY_NONE, 1);
    let msg: u8[3] = [0x00, 0x55, 0xFF];
    pin_watch(TX, CHANGE, 0);
    pin_watch(DE, CHANGE, 0);
    let t0 = micros();
    uart_write(port, msg);
    let back = micros() - t0;
    var tx_at: i64[>..] = [];
    var de_at: i64[>..] = [];
    var de_lv: i32[>..] = [];
    while true {
        let src, us, lv = event_next(30);
        if src < 0 { break; }
        if src == TX { tx_at.push(us); }
        if src == DE { de_at.push(us); de_lv.push(lv); }
    }
    pin_watch(TX, 0, 0);
    pin_watch(DE, 0, 0);
    let bit = 1000000 / BAUD;
    // 0x00, 0x55, 0xFF in 8N1: the last edge on TX is the rise into the
    // last byte's data bits (0xFF); its stop bit ends 9 bits later.
    let ok = de_at.len == 2 && de_lv[0] == 1 && de_lv[1] == 0 && tx_at.len > 0;
    if ok {
        let lead = tx_at[0] - de_at[0];
        let end = tx_at[tx_at.len - 1] + 9 * bit;
        let tail = de_at[1] - end;
        print("     direction pin up ", lead, " us before the first start bit, down ", tail,
              " us after the last stop bit; uart_write returned after ", back, " us");
        check(lead >= 0 && lead < 200 && tail >= -bit / 4 && tail < 200, "the direction pin covers the frame");
    } else {
        print("     direction pin edges: ", de_at.len, ", TX edges: ", tx_at.len);
        check(false, "the direction pin covers the frame");
    }
    var junk: u8[>..] = [];
    for i in 16 { junk.push(0); }
    uart_read(port, junk, 20);
    // A break: the direction pin is up for it and the bit of idle after it.
    pin_watch(DE, CHANGE, 0);
    uart_break(port, 1000);
    var at: i64[>..] = [];
    var lv: i32[>..] = [];
    edges(DE, at, lv);
    pin_watch(DE, 0, 0);
    var up: i64 = -1;
    if at.len == 2 { up = at[1] - at[0]; }
    print("     for a 1000 us break the direction pin was up ", up, " us (with the bit after it, ", 1000 + bit, ")");
    check(at.len == 2 && lv[0] == 1 && up >= 1000 + bit && up < 1300 + bit, "the direction pin covers a break");
    uart_read(port, junk, 20);
    check(uart_rs485(port, -1) && pin_read(DE) == 0, "direction pin off, left low");
    pin_watch(DE, CHANGE | COUNT_ONLY, 0);
    uart_write(port, msg);
    delay_ms(30);
    check(pin_count(DE) == 0, "  and it stays low while the port sends");
    pin_watch(DE, 0, 0);
    uart_read(port, junk, 20);
}

fn main() {
    let h7 = adc_bits() == 16;
    let pico = cpu_mhz() == 150;
    if h7 { TX = 26; RX = 26; DE = 27; }
    if pico { TX = 0; RX = 1; DE = 2; }
    let hears = TX == RX;
    print("UART frames check, ", cpu_mhz(), " MHz: TX ", TX, ", RX ", RX, ", direction ", DE);
    let first = uart_open(TX, RX, BAUD);
    check(first >= 0, "port open at 2400 baud");
    formats(first, hears, h7);
    let port = inverted(first, hears, h7);
    breaks(port);
    rs485(port, hears);
    uart_close(port);
    check(!uart_format(port, 8, PARITY_NONE, 1) && !uart_invert(port, false, false)
          && !uart_break(port, 10) && !uart_rs485(port, DE), "a closed port refuses them all");
    print("fails: ", FAILS);
}
