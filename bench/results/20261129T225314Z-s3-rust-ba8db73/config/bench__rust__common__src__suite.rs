// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//! The suite as one async program, the same on every board: Embassy tasks
//! for workers, embassy-sync channels for queues. A board gives it the
//! console, its timer and the executors workers may run on (`Board`).
//!
//! A task runs until it awaits: Embassy's executors are cooperative. So
//! the busy worker in the timer benchmark yields every 4096 iterations,
//! where it checks whether to stop, as the C worker checks its queue.

use core::hint::black_box;

use embassy_executor::{SendSpawner, Spawner};
use embassy_sync::blocking_mutex::raw::CriticalSectionRawMutex as M;
use embassy_sync::channel::Channel;
use embassy_sync::signal::Signal;
use embassy_time::{Duration, Instant, with_timeout};
use static_cell::ConstStaticCell;

use crate::*;

pub fn now_us() -> i64 {
    Instant::now().as_micros() as i64
}

/// The timer's ticks, stamped with now_us() by the board's interrupt.
pub static TICKS: Channel<M, i64, 16> = Channel::new();

pub struct Board {
    pub cpu_mhz: i64,
    pub hardware_threads: i64,
    pub core_id: fn() -> i64,
    /// Starts the periodic timer whose interrupt sends to TICKS.
    pub timer_start: fn(u32),
    pub timer_stop: fn(),
    /// Where the scaling benchmark's workers run, worker j on executor
    /// j % len: one per core.
    pub executors: &'static [SendSpawner],
}

#[derive(Clone, Copy)]
struct Msg {
    seq: i64,
    v: i64,
}

static READY: Channel<M, i64, 4> = Channel::new();
static GO: Channel<M, i64, 1> = Channel::new();
static MSG: Channel<M, Msg, QUEUE_MSGS> = Channel::new();
static PING: Channel<M, i64, 4> = Channel::new();
static PONG: Channel<M, i64, 4> = Channel::new();
static PART: Channel<M, i64, 4> = Channel::new();
static STOP: Channel<M, i64, 1> = Channel::new();
static SPUN: Channel<M, i64, 1> = Channel::new();

/// A worker's end, which its joiner awaits: one per worker that can run at
/// once.
type Done = Signal<M, ()>;
static DONE: [Done; 4] = [Done::new(), Done::new(), Done::new(), Done::new()];

#[embassy_executor::task]
async fn producer(core: i64, done: &'static Done) {
    READY.send(core).await;
    let k = GO.receive().await;
    for i in 0..k {
        MSG.send(Msg { seq: i, v: i * 3 }).await;
    }
    done.signal(());
}

#[embassy_executor::task]
async fn ponger(core: i64, done: &'static Done) {
    READY.send(core).await;
    loop {
        let p = PING.receive().await;
        if p < 0 {
            break;
        }
        PONG.send(p).await;
    }
    done.signal(());
}

#[embassy_executor::task]
async fn noop(done: &'static Done) {
    done.signal(());
}

#[embassy_executor::task(pool_size = 4)]
async fn mandel_part(j: i32, k: i32, done: &'static Done) {
    let mut total = 0;
    let mut py = j;
    while py < SCALE_H {
        total += mandel_row64(py, SCALE_W, SCALE_H, SCALE_IT);
        py += k;
    }
    PART.send(total).await;
    done.signal(());
}

#[embassy_executor::task]
async fn spinner(done: &'static Done) {
    let mut n = 0i64;
    loop {
        n += 1;
        if n % 4096 == 0 {
            if STOP.try_receive().is_ok() {
                break;
            }
            embassy_futures::yield_now().await;
        }
    }
    SPUN.send(n).await;
    done.signal(());
}

async fn join(done: &'static Done) {
    done.wait().await;
}

