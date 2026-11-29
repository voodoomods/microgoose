// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//! The Rust benchmarks on the ESP32-S3 and the ESP32 (WROOM-32): the
//! board's part. The suite itself is bench_common::suite, the same on every
//! board.
//!
//! esp-hal at 240 MHz, as MicroGoose and the C reference run, with
//! esp-rtos running an Embassy executor on each core. The suite runs on
//! core 0's; the scaling benchmark puts its workers on both, alternately.
//! The console is UART0 at 115200 baud, and the benchmark timer is TIMG1's
//! timer 0, its interrupt stamping each tick.
#![no_std]
#![no_main]

use core::cell::RefCell;

use bench_common::Out;
use bench_common::suite::{self, Board, TICKS, now_us};
use critical_section::Mutex;
use embassy_executor::{SendSpawner, Spawner};
use embassy_sync::blocking_mutex::raw::CriticalSectionRawMutex;
use embassy_sync::signal::Signal;
use esp_backtrace as _;
use esp_hal::Blocking;
use esp_hal::clock::CpuClock;
use esp_hal::handler;
use esp_hal::system::{Cpu, Stack};
use esp_hal::time::Duration;
use esp_hal::timer::PeriodicTimer;
use esp_hal::timer::timg::TimerGroup;
use esp_rtos::embassy::Executor;
use static_cell::{ConstStaticCell, StaticCell};

esp_bootloader_esp_idf::esp_app_desc!();

fn console_write(b: &[u8]) {
    esp_println::Printer::write_bytes(b);
}

// ---- the benchmark timer ----

static TIMER: Mutex<RefCell<Option<PeriodicTimer<'static, Blocking>>>> = Mutex::new(RefCell::new(None));

#[handler]
fn on_tick() {
    let now = now_us();
    critical_section::with(|cs| {
        if let Some(t) = TIMER.borrow_ref_mut(cs).as_mut() {
            t.clear_interrupt();
        }
    });
    let _ = TICKS.try_send(now);
}

fn timer_start(period_us: u32) {
    critical_section::with(|cs| {
        if let Some(t) = TIMER.borrow_ref_mut(cs).as_mut() {
            t.listen();
            t.start(Duration::from_micros(period_us as u64)).unwrap();
        }
    });
}

fn timer_stop() {
    critical_section::with(|cs| {
        if let Some(t) = TIMER.borrow_ref_mut(cs).as_mut() {
            let _ = t.cancel();
            t.unlisten();
        }
    });
}

// ---- the second core ----

static CORE1_STACK: StaticCell<Stack<16384>> = StaticCell::new();
static CORE1: Signal<CriticalSectionRawMutex, SendSpawner> = Signal::new();

static OUT: ConstStaticCell<Out> = ConstStaticCell::new(Out::new(console_write));
static EXECUTORS: StaticCell<[SendSpawner; 2]> = StaticCell::new();

#[esp_rtos::main]
async fn main(sp: Spawner) {
    let p = esp_hal::init(esp_hal::Config::default().with_cpu_clock(CpuClock::max()));
    let timg0 = TimerGroup::new(p.TIMG0);
    esp_rtos::start(timg0.timer0, p.FROM_CPU_INTR0);

    let timg1 = TimerGroup::new(p.TIMG1);
    let mut timer = PeriodicTimer::new(timg1.timer0);
    timer.set_interrupt_handler(on_tick);
    critical_section::with(|cs| TIMER.borrow_ref_mut(cs).replace(timer));

    esp_rtos::start_second_core(p.CPU_CTRL, p.FROM_CPU_INTR1, CORE1_STACK.init(Stack::new()), || {
        static EXECUTOR: StaticCell<Executor> = StaticCell::new();
        EXECUTOR.init(Executor::new()).run(|spawner| CORE1.signal(spawner.make_send()));
    });
    let core1 = CORE1.wait().await;

    let board = Board {
        cpu_mhz: CpuClock::max() as i64,
        hardware_threads: 2,
        core_id: || Cpu::current() as i64,
        timer_start,
        timer_stop,
        executors: EXECUTORS.init([sp.make_send(), core1]),
    };
    suite::run(OUT.take(), &board, sp).await;
    loop {
        embassy_time::Timer::after_secs(3600).await;
    }
}
