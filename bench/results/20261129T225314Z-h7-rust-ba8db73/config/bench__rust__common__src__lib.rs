// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//! MicroGoose benchmark suite, Rust implementation: the workloads of
//! bench/goose/bench.goose and bench/c/bench.c, written the way a Rust
//! programmer would write them, with the same parameters and output
//! protocol (docs/benchmarks/methodology.md).
//!
//! This crate holds what doesn't depend on the board or the executor: the
//! parameters, the compute workloads and the protocol lines. Each board's
//! project runs them and adds the tasks, channels and timer.
#![no_std]

pub mod suite;

pub const WARMUP: usize = 2;
pub const REPS: usize = 15;

pub const CRC_BYTES: usize = 16384;
pub const SORT_N: usize = 2048;
pub const MANDEL_W: i32 = 48;
pub const MANDEL_H: i32 = 32;
pub const MANDEL_IT: i32 = 128;
pub const MAT_N: usize = 32;
pub const SCALE_W: i32 = 64;
pub const SCALE_H: i32 = 48;
pub const SCALE_IT: i32 = 256;
pub const QUEUE_MSGS: usize = 2000;
pub const PING_ROUNDS: usize = 200;
pub const SPAWN_N: usize = 50;
pub const TIMER_TICKS: usize = 1000;
pub const TIMER_US: u32 = 1000;
pub const CLOCK_READS: usize = 1000;

// ---- output: one protocol line at a time, written by the board ----

pub struct Out {
    buf: [u8; 512],
    len: usize,
    write: fn(&[u8]),
}

impl Out {
    pub const fn new(write: fn(&[u8])) -> Self {
        Out { buf: [0; 512], len: 0, write }
    }

    pub fn s(&mut self, s: &str) -> &mut Self {
        for &b in s.as_bytes() {
            if self.len < self.buf.len() - 1 {
                self.buf[self.len] = b;
                self.len += 1;
            }
        }
        self
    }

    pub fn i(&mut self, v: i64) -> &mut Self {
        let mut d = [0u8; 20];
        let mut n = 0;
        let mut u = v.unsigned_abs();
        loop {
            d[n] = b'0' + (u % 10) as u8;
            n += 1;
            u /= 10;
            if u == 0 {
                break;
            }
        }
        if v < 0 {
            self.s("-");
        }
        while n > 0 {
            n -= 1;
            if self.len < self.buf.len() - 1 {
                self.buf[self.len] = d[n];
                self.len += 1;
            }
        }
        self
    }

    pub fn end(&mut self) {
        self.buf[self.len] = b'\n';
        (self.write)(&self.buf[..self.len + 1]);
        self.len = 0;
    }

    /// `@v name unit v...`, 20 values a line.
    pub fn emit(&mut self, name: &str, unit: &str, v: &[i64]) {
        for chunk in v.chunks(20) {
            self.s("@v ").s(name).s(" ").s(unit);
            for &x in chunk {
                self.s(" ").i(x);
            }
            self.end();
        }
    }

    pub fn check(&mut self, name: &str, v: i64) {
        self.s("@check ").s(name).s(" ").i(v).end();
    }

    pub fn meta(&mut self, key: &str, v: i64) {
        self.s("@meta ").s(key).s(" ").i(v).end();
    }
}

// ---- compute workloads ----

fn lcg(s: u32) -> u32 {
    s.wrapping_mul(1103515245).wrapping_add(12345)
}

pub fn crc_fill(buf: &mut [u8]) {
    let mut s = 1u32;
    for b in buf.iter_mut() {
        s = lcg(s);
        *b = (s >> 16) as u8;
    }
}

pub fn crc32(buf: &[u8]) -> u32 {
    let mut c = 0xFFFF_FFFFu32;
    for &b in buf {
        c ^= b as u32;
        for _ in 0..8 {
            c = if c & 1 != 0 { (c >> 1) ^ 0xEDB8_8320 } else { c >> 1 };
        }
    }
    !c
}

pub fn sort_fill(a: &mut [i32]) {
    let mut s = 2u32;
    for x in a.iter_mut() {
        s = lcg(s);
        *x = (s >> 1) as i32;
    }
}