static BUF: ConstStaticCell<[u8; CRC_BYTES]> = ConstStaticCell::new([0; CRC_BYTES]);
static A: ConstStaticCell<[i32; SORT_N]> = ConstStaticCell::new([0; SORT_N]);
static MA: ConstStaticCell<[f32; MAT_N * MAT_N]> = ConstStaticCell::new([0.0; MAT_N * MAT_N]);
static MB: ConstStaticCell<[f32; MAT_N * MAT_N]> = ConstStaticCell::new([0.0; MAT_N * MAT_N]);
static MC: ConstStaticCell<[f32; MAT_N * MAT_N]> = ConstStaticCell::new([0.0; MAT_N * MAT_N]);
static SAMPLES: ConstStaticCell<[i64; TIMER_TICKS + 16]> = ConstStaticCell::new([0; TIMER_TICKS + 16]);
static GAPS: ConstStaticCell<[i64; TIMER_TICKS]> = ConstStaticCell::new([0; TIMER_TICKS]);
static WAKE: ConstStaticCell<[i64; TIMER_TICKS]> = ConstStaticCell::new([0; TIMER_TICKS]);

struct Compute {
    buf: &'static mut [u8; CRC_BYTES],
    a: &'static mut [i32; SORT_N],
    ma: &'static mut [f32; MAT_N * MAT_N],
    mb: &'static mut [f32; MAT_N * MAT_N],
    mc: &'static mut [f32; MAT_N * MAT_N],
    c: u32,
    n: i64,
}

fn compute(out: &mut Out) {
    let mut t = [0i64; REPS];
    for r in 0..WARMUP + REPS {
        let t0 = now_us();
        let mut last = 0;
        for _ in 0..CLOCK_READS {
            last = now_us();
        }
        if r >= WARMUP {
            t[r - WARMUP] = last - t0;
        }
    }
    out.emit("clock_1000", "us", &t);
    out.check("clock_1000", CLOCK_READS as i64);

    let mut s = Compute { buf: BUF.take(), a: A.take(), ma: MA.take(), mb: MB.take(), mc: MC.take(), c: 0, n: 0 };
    crc_fill(&mut s.buf[..]);
    // black_box keeps the compiler from computing a run's result once for
    // every repetition, which it can because the inputs never change: the
    // C build reads them from globals it can't see through.
    timed(out, now_us, "crc32", &mut s, |_| {}, |s| s.c = crc32(black_box(&s.buf[..])), |s| s.c as i64);
    timed(out, now_us, "heapsort", &mut s, |s| sort_fill(&mut s.a[..]), |s| heapsort(black_box(&mut s.a[..])),
          |s| sort_check(&s.a[..]) as i64);
    timed(out, now_us, "mandel_f64", &mut s, |_| {},
          |s| s.n = mandel64(black_box(MANDEL_W), black_box(MANDEL_H), black_box(MANDEL_IT)), |s| s.n);
    timed(out, now_us, "mandel_f32", &mut s, |_| {},
          |s| s.n = mandel32(black_box(MANDEL_W), black_box(MANDEL_H), black_box(MANDEL_IT)), |s| s.n);
    mat_fill(&mut s.ma[..], &mut s.mb[..]);
    timed(out, now_us, "matmul_f32", &mut s, |_| {},
          |s| matmul(black_box(&s.ma[..]), black_box(&s.mb[..]), &mut s.mc[..]), |s| mat_check(&s.mc[..]));
}

async fn queue_tput(out: &mut Out, b: &Board, sp: &Spawner) {
    let mut t = [0i64; REPS];
    let mut sum = 0;
    let mut worker_core = 0;
    for r in 0..WARMUP + REPS {
        sp.spawn(producer((b.core_id)(), &DONE[0]).unwrap());
        worker_core = READY.receive().await;
        let t0 = now_us();
        GO.send(QUEUE_MSGS as i64).await;
        sum = 0;
        for _ in 0..QUEUE_MSGS {
            let m = MSG.receive().await;
            let _ = m.seq;
            sum += m.v;
        }
        let dt = now_us() - t0;
        join(&DONE[0]).await;
        if r >= WARMUP {
            t[r - WARMUP] = dt;
        }
    }
    out.s("@meta queue_worker_core ").i(worker_core).s(" main_core ").i((b.core_id)()).end();
    out.emit("queue_2000", "us", &t);
    out.check("queue_2000", sum);
}

