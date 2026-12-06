// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// I2S (i2s_open, i2s_rate, i2s_write, i2s_write32, i2s_read, i2s_read32 and
// i2s_close), checked on the board with nothing wired. Ends with "fails: 0".
//   - Framing: at 200 frames a second (160 at 32 bits) the word select and
//     data pins are read back from their own edge events, and the frames
//     they carry are compared bit for bit with those sent: standard I2S,
//     MSB first, a bit after the word select changes, the left slot while
//     it is low, and zeros before and after.
//   - Rates: at 8, 16, 44.1 and 48 kHz the writes keep pace with the clock:
//     once the queue is full, 2 s of frames take 2 s.
//   - Reading: din alone, pulled down with nothing on it, reads a second of
//     zeros in a second. On the ESP32s and the Pico 2 W, dout == din reads
//     back what it sends, bit for bit.
//   - i2s_close sends what is queued: the data pin makes every edge those
//     frames have. Two ports at once (a third is refused where there are
//     two at most), and what a port refuses.
// Pins (bclk, ws, dout, din; then bclk, ws, dout of a second port; then
// those of the third that is refused):
//   ESP32-S3: GPIO13, 14, 18, 21; 15, 16, 17; 21, 12, 2.
//   ESP32: GPIO13, 14, 18, 21; 25, 26, 27; 21, 12, 2.
//   H7: PB13, PB12, PB15, PB14 (SPI2); PA5, PA4, PA7 (SPI1). It has three
//     ports, and the test leaves the third alone.
//   Pico 2 W: GPIO2, 3, 4, 5; 6, 7, 8; 10, 11, 12.
// Nothing may be wired to them.
//   microgoose run tests/stress/i2s_frames.goose --target s3 --seconds 150
import mcu;

var FAILS: i64 = 0;
var BCLK: i32 = 13;
var WS: i32 = 14;
var DOUT: i32 = 18;
var DIN: i32 = 21;
var BCLK2: i32 = 15;
var WS2: i32 = 16;
var DOUT2: i32 = 17;
var BCLK3: i32 = 21;                    // -1: a third port opens
var WS3: i32 = 12;
var DOUT3: i32 = 2;
var LOOPBACK = true;

fn check(ok: bool, what: const u8[:]) {
    if ok { print("ok   ", what); }
    else { FAILS += 1; print("FAIL ", what); }
}

fn near(got: i64, want: i64, by: i64) -> bool {
    return got - want <= by && want - got <= by;
}

// A sample's bits as the wire carries them: `bits` wide, unsigned.
fn wire(v: i64, bits: i32) -> i64 {
    if bits == 16 { return v & 0xFFFF; }
    return v & 0xFFFFFFFF;
}

// The edges of ws and dout for `ms` milliseconds: their times and levels.
fn collect(ms: i64, ws_at: i64[>..]&, ws_lv: i32[>..]&, d_at: i64[>..]&, d_lv: i32[>..]&) {
    ws_at.clear();
    ws_lv.clear();
    d_at.clear();
    d_lv.clear();
    let end = millis() + ms;
    while millis() < end {
        let src, us, lv = event_next(5);
        if src == WS {
            ws_at.push(us);
            ws_lv.push(lv);
        } else if src == DOUT {
            d_at.push(us);
            d_lv.push(lv);
        }
    }
}

