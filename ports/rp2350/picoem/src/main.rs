// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//! mg-picoem: boot a Pico 2 W flash image in picoem's RP2350 (both Cortex-M33
//! cores, the real bootrom) and copy what the firmware sends on UART0 out.
//!
//!     mg-picoem FIRMWARE.bin [--console FILE] [--seconds N] [--until TEXT]... [--debug]
//!
//! FIRMWARE.bin is the flash image (at 0x10000000), as the pico2w_uart build
//! leaves it in .pio/build/pico2w_uart/firmware.bin. UART0's bytes go to FILE,
//! or stdout. It stops when the output holds one of the --until texts and the
//! line it starts has ended (exit 0), after N seconds of the host's time
//! (exit 1), or when the bootrom is asked to reboot (exit 3). A summary of the
//! run goes to stderr.

use std::fs::File;
use std::io::Write;
use std::process::ExitCode;
use std::time::{Duration, Instant};

use rp2350_emu::{Config, EmulatorBuilder};

/// Raspberry Pi's RP2350 bootrom (BSD-3-Clause), as picoem keeps it, built
/// in so the executable runs on its own (in a container, say).
const BOOTROM: &[u8] = include_bytes!("../../picoem/roms/rp2350/bootrom-combined.bin");

/// Cycles per slice: the UART's log is drained and the clock checked
/// between slices. ~7 ms of the chip's time at 150 MHz.
const SLICE: u64 = 1_000_000;
/// After an --until text, at most this many more cycles for its line to end.
const LINE_END_CYCLES: u64 = 150_000_000;

struct Args {
    firmware: String,
    console: Option<String>,
    seconds: f64,
    until: Vec<String>,
    debug: bool,
}

fn usage() -> ExitCode {
    eprintln!("usage: mg-picoem FIRMWARE.bin [--console FILE] [--seconds N] [--until TEXT]... [--debug]");
    ExitCode::from(2)
}

fn parse() -> Option<Args> {
    let mut a = Args { firmware: String::new(), console: None, seconds: 60.0, until: vec![], debug: false };
    let mut it = std::env::args().skip(1);
    while let Some(arg) = it.next() {
        match arg.as_str() {
            "--console" => a.console = Some(it.next()?),
            "--seconds" => a.seconds = it.next()?.parse().ok()?,
            "--until" => a.until.push(it.next()?),
            "--debug" => a.debug = true,
            s if s.starts_with("--") => return None,
            _ if a.firmware.is_empty() => a.firmware = arg,
            _ => return None,
        }
    }
    (!a.firmware.is_empty()).then_some(a)
}

/// Where the first --until text starts in `out`, searching from `from`.
fn find_mark(out: &[u8], from: usize, until: &[String]) -> Option<usize> {
    until
        .iter()
        .filter_map(|m| {
            let m = m.as_bytes();
            out.get(from..)?.windows(m.len()).position(|w| w == m).map(|i| from + i)
        })
        .min()
}

fn main() -> ExitCode {
    let Some(args) = parse() else { return usage() };
    let flash = match std::fs::read(&args.firmware) {
        Ok(b) => b,
        Err(e) => {
            eprintln!("mg-picoem: can't read {}: {e}", args.firmware);
            return ExitCode::from(2);
        }
    };
    let mut sink: Box<dyn Write> = match &args.console {
        Some(path) => match File::create(path) {
            Ok(f) => Box::new(f),
            Err(e) => {
                eprintln!("mg-picoem: can't write {path}: {e}");
                return ExitCode::from(2);
            }
        },
        None => Box::new(std::io::stdout()),
    };

    let mut emu = EmulatorBuilder::new(Config::default()).build().expect("a serial emulator");
    emu.load_bootrom(BOOTROM);
    emu.load_flash(&flash);
    emu.reset();
    // Past the bootrom on core 0. picoem's bootrom run doesn't reach flash at
    // this commit (its own test_flash_boot_blinky is #[ignore]d: the RCP
    // canary seeds differ from silicon), so core 0 starts at the image's
    // vector table, as picoem's harnesses do. Core 1 stays in the bootrom,
    // which waits there for the SDK's multicore launch.
    if flash.len() < 8 {
        eprintln!("mg-picoem: {} is too short for a vector table", args.firmware);
        return ExitCode::from(2);
    }
    let word = |i: usize| u32::from_le_bytes(flash[i..i + 4].try_into().unwrap());
    let core0 = emu.core_mut(0);
    core0.ppb.vtor = 0x1000_0000;
    // What the bootrom hands an image: the RCP (coprocessor 7) on. Its ROM
    // functions, the SDK's rom_func_lookup among them, start with RCP ops.
    core0.ppb.cpacr |= 0x3 << 14;
    core0.regs.msp = word(0);
    core0.regs.set_sp(word(0));
    core0.regs.set_pc(word(4) & !1);

    if args.debug {
        return debug(&mut emu, &args);
    }
    let t0 = Instant::now();
    let limit = Duration::from_secs_f64(args.seconds);
    let max_mark = args.until.iter().map(|m| m.len()).max().unwrap_or(0);
    let mut out: Vec<u8> = Vec::new();
    let mut mark_at: Option<(usize, u64)> = None; // (offset in out, cycle seen)
    let code = loop {
        if let Err(e) = emu.run(SLICE) {
            eprintln!("mg-picoem: emulator error: {e:?}");
            break 2;
        }
        let bytes = emu.drain_uart0_tx_log();
        if !bytes.is_empty() {
            let from = out.len().saturating_sub(max_mark);
            out.extend_from_slice(&bytes);
            let _ = sink.write_all(&bytes);
            let _ = sink.flush();
            if mark_at.is_none() {
                mark_at = find_mark(&out, from, &args.until).map(|i| (i, emu.cycles()));
            }
        }
        if let Some((at, cycle)) = mark_at {
            if out[at..].contains(&b'\n') || emu.cycles() - cycle > LINE_END_CYCLES {
                break 0;
            }
        }
        if emu.shutdown_requested {
            eprintln!("mg-picoem: the firmware asked the bootrom to reboot");
            break 3;
        }
        if t0.elapsed() > limit {
            eprintln!("mg-picoem: no end mark after {:.0} s", args.seconds);
            break 1;
        }
    };
    let secs = t0.elapsed().as_secs_f64();
    eprintln!(
        "mg-picoem: {} cycles ({:.2} s of the chip's time at 150 MHz) in {:.1} s, {:.1} MHz; \
         core 0 pc {:#010x}, core 1 pc {:#010x}",
        emu.cycles(),
        emu.cycles() as f64 / 150e6,
        secs,
        emu.cycles() as f64 / secs / 1e6,
        emu.core(0).regs.pc(),
        emu.core(1).regs.pc(),
    );
    ExitCode::from(code)
}

