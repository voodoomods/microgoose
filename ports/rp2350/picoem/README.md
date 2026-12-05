# mg-picoem: the Pico 2 W's `--emulate`

`mg-picoem` runs a Pico 2 W flash image in [picoem](https://github.com/0x4d44/picoem)'s
RP2350 model (`rp2350-emu`, MIT OR Apache-2.0) and copies what the firmware
sends on UART0 to a file or stdout. `microgoose run --target pico2w --emulate`
and `tests/conformance.py --target pico2w --emulate` run it through `MG_PICOEM`.

```bash
python ports/rp2350/picoem/build.py ~/picoem          # prints the executable's path
export MG_PICOEM=~/picoem/runner/target/release/mg-picoem
```

`build.py` fetches picoem at a pinned commit (no releases exist), applies
`picoem.patch`, and builds this crate with `cargo build --release --locked`.
It needs git and Rust 1.85 or later (picoem is edition 2024). Options after
the folder go to cargo, e.g. `--target x86_64-unknown-linux-musl` for a
static Linux binary.

The firmware is the `pico2w_uart` build (`ports/rp2350/platformio.ini`): the
console on UART0 instead of USB, which picoem doesn't model as a device, and
libgcc's doubles instead of the SDK's on the double coprocessor (DCP), whose
instructions picoem models with encodings of its own, not the chip's.

## How it boots

picoem's bootrom run doesn't reach flash at the pinned commit (its own
`test_flash_boot_blinky` is `#[ignore]`d: the RCP canary seeds differ from
silicon), so core 0 starts at the image's vector table, with VTOR there and
the RCP (coprocessor 7) enabled, as the bootrom leaves them. Core 1 stays in
the real bootrom, waiting for a multicore launch; the port uses one core.

`--debug` steps one instruction at a time and, at the first fault, prints the
fault registers, the stacked frame and core 0's recent jumps; at its time
limit, the interrupt state (SysTick, ICSR, BASEPRI, FAULTMASK).

## What picoem.patch changes

Each was a place where the SDK's or FreeRTOS's code went wrong in picoem.

| Change | Why |
|---|---|
| `Emulator::drain_uart0_tx_log` | rp2350-emu drops UART TX bytes once sent, with no way to read them (rp2040-emu has this call) |
| BOOTRAM boot locks (`BOOTLOCK_STAT`, `BOOTLOCK0-7`): a read claims, a write releases | unmodelled; the SDK's `runtime_init_bootrom_locking_enable` spun forever |
| CPS: bit 1 is I (PRIMASK), bit 0 is F (FAULTMASK) | they were swapped: every `cpsid i` set FAULTMASK, so no SysTick or PendSV was ever taken after the SDK's first mutex; FreeRTOS's `vTaskDelay` and thread waits returned at once (picoem's own CPS tests had the same swap) |
| LDA/LDAB/LDAH, STL*, LDAEX*, STLEX* | not decoded: they fell through to LDRD, so the SDK's `hw_claim_lock` (`ldaexb`) loaded the PC |
| NVIC priorities: 4 bits (mask 0xF0), not 3 | the RP2350's M33s have 4 (`__NVIC_PRIO_BITS 4` in the SDK); with 3, FreeRTOS's `configMAX_SYSCALL_INTERRUPT_PRIORITY` of 16 masked to 0 and its port asserted |
| 64-bit FP transfers: VLDR/VSTR.64, VLDM/VSTM/VPUSH/VPOP of D registers, VMOV of two core registers to or from two S or one D register | every coprocessor 11 encoding was UNDEFINED, and the two-register VMOV wasn't decoded; FPv5-SP has them (D*n* is S2*n*:S2*n*+1), and GCC's hard-float ABI passes doubles in D0 |

## What it doesn't do

- **The MPU:** picoem keeps the MPU's registers but doesn't check accesses
  against them (its `tech_debt.md` B3), so a data stack overflow isn't
  stopped at the stack's end there: `examples/overflow.goose` runs on until
  it leaves RAM (a bus fault at 0x20082000). The port's first 8 data stacks
  have the MPU region and no canary.
- **USB, WiFi, the DCP, GPIO input:** not modelled, or not as the chip.
- **Timing:** picoem counts cycles, but `mg-picoem` doesn't pace them to the
  wall clock; it runs as fast as it can. Nor do the chip's clocks agree
  there as on the chip: the starter program's `delay_ms(500)` (FreeRTOS's
  tick, from SysTick) reads as about 6,200 ms on `millis()` (the TIMER).
