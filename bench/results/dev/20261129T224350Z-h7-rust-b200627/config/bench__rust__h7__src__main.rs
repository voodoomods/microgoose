// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//! The Rust benchmarks on the STM32H743, on Embassy: the board's part. The
//! suite itself is bench_common::suite, the same on every board.
//!
//! The chip is set up as MicroGoose's port and the C reference set it up:
//! 400 MHz from the internal oscillator, both caches on, the RTT console at
//! the start of DTCM, the stack at the top of DTCM, and the benchmark timer
//! on TIM5 at 1 MHz with its interrupt at priority 3. One core, so one
//! executor, which every worker runs on.
#![no_std]
#![no_main]

use core::ptr::write_volatile;
use core::sync::atomic::{Ordering, compiler_fence};

use bench_common::Out;
use bench_common::suite::{self, Board, TICKS, now_us};
use embassy_executor::{SendSpawner, Spawner};
use embassy_stm32::interrupt::{InterruptExt, Priority};
use embassy_stm32::pac;
use embassy_stm32::pac::interrupt;
use static_cell::{ConstStaticCell, StaticCell};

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

// ---- the benchmark timer: TIM5 at 1 MHz ----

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
}

/// SYSCLK from the cycle counter over 100 ms of the time driver's clock.
async fn cpu_mhz() -> i64 {
    let c0 = cortex_m::peripheral::DWT::cycle_count();
    embassy_time::Timer::after_millis(100).await;
    let c1 = cortex_m::peripheral::DWT::cycle_count();
    ((c1.wrapping_sub(c0) as i64) + 50_000) / 100_000
}

static OUT: ConstStaticCell<Out> = ConstStaticCell::new(Out::new(rtt_write));
static EXECUTORS: StaticCell<[SendSpawner; 1]> = StaticCell::new();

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

    let board = Board {
        cpu_mhz: cpu_mhz().await,
        hardware_threads: 1,
        core_id: || 0,
        timer_start,
        timer_stop,
        executors: EXECUTORS.init([sp.make_send()]),
    };
    suite::run(OUT.take(), &board, sp).await;
    loop {
        embassy_time::Timer::after_secs(3600).await;
    }
}
