// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//! The Rust benchmarks on the STM32H743, on Embassy.
//!
//! The chip is set up as MicroGoose's port and the C reference set it up:
//! 400 MHz from the internal oscillator, both caches on, the RTT console at
//! the start of DTCM, the stack at the top of DTCM, and the benchmark timer
//! on TIM5 at 1 MHz with its interrupt at priority 3.
//!
//! What differs is the concurrency, which is Rust's own: workers are
//! Embassy tasks on one cooperative executor, queues are embassy-sync
//! channels, and a task runs until it awaits. So the busy worker in the
//! timer benchmark yields every 4096 iterations, where it checks whether to
//! stop, as the C worker does; the C worker is preempted instead.
#![no_std]
#![no_main]

use core::hint::black_box;
use core::ptr::write_volatile;
use core::sync::atomic::{Ordering, compiler_fence};

use bench_common::*;
use embassy_executor::Spawner;
use embassy_stm32::interrupt::{InterruptExt, Priority};
use embassy_stm32::pac;
use embassy_stm32::pac::interrupt;
use embassy_sync::blocking_mutex::raw::CriticalSectionRawMutex as M;
use embassy_sync::channel::Channel;
use embassy_sync::signal::Signal;
use embassy_time::{Duration, Instant, with_timeout};
use static_cell::ConstStaticCell;

// ---- RTT console: SEGGER's control block, at the addresses mg_h7.c uses ----

#[repr(C)]
struct RttBuf {
    name: *const u8,
    buf: *mut u8,
    size: u32,
    wr: u32,
    rd: u32,
    flags: u32,
}
#[repr(C)]
struct RttCb {
    id: [u8; 16],
    max_up: i32,
    max_down: i32,
    up: RttBuf,
    down: RttBuf,
}

const DTCM_BASE: usize = 0x2000_0000;
const RTT_UP: usize = DTCM_BASE + 0x100;
const RTT_UP_SIZE: u32 = 0x2000;
const RTT_DOWN: usize = RTT_UP + RTT_UP_SIZE as usize;

fn rtt() -> *mut RttCb {
    DTCM_BASE as *mut RttCb
}

fn rtt_init() {
    static NAME: &[u8] = b"Terminal\0";
    unsafe {
        core::ptr::write_bytes(rtt() as *mut u8, 0, core::mem::size_of::<RttCb>());
        let cb = &mut *rtt();
        cb.max_up = 1;
        cb.max_down = 1;
        cb.up = RttBuf { name: NAME.as_ptr(), buf: RTT_UP as *mut u8, size: RTT_UP_SIZE, wr: 0, rd: 0, flags: 0 };
        cb.down = RttBuf { name: NAME.as_ptr(), buf: RTT_DOWN as *mut u8, size: 16, wr: 0, rd: 0, flags: 0 };
        compiler_fence(Ordering::SeqCst);
        cortex_m::asm::dmb();
        cb.id[..11].copy_from_slice(b"SEGGER RTT\0");
        cortex_m::asm::dmb();
    }
}

/// Waits up to about 2 s for room when the host isn't reading, then drops.
fn rtt_write(mut p: &[u8]) {
    let up = unsafe { &mut (*rtt()).up };
    let mut from: Option<u32> = None;
    while !p.is_empty() {
        let rd = unsafe { core::ptr::read_volatile(&up.rd) };
        let wr = up.wr;
        let room = if rd > wr { rd - wr - 1 } else { up.size - wr - if rd == 0 { 1 } else { 0 } };
        if room == 0 {
            let f = *from.get_or_insert_with(cortex_m::peripheral::DWT::cycle_count);
            if cortex_m::peripheral::DWT::cycle_count().wrapping_sub(f) > 800_000_000 {
                return;
            }
            continue;
        }
        from = None;
        let n = (room as usize).min(p.len());
        unsafe {
            core::ptr::copy_nonoverlapping(p.as_ptr(), up.buf.add(wr as usize), n);
            cortex_m::asm::dmb();
            let nw = wr + n as u32;
            write_volatile(&mut up.wr, if nw == up.size { 0 } else { nw });
        }
        p = &p[n..];
    }
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    rtt_write(b"\n@meta error panic\n");
    loop {
        cortex_m::asm::wfi();
    }
}