// The frames the edges carry, one from each falling edge of ws to the next:
// the left slot is the `bits` bits after the first, the right slot the
// `bits` after those, each read from dout in the middle of its bit. False
// if a frame is more than 2% off `period_us` or ws rises anywhere but
// halfway through it.
fn decode(bits: i32, period_us: i64, ws_at: const i64[:], ws_lv: const i32[:],
          d_at: const i64[:], d_lv: const i32[:], left: i64[>..]&, right: i64[>..]&) -> bool {
    left.clear();
    right.clear();
    var falls: i64[>..] = [];
    var rises: i64[>..] = [];
    for i in ws_at.len {
        if ws_lv[i] == 0 { falls.push(ws_at[i]); } else { rises.push(ws_at[i]); }
    }
    var ok = falls.len >= 2;
    let nb: i64 = bits;
    let b2: i64 = 2 * nb;
    var d: i64 = 0;
    var level: i64 = 0;                 // dout before its first edge: silence
    var r: i64 = 0;
    var f: i64 = 0;
    while f + 1 < falls.len {
        let t0 = falls[f];
        let span = falls[f + 1] - t0;
        if !near(span, period_us, period_us / 50) { ok = false; }
        while r < rises.len && rises[r] < t0 { r += 1; }
        if r >= rises.len || !near(rises[r] - t0, span / 2, span / (4 * b2)) { ok = false; }
        var l: i64 = 0;
        var rt: i64 = 0;
        for k: i64 in 0..b2 + 1 {
            let t = t0 + (2 * k + 1) * span / (2 * b2);
            while d < d_at.len && d_at[d] <= t {
                level = d_lv[d];
                d += 1;
            }
            if k >= 1 && k <= nb { l = l * 2 + level; }
            else if k > nb { rt = rt * 2 + level; }
        }
        left.push(l);
        right.push(rt);
        f += 1;
    }
    return ok;
}

// Sends `samples` (left, right, ... in stereo; a sample a frame in mono) at
// a slow rate, and checks the frames the pins carry against them.
fn framing(name: const u8[:], bits: i32, channels: i32, rate: i32, samples: const i64[:]) {
    let port = i2s_open(BCLK, WS, DOUT, -1, rate, bits, channels);
    if port < 0 {
        check(false, name);
        return;
    }
    let hz = i2s_rate(port);
    pin_watch(WS, CHANGE, 0);
    pin_watch(DOUT, CHANGE, 0);
    var took: i64 = 0;
    if bits == 16 {
        var s: i16[>..] = [];
        for v in samples { s.push(v as i16); }
        took = i2s_write(port, s, 0);
    } else {
        var s: i32[>..] = [];
        for v in samples { s.push(v as i32); }
        took = i2s_write32(port, s, 0);
    }
    var ws_at: i64[>..] = [];
    var ws_lv: i32[>..] = [];
    var d_at: i64[>..] = [];
    var d_lv: i32[>..] = [];
    collect(1200, ws_at, ws_lv, d_at, d_lv);
    pin_watch(WS, 0, 0);
    pin_watch(DOUT, 0, 0);
    i2s_close(port);

    var left: i64[>..] = [];
    var right: i64[>..] = [];
    var on_time = hz > 0;
    if on_time { on_time = decode(bits, 1000000 / (hz as i64), ws_at, ws_lv, d_at, d_lv, left, right); }
    var want_l: i64[>..] = [];
    var want_r: i64[>..] = [];
    if channels == 2 {
        for i in samples.len / 2 {
            want_l.push(wire(samples[2 * i], bits));
            want_r.push(wire(samples[2 * i + 1], bits));
        }
    } else {
        for v in samples {
            want_l.push(wire(v, bits));
            want_r.push(wire(v, bits));
        }
    }
    // the frames sent start at the first that isn't silence, with silence
    // before them and after
    var first: i64 = -1;
    for i in left.len {
        if first < 0 && (left[i] != 0 || right[i] != 0) { first = i; }
    }
    var same = first >= 1 && first + want_l.len < left.len;
    if same {
        for i in want_l.len {
            if left[first + i] != want_l[i] || right[first + i] != want_r[i] { same = false; }
        }
        for i in first + want_l.len..left.len {
            if left[i] != 0 || right[i] != 0 { same = false; }
        }
    }
    let ok = same && on_time && took == samples.len;
    if !ok {
        print("     took ", took, " of ", samples.len, "; ", left.len, " frames at ", hz,
              " Hz, on time ", on_time, ", sent from frame ", first, "; ", ws_at.len, " ws edges, ",
              d_at.len, " dout edges, ", event_dropped(), " events dropped");
        print("     left  ", left);
        print("     right ", right);
        print("     want  ", want_l, " / ", want_r);
    }
    check(ok, name);
}

// Writes a chunk of 256 frames of stereo, waiting for room: frames taken.
fn chunk(port: i32, bits: i32, s16: const i16[:], s32: const i32[:]) -> i64 {
    var k: i32 = 0;
    if bits == 16 { k = i2s_write(port, s16, -1); } else { k = i2s_write32(port, s32, -1); }
    if k < 0 { return -1; }
    return k / 2;
}