async fn pingpong(out: &mut Out, b: &Board, sp: &Spawner, samples: &mut [i64]) {
    let mut n = 0;
    sp.spawn(ponger((b.core_id)(), &DONE[0]).unwrap());
    READY.receive().await;
    for r in 0..WARMUP * 10 + PING_ROUNDS * 5 {
        let t0 = now_us();
        PING.send(r as i64).await;
        let p = PONG.receive().await;
        let dt = now_us() - t0;
        if r >= WARMUP * 10 && p == r as i64 {
            samples[n] = dt;
            n += 1;
        }
    }
    PING.send(-1).await;
    join(&DONE[0]).await;
    out.emit("pingpong", "us", &samples[..n]);
    out.check("pingpong", n as i64);
}

async fn spawn_wait(out: &mut Out, sp: &Spawner, samples: &mut [i64]) {
    let mut n = 0;
    for r in 0..WARMUP + SPAWN_N {
        let t0 = now_us();
        sp.spawn(noop(&DONE[0]).unwrap());
        join(&DONE[0]).await;
        let dt = now_us() - t0;
        if r >= WARMUP {
            samples[n] = dt;
            n += 1;
        }
    }
    out.emit("spawn_wait", "us", &samples[..n]);
    out.check("spawn_wait", n as i64);
}

async fn scaling(out: &mut Out, b: &Board) {
    for (k, name) in [(1usize, "scale_1w"), (2, "scale_2w"), (4, "scale_4w")] {
        let mut t = [0i64; REPS];
        let mut total = 0;
        for r in 0..WARMUP + REPS {
            let t0 = now_us();
            for j in 0..k {
                let ex = &b.executors[j % b.executors.len()];
                ex.spawn(mandel_part(j as i32, k as i32, &DONE[j]).unwrap());
            }
            total = 0;
            for _ in 0..k {
                total += PART.receive().await;
            }
            for d in &DONE[..k] {
                join(d).await;
            }
            let dt = now_us() - t0;
            if r >= WARMUP {
                t[r - WARMUP] = dt;
            }
        }
        out.emit(name, "us", &t);
        out.check(name, total);
    }
    let mut serial = 0i64;
    timed(out, now_us, "scale_main", &mut serial, |_| {},
          |s| *s = mandel64(black_box(SCALE_W), black_box(SCALE_H), black_box(SCALE_IT)), |s| *s);
}

async fn timer_run(out: &mut Out, b: &Board, name: [&str; 3], gaps: &mut [i64], wake: &mut [i64]) {
    let (mut ng, mut nw) = (0, 0);
    let mut missed = 0i64;
    let mut last = -1i64;
    (b.timer_start)(TIMER_US);
    for i in 0..TIMER_TICKS + 10 {
        let got = with_timeout(Duration::from_millis(100), TICKS.receive()).await;
        let now = now_us();
        let Ok(at) = got else {
            missed += 1;
            continue;
        };
        if i >= 10 {
            wake[nw] = now - at;
            nw += 1;
            if last >= 0 {
                gaps[ng] = at - last;
                ng += 1;
            }
        }
        last = at;
    }
    (b.timer_stop)();
    TICKS.clear();
    out.emit(name[1], "us", &gaps[..ng]);
    out.emit(name[2], "us", &wake[..nw]);
    out.check(name[0], missed);
}

async fn timers(out: &mut Out, b: &Board, sp: &Spawner) {
    let (gaps, wake) = (GAPS.take(), WAKE.take());
    timer_run(out, b, ["timer_idle", "timer_idle_gap", "timer_idle_wake"], gaps, wake).await;
    sp.spawn(spinner(&DONE[0]).unwrap());
    timer_run(out, b, ["timer_busy", "timer_busy_gap", "timer_busy_wake"], gaps, wake).await;
    STOP.send(0).await;
    SPUN.receive().await;
    join(&DONE[0]).await;
}

/// The whole suite, on the executor `sp` spawns on.
pub async fn run(out: &mut Out, b: &Board, sp: Spawner) {
    let samples = SAMPLES.take();
    out.s("@meta impl rust").end();
    out.meta("cpu_mhz", b.cpu_mhz);
    out.meta("main_core", (b.core_id)());
    out.meta("hardware_threads", b.hardware_threads);
    compute(out);
    queue_tput(out, b, &sp).await;
    pingpong(out, b, &sp, &mut samples[..]).await;
    spawn_wait(out, &sp, &mut samples[..]).await;
    scaling(out, b).await;
    timers(out, b, &sp).await;
    out.s("@done").end();
}