// ---- the clock and the timer ----

fn now_us() -> i64 {
    Instant::now().as_micros() as i64
}

static TICKS: Channel<M, i64, 16> = Channel::new();

#[interrupt]
fn TIM5() {
    let t = pac::TIM5;
    if !t.sr().read().uif() {
        return;
    }
    t.sr().write(|w| w.set_uif(false));
    let _ = TICKS.try_send(now_us());
}

fn timer_start(period_us: u32) {
    pac::RCC.apb1lenr().modify(|w| w.set_tim5en(true));
    let t = pac::TIM5;
    t.cr1().write(|w| w.set_urs(pac::timer::vals::Urs::COUNTER_ONLY));
    t.psc().write_value(200 - 1); // APB1 timers run at 200 MHz
    t.arr().write_value(period_us - 1);
    t.egr().write(|w| w.set_ug(true));
    t.sr().write_value(Default::default());
    t.dier().write(|w| w.set_uie(true));
    pac::Interrupt::TIM5.set_priority(Priority::P3);
    unsafe { pac::Interrupt::TIM5.enable() };
    t.cr1().modify(|w| {
        w.set_arpe(true);
        w.set_cen(true);
    });
}

fn timer_stop() {
    let t = pac::TIM5;
    t.cr1().write_value(Default::default());
    t.dier().write_value(Default::default());
    pac::Interrupt::TIM5.disable();
    TICKS.clear();
}

// ---- the board's console ----

static OUT: ConstStaticCell<Out> = ConstStaticCell::new(Out::new(rtt_write));

// ---- tasks and channels ----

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
async fn producer(done: &'static Done) {
    READY.send(0).await;
    let k = GO.receive().await;
    for i in 0..k {
        MSG.send(Msg { seq: i, v: i * 3 }).await;
    }
    done.signal(());
}