// At `rate`, stereo: i2s_rate within 0.2%, and writes that keep pace with it:
// once the queue is full, 2 s of frames take 2 s, within 1%.
fn pace(rate: i32, bits: i32) {
    print("     ", rate, " Hz, ", bits, " bits:");
    let port = i2s_open(BCLK, WS, DOUT, -1, rate, bits, 2);
    check(port >= 0, "  opens");
    if port < 0 { return; }
    let hz: i64 = i2s_rate(port);
    let r: i64 = rate;
    var s16: i16[>..] = [];
    var s32: i32[>..] = [];
    for i in 512 {
        s16.push(((i * 97) % 2000 - 1000) as i16);
        s32.push((i * 65537 - 16000000) as i32);
    }
    var frames: i64 = 0;
    var failed = false;
    while frames < r / 2 && !failed {          // half a second fills the queue
        let k = chunk(port, bits, s16, s32);
        if k < 0 { failed = true; } else { frames += k; }
    }
    let t0 = micros();
    frames = 0;
    while frames < 2 * r && !failed {
        let k = chunk(port, bits, s16, s32);
        if k < 0 { failed = true; } else { frames += k; }
    }
    let us = micros() - t0;
    i2s_close(port);
    var want: i64 = 0;
    if hz > 0 { want = frames * 1000000 / hz; }
    print("     made ", hz, " Hz; ", frames, " frames written in ", us, " us, ", want, " at that rate");
    check(near(hz, r, r / 500 + 1), "  i2s_rate within 0.2% of the rate asked");
    check(!failed && near(us, want, want / 100), "  the writes keep pace with it, within 1%");
}

// din alone, nothing on it: a second of zeros, from the pull-down.
fn read_zeros() {
    let port = i2s_open(BCLK, WS, -1, DIN, 16000, 16, 1);
    check(port >= 0, "din alone opens, 16 kHz mono");
    if port < 0 { return; }
    var buf: i16[>..] = [];
    for i in 256 { buf.push(1); }
    while i2s_read(port, buf, 0) > 0 {}        // what came before
    let t0 = micros();
    var n: i64 = 0;
    var not0: i64 = 0;
    var failed = false;
    while n < 16000 && !failed {
        let k = i2s_read(port, buf, -1);
        if k <= 0 { failed = true; }
        else {
            for i in k { if buf[i] != 0 { not0 += 1; } }
            n += k;
        }
    }
    let us = micros() - t0;
    let hz: i64 = i2s_rate(port);
    var want: i64 = 0;
    if hz > 0 { want = n * 1000000 / hz; }
    print("     ", n, " samples in ", us, " us (", want, " at ", hz, " Hz), ", not0, " not 0");
    check(!failed && near(us, want, want / 50), "  a second of samples in a second, within 2%");
    check(not0 == 0, "  all of them 0");
    check(i2s_write(port, buf, 0) < 0, "  and it sends nothing");
    i2s_close(port);
}