/// --debug: one instruction at a time on both cores, the UART to stderr,
/// until a core enters a fault handler (IPSR 2-7) or --seconds pass; then
/// the last PCs where core 0 jumped, and the fault's registers.
fn debug(emu: &mut rp2350_emu::Emulator, args: &Args) -> ExitCode {
    emu.step_quantum = 1;
    let t0 = Instant::now();
    let mut trail: std::collections::VecDeque<u32> = Default::default();
    let mut last = [0u32; 2];
    let mut entered = [0u64; 64]; // core 0: how often each exception began
    let mut ipsr0 = 0u32;
    loop {
        if let Err(e) = emu.step() {
            eprintln!("mg-picoem: emulator error: {e:?}");
            return ExitCode::from(2);
        }
        let out = emu.drain_uart0_tx_log();
        if !out.is_empty() {
            eprint!("{}", String::from_utf8_lossy(&out));
        }
        for c in 0..2 {
            let pc = emu.core(c).regs.pc();
            if c == 0 && pc.wrapping_sub(last[0]) > 4 {
                if trail.len() == 48 {
                    trail.pop_front();
                }
                trail.push_back(pc);
            }
            last[c] = pc;
            let ipsr = emu.core(c).regs.ipsr();
            if c == 0 && ipsr != ipsr0 {
                if ipsr != 0 && (ipsr as usize) < entered.len() {
                    entered[ipsr as usize] += 1;
                }
                ipsr0 = ipsr;
            }
            if (2..=7).contains(&ipsr) {
                let core = emu.core(c);
                let r = &core.regs;
                eprintln!("\nmg-picoem: core {c} took exception {ipsr} at cycle {}", emu.cycles());
                eprintln!("  CFSR {:#010x} HFSR {:#010x} MMFAR {:#010x} BFAR {:#010x}",
                          core.ppb.cfsr, core.ppb.hfsr, core.ppb.mmfar, core.ppb.bfar);
                eprintln!("  msp {:#010x} psp {:#010x} lr {:#010x}", r.msp, r.psp, r.r[14]);
                // the stack the exception was taken from (EXC_RETURN bit 2)
                let sp = if r.r[14] & 4 != 0 { r.psp } else { r.msp };
                let frame: Vec<String> = (0..8).map(|i| format!("{:#010x}", emu.peek(sp + 4 * i))).collect();
                eprintln!("  frame (r0 r1 r2 r3 r12 lr pc xpsr): {}", frame.join(" "));
                let t: Vec<String> = trail.iter().map(|p| format!("{p:#x}")).collect();
                eprintln!("  core 0 jumps, oldest first: {}", t.join(" "));
                eprintln!("  core 1 pc {:#010x}", emu.core(1).regs.pc());
                return ExitCode::from(4);
            }
        }
        if t0.elapsed().as_secs_f64() > args.seconds {
            eprintln!("\nmg-picoem: no fault in {:.0} s; core 0 pc {:#010x}", args.seconds, last[0]);
            let t: Vec<String> = trail.iter().map(|p| format!("{p:#x}")).collect();
            eprintln!("  core 0 jumps, oldest first: {}", t.join(" "));
            let e: Vec<String> = entered.iter().enumerate().filter(|(_, n)| **n > 0)
                .map(|(i, n)| format!("{i}:{n}")).collect();
            eprintln!("  core 0 exceptions entered (number:times): {}", e.join(" "));
            let c0 = emu.core(0);
            eprintln!(
                "  core 0 SYST_CSR {:#x} RVR {:#x} CVR {:#x} ICSR {:#010x} SHPR {:02x?} BASEPRI {:#x} PRIMASK {}",
                c0.ppb.syst_csr, c0.ppb.syst_rvr, c0.ppb.syst_cvr, c0.ppb.icsr, &c0.ppb.shpr[8..12],
                c0.regs.basepri, c0.regs.primask
            );
            eprintln!("  core 0 FAULTMASK {} IPSR {} xPSR {:#010x} CONTROL {:#x} SHCSR {:#x} lr {:#010x}", c0.regs.faultmask,
                      c0.regs.ipsr(), c0.regs.xpsr, c0.regs.control, c0.ppb.shcsr, c0.regs.r[14]);
            return ExitCode::from(1);
        }
    }
}