#[embassy_executor::task]
async fn ponger(done: &'static Done) {
    READY.send(0).await;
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

// ---- the suite ----

struct Compute {
    buf: &'static mut [u8; CRC_BYTES],
    a: &'static mut [i32; SORT_N],
    ma: &'static mut [f32; MAT_N * MAT_N],
    mb: &'static mut [f32; MAT_N * MAT_N],
    mc: &'static mut [f32; MAT_N * MAT_N],
    c: u32,
    n: i64,
}

static BUF: ConstStaticCell<[u8; CRC_BYTES]> = ConstStaticCell::new([0; CRC_BYTES]);
static A: ConstStaticCell<[i32; SORT_N]> = ConstStaticCell::new([0; SORT_N]);
static MA: ConstStaticCell<[f32; MAT_N * MAT_N]> = ConstStaticCell::new([0.0; MAT_N * MAT_N]);
static MB: ConstStaticCell<[f32; MAT_N * MAT_N]> = ConstStaticCell::new([0.0; MAT_N * MAT_N]);
static MC: ConstStaticCell<[f32; MAT_N * MAT_N]> = ConstStaticCell::new([0.0; MAT_N * MAT_N]);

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

async fn queue_tput(out: &mut Out, sp: &Spawner) {
    let mut t = [0i64; REPS];
    let mut sum = 0;
    for r in 0..WARMUP + REPS {
        sp.spawn(producer(&DONE[0]).unwrap());
        READY.receive().await;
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
    out.s("@meta queue_worker_core 0 main_core 0").end();
    out.emit("queue_2000", "us", &t);
    out.check("queue_2000", sum);
}

static SAMPLES: ConstStaticCell<[i64; TIMER_TICKS + 16]> = ConstStaticCell::new([0; TIMER_TICKS + 16]);

async fn pingpong(out: &mut Out, sp: &Spawner, samples: &mut [i64]) {
    let mut n = 0;
    sp.spawn(ponger(&DONE[0]).unwrap());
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

async fn scaling(out: &mut Out, sp: &Spawner) {
    for (k, name) in [(1, "scale_1w"), (2, "scale_2w"), (4, "scale_4w")] {
        let mut t = [0i64; REPS];
        let mut total = 0;
        for r in 0..WARMUP + REPS {
            let t0 = now_us();
            for j in 0..k {
                sp.spawn(mandel_part(j as i32, k as i32, &DONE[j]).unwrap());
            }
            total = 0;
            for _ in 0..k {
                total += PART.receive().await;
            }
            for j in 0..k {
                join(&DONE[j]).await;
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

async fn timer_run(out: &mut Out, gap_name: &str, wake_name: &str, name: &str, gaps: &mut [i64], wake: &mut [i64]) {
    let (mut ng, mut nw) = (0, 0);
    let mut missed = 0i64;
    let mut last = -1i64;
    timer_start(TIMER_US);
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
    timer_stop();
    out.emit(gap_name, "us", &gaps[..ng]);
    out.emit(wake_name, "us", &wake[..nw]);
    out.check(name, missed);
}

static GAPS: ConstStaticCell<[i64; TIMER_TICKS]> = ConstStaticCell::new([0; TIMER_TICKS]);
static WAKE: ConstStaticCell<[i64; TIMER_TICKS]> = ConstStaticCell::new([0; TIMER_TICKS]);

async fn timers(out: &mut Out, sp: &Spawner) {
    let (gaps, wake) = (GAPS.take(), WAKE.take());
    timer_run(out, "timer_idle_gap", "timer_idle_wake", "timer_idle", gaps, wake).await;
    sp.spawn(spinner(&DONE[0]).unwrap());
    timer_run(out, "timer_busy_gap", "timer_busy_wake", "timer_busy", gaps, wake).await;
    STOP.send(0).await;
    SPUN.receive().await;
    join(&DONE[0]).await;
}

/// SYSCLK from the cycle counter over 100 ms of the time driver's clock.
async fn cpu_mhz() -> i64 {
    let c0 = cortex_m::peripheral::DWT::cycle_count();
    embassy_time::Timer::after_millis(100).await;
    let c1 = cortex_m::peripheral::DWT::cycle_count();
    ((c1.wrapping_sub(c0) as i64) + 50_000) / 100_000
}

#[embassy_executor::main]
async fn main(sp: Spawner) {
    let mut config = embassy_stm32::Config::default();
    {
        use embassy_stm32::rcc::*;
        config.rcc.hsi = Some(HSIPrescaler::DIV1);
        config.rcc.pll1 = Some(Pll {
            source: PllSource::HSI,
            prediv: PllPreDiv::DIV4,
            mul: PllMul::MUL50,
            divp: Some(PllDiv::DIV2),
            divq: Some(PllDiv::DIV8),
            divr: Some(PllDiv::DIV2),
            fracn: None,
        });
        config.rcc.sys = Sysclk::PLL1_P;
        config.rcc.ahb_pre = AHBPrescaler::DIV2;
        config.rcc.apb1_pre = APBPrescaler::DIV2;
        config.rcc.apb2_pre = APBPrescaler::DIV2;
        config.rcc.apb3_pre = APBPrescaler::DIV2;
        config.rcc.apb4_pre = APBPrescaler::DIV2;
        config.rcc.voltage_scale = VoltageScale::Scale1;
    }
    let _p = embassy_stm32::init(config);

    let mut cp = unsafe { cortex_m::Peripherals::steal() };
    cp.SCB.enable_icache();
    cp.SCB.enable_dcache(&mut cp.CPUID);
    cp.DCB.enable_trace();
    cp.DWT.enable_cycle_counter();
    rtt_init();

    let out = OUT.take();
    let samples = SAMPLES.take();
    out.s("@meta impl rust").end();
    out.meta("cpu_mhz", cpu_mhz().await);
    out.meta("main_core", 0);
    out.meta("hardware_threads", 1);
    compute(out);
    queue_tput(out, &sp).await;
    pingpong(out, &sp, &mut samples[..]).await;
    spawn_wait(out, &sp, &mut samples[..]).await;
    scaling(out, &sp).await;
    timers(out, &sp).await;
    out.s("@done").end();
    loop {
        embassy_time::Timer::after_secs(3600).await;
    }
}