// dout == din: what it sends comes back, at a frame boundary.
fn loop_back(name: const u8[:], bits: i32, channels: i32) {
    let port = i2s_open(BCLK, WS, DOUT, DOUT, 16000, bits, channels);
    if port < 0 {
        check(false, name);
        return;
    }
    let n: i64 = 64 * (channels as i64);
    var want: i64[>..] = [];
    var x: i64 = 12345;
    for i in n {
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF;
        var v: i64 = 0;
        if bits == 16 { v = ((x >> 8) & 0xFFFF) - 32768; }
        else {
            v = ((x << 1) ^ (x >> 7)) & 0xFFFFFFFF;
            if v >= 0x80000000 { v -= 0x100000000; }
        }
        want.push(v);
    }
    var b16: i16[>..] = [];
    var b32: i32[>..] = [];
    for i in 256 {
        b16.push(0);
        b32.push(0);
    }
    var took: i64 = 0;
    if bits == 16 {
        while i2s_read(port, b16, 0) > 0 {}
        var s: i16[>..] = [];
        for v in want { s.push(v as i16); }
        took = i2s_write(port, s, -1);
    } else {
        while i2s_read32(port, b32, 0) > 0 {}
        var s: i32[>..] = [];
        for v in want { s.push(v as i32); }
        took = i2s_write32(port, s, -1);
    }
    // what comes back from the frame of the first sample that isn't 0 on,
    // 4 times what was sent at most
    var got: i64[>..] = [];
    let end = millis() + 300;
    while millis() < end {
        var k: i32 = 0;
        if bits == 16 { k = i2s_read(port, b16, 20); } else { k = i2s_read32(port, b32, 20); }
        for i in k {
            var v: i64 = 0;
            if bits == 16 { v = b16[i]; } else { v = b32[i]; }
            if got.len == 0 && v != 0 {
                for j in i - i % (channels as i64)..i {
                    if bits == 16 { got.push(b16[j]); } else { got.push(b32[j]); }
                }
            }
            if (got.len > 0 || v != 0) && got.len < 4 * n { got.push(v); }
        }
    }
    i2s_close(port);
    var at: i64 = -1;
    var i: i64 = 0;
    while at < 0 && i + n <= got.len {
        if got[i] == want[0] {
            var all = true;
            for j in n { if got[i + j] != want[j] { all = false; } }
            if all { at = i; }
        }
        i += 1;
    }
    let ok = took == n && at >= 0 && at % channels == 0;
    if !ok {
        var nz: i64 = -1;
        for j in got.len { if nz < 0 && got[j] != 0 { nz = j; } }
        print("     took ", took, " of ", n, "; read ", got.len, ", found at ", at, ", first not 0 at ", nz);
        if nz >= 0 {
            var show: i64[>..] = [];
            for j in nz..got.len { if j < nz + 8 { show.push(got[j]); } }
            print("     got  ", show);
        }
        var head: i64[>..] = [];
        for j in 8 { head.push(want[j]); }
        print("     want ", head);
    }
    check(ok, name);
}

// i2s_close sends what is queued, and a frame of zeros: dout makes every
// edge the frames have, back down to 0. 1000 frames a second, slow enough
// for pin_count.
fn close_drains() {
    let port = i2s_open(BCLK, WS, DOUT, -1, 1000, 16, 2);
    check(port >= 0, "1 kHz stereo opens");
    if port < 0 { return; }
    let s: i16[>..] = [0x00FF, 0x0F0F, 0x7FFF, -32768, 0x3C3C, 1, 0x1234, -2, 0x0180, 0x4001];
    var edges: i64 = 0;
    var last: i64 = 0;
    for v in s {
        let w = wire(v, 16);
        for b: i64 in 0..16 {
            let bit = (w >> (15 - b)) & 1;
            if bit != last {
                edges += 1;
                last = bit;
            }
        }
    }
    if last != 0 { edges += 1; }
    pin_watch(DOUT, CHANGE | COUNT_ONLY, 0);
    let c0 = pin_count(DOUT);
    let took = i2s_write(port, s, 0);
    i2s_close(port);
    let seen = pin_count(DOUT) - c0;
    pin_watch(DOUT, 0, 0);
    print("     ", seen, " edges on dout, ", edges, " in the frames");
    check(took == s.len && seen == edges, "i2s_close sends what is queued, then zeros");
}

fn two_ports() {
    let a = i2s_open(BCLK, WS, DOUT, -1, 16000, 16, 2);
    let b = i2s_open(BCLK2, WS2, DOUT2, -1, 8000, 32, 1);
    check(a >= 0 && b >= 0 && a != b, "two ports at once");
    check(near(i2s_rate(a), 16000, 32) && near(i2s_rate(b), 8000, 16), "  each at its own rate");
    var s16: i16[>..] = [];
    for i in 3200 { s16.push((i % 300) as i16); }   // 100 ms of 16 kHz stereo
    var s32: i32[>..] = [];
    for i in 800 { s32.push((i * 1000) as i32); }   // 100 ms of 8 kHz mono
    let t0 = millis();
    let ka = i2s_write(a, s16, -1);
    let kb = i2s_write32(b, s32, -1);
    check(ka == 3200 && kb == 800, "  and each takes its samples");
    if BCLK3 >= 0 {
        check(i2s_open(BCLK3, WS3, DOUT3, -1, 16000, 16, 2) < 0, "  a third can't open (two at most)");
    }
    i2s_close(a);
    i2s_close(b);
    print("     both written and closed in ", millis() - t0, " ms");
}