fn sift_down(a: &mut [i32], start: usize, end: usize) {
    let mut root = start;
    loop {
        let child = 2 * root + 1;
        if child > end {
            break;
        }
        let mut sw = root;
        if a[sw] < a[child] {
            sw = child;
        }
        if child + 1 <= end && a[sw] < a[child + 1] {
            sw = child + 1;
        }
        if sw == root {
            break;
        }
        a.swap(root, sw);
        root = sw;
    }
}

pub fn heapsort(a: &mut [i32]) {
    let n = a.len();
    for start in (0..=(n - 2) / 2).rev() {
        sift_down(a, start, n - 1);
    }
    let mut end = n - 1;
    while end > 0 {
        a.swap(end, 0);
        end -= 1;
        sift_down(a, 0, end);
    }
}

pub fn sort_check(a: &[i32]) -> u32 {
    let mut h = 0u32;
    for i in 0..a.len() {
        if i > 0 && a[i - 1] > a[i] {
            return 0;
        }
        h = h.wrapping_mul(31).wrapping_add(a[i] as u32);
    }
    h
}

pub fn mandel_row64(py: i32, w: i32, h: i32, maxit: i32) -> i64 {
    let mut total = 0i64;
    let cy = -1.0 + 2.0 * py as f64 / h as f64;
    for px in 0..w {
        let cx = -2.0 + 3.0 * px as f64 / w as f64;
        let (mut x, mut y) = (0.0f64, 0.0f64);
        let mut i = 0;
        while i < maxit && x * x + y * y <= 4.0 {
            let nx = x * x - y * y + cx;
            y = 2.0 * x * y + cy;
            x = nx;
            i += 1;
        }
        total += i as i64;
    }
    total
}

pub fn mandel64(w: i32, h: i32, maxit: i32) -> i64 {
    (0..h).map(|py| mandel_row64(py, w, h, maxit)).sum()
}

pub fn mandel32(w: i32, h: i32, maxit: i32) -> i64 {
    let mut total = 0i64;
    for py in 0..h {
        let cy = -1.0f32 + 2.0 * py as f32 / h as f32;
        for px in 0..w {
            let cx = -2.0f32 + 3.0 * px as f32 / w as f32;
            let (mut x, mut y) = (0.0f32, 0.0f32);
            let mut i = 0;
            while i < maxit && x * x + y * y <= 4.0 {
                let nx = x * x - y * y + cx;
                y = 2.0 * x * y + cy;
                x = nx;
                i += 1;
            }
            total += i as i64;
        }
    }
    total
}

pub fn mat_fill(ma: &mut [f32], mb: &mut [f32]) {
    for i in 0..MAT_N {
        for j in 0..MAT_N {
            ma[i * MAT_N + j] = (((i * j) % 7) as i32 - 3) as f32 * 0.25;
            mb[i * MAT_N + j] = (((i + j) % 5) as i32 - 2) as f32 * 0.5;
        }
    }
}

pub fn matmul(ma: &[f32], mb: &[f32], mc: &mut [f32]) {
    for i in 0..MAT_N {
        for j in 0..MAT_N {
            let mut s = 0.0f32;
            for k in 0..MAT_N {
                s += ma[i * MAT_N + k] * mb[k * MAT_N + j];
            }
            mc[i * MAT_N + j] = s;
        }
    }
}

pub fn mat_check(mc: &[f32]) -> i64 {
    let s: f64 = mc.iter().map(|&x| x as f64).sum();
    (s * 4.0) as i64
}

/// Runs `work` WARMUP + REPS times, timing only `work`: `prep` comes
/// before each run and `result` after it, as in bench.c's TIMED. Reports
/// the samples and the last result.
pub fn timed<S>(
    out: &mut Out,
    now_us: fn() -> i64,
    name: &str,
    state: &mut S,
    prep: impl Fn(&mut S),
    work: impl Fn(&mut S),
    result: impl Fn(&mut S) -> i64,
) {
    let mut t = [0i64; REPS];
    let mut c = 0;
    for r in 0..WARMUP + REPS {
        prep(state);
        let t0 = now_us();
        work(state);
        let dt = now_us() - t0;
        if r >= WARMUP {
            t[r - WARMUP] = dt;
        }
        c = result(state);
    }
    out.emit(name, "us", &t);
    out.check(name, c);
}