fn refusals() {
    check(i2s_open(BCLK, WS, -1, -1, 16000, 16, 2) < 0, "no data pin is refused");
    check(i2s_open(BCLK, WS, DOUT, -1, 16000, 24, 2) < 0, "24 bits are refused (32 take a 24-bit sample)");
    check(i2s_open(BCLK, WS, DOUT, -1, 16000, 16, 3) < 0, "3 channels are refused");
    check(i2s_open(BCLK, WS, DOUT, -1, 0, 16, 2) < 0, "a rate of 0 is refused");
    check(i2s_open(-1, WS, DOUT, -1, 16000, 16, 2) < 0 && i2s_open(BCLK, -1, DOUT, -1, 16000, 16, 2) < 0,
          "no bclk or no ws is refused");
    let p = i2s_open(BCLK, WS, DOUT, -1, 16000, 16, 2);
    var s16: i16[>..] = [1, 2, 3];
    var s32: i32[>..] = [1, 2];
    check(p >= 0 && i2s_write(p, s16, -1) == 2, "a stereo port takes whole frames: 2 of 3 samples");
    check(i2s_write32(p, s32, 0) < 0, "a 16-bit port refuses 32-bit samples");
    check(i2s_read(p, s16, 0) < 0, "a port with no din reads nothing");
    let q = i2s_open(BCLK, WS, DOUT, -1, 8000, 16, 1);
    check(q >= 0 && near(i2s_rate(q), 8000, 16) && (p == q || i2s_rate(p) < 0),
          "a port on the same bclk opens anew");
    i2s_close(q);
    check(i2s_write(q, s16, 0) < 0 && i2s_rate(q) < 0, "a closed port refuses them");
}

fn main() {
    let h7 = adc_bits() == 16;
    let pico = cpu_mhz() == 150;
    let s3 = !h7 && !pico && dac_bits() == 0;
    if h7 {
        BCLK = 29; WS = 28; DOUT = 31; DIN = 30;
        BCLK2 = 5; WS2 = 4; DOUT2 = 7;
        BCLK3 = -1;
        LOOPBACK = false;
    } else if pico {
        BCLK = 2; WS = 3; DOUT = 4; DIN = 5;
        BCLK2 = 6; WS2 = 7; DOUT2 = 8;
        BCLK3 = 10; WS3 = 11; DOUT3 = 12;
    } else if !s3 {
        BCLK2 = 25; WS2 = 26; DOUT2 = 27;
    }
    print("I2S check, ", cpu_mhz(), " MHz: bclk ", BCLK, ", ws ", WS, ", dout ", DOUT, ", din ", DIN,
          "; a second port on ", BCLK2, ", ", WS2, ", ", DOUT2);

    // --- framing, read back from the pins at a slow rate
    let st16: i64[>..] = [0x1234, -2, 0x7F00, 0x00FF, -32768, 32767, 0x0F0F, 0x4001];
    framing("16-bit stereo at 200 Hz: left while ws is low, MSB first, a bit after ws", 16, 2, 200, st16);
    let mono16: i64[>..] = [0x5A5A, -4096, 0x0180];
    framing("16-bit mono: each sample in both slots", 16, 1, 200, mono16);
    let st32: i64[>..] = [0x12345678, -2, 0x7F00FF00, 0x00C0FFEE];
    framing("32-bit stereo at 160 Hz", 32, 2, 160, st32);
    let mono32: i64[>..] = [-1985229329, 0x00ABCD00];
    framing("32-bit mono", 32, 1, 160, mono32);

    // --- rates
    let rates: i32[>..] = [8000, 16000, 44100, 48000];
    for r in rates { pace(r, 16); }
    pace(48000, 32);

    // --- reading
    read_zeros();
    if LOOPBACK {
        loop_back("dout == din reads back 16-bit stereo", 16, 2);
        loop_back("  16-bit mono", 16, 1);
        loop_back("  32-bit stereo", 32, 2);
        loop_back("  32-bit mono", 32, 1);
    } else {
        check(i2s_open(BCLK, WS, DOUT, DOUT, 16000, 16, 2) < 0, "dout == din is refused (no loopback)");
    }

    close_drains();
    two_ports();
    refusals();
    print("fails: ", FAILS);
}
