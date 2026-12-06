// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// MicroGoose: the board's hardware for Goose programs. `import mcu;`
// The names are the same on every board. Each extern binds straight to a C
// function in the board's HAL: components/microgoose/mg_hal.c on the ESP32s,
// ports/stm32h7/src/mg_h7.c on the STM32H7.

// --- time ---------------------------------------------------------------
extern fn delay_ms(ms: i32) = "mg_delay_ms";     // sleeps the task (other tasks run)
extern fn millis() -> i64 = "mg_millis";          // since boot
extern fn micros() -> i64 = "mg_micros";
extern fn yield_now() = "mg_yield";

// --- GPIO ---------------------------------------------------------------
let PULL_NONE = 0;
let PULL_UP = 1;
let PULL_DOWN = 2;
extern fn pin_output(pin: i32) = "mg_pin_output";
extern fn pin_input(pin: i32, pull: i32) = "mg_pin_input";
extern fn pin_write(pin: i32, level: i32) = "mg_pin_write";
extern fn pin_read(pin: i32) -> i32 = "mg_pin_read";

// --- LED strips: WS2812, NeoPixel, SK6812 and the like --------------------
// One data pin, 24 bits per LED, up to 4 strips at once. The ESP32s take any
// output pin (an RMT channel each), the Pico 2 W any pin (a PIO state
// machine each), the H7 a PWM pin on TIM1-TIM4, whose timer the strip then
// has to itself.
// A strip of `count` LEDs on `pin`, all off until the first leds_show.
// Returns the strip, or -1. A strip already on the pin closes first.
extern fn leds_open(pin: i32, count: i32) -> i32 = "mg_leds_open";
// LED i's colour, 0..255 each, sent at the next leds_show.
extern fn leds_set(strip: i32, i: i32, r: i32, g: i32, b: i32) -> bool = "mg_leds_set";
// Sends every LED's colour, green, red, blue, as WS2812s take them, and
// returns when the last bit is out. The next leds_show or leds_write first
// waits out the reset time, the low that makes the strip show what it took.
extern fn leds_show(strip: i32) -> bool = "mg_leds_show";
// Sends `data` as it is, most significant bit first: for a strip that takes
// another colour order, or a white byte (SK6812 RGBW: g, r, b, w per LED).
extern fn leds_write(strip: i32, data: const u8[:]) -> bool = "mg_leds_write";
// The bit timing in ns (a 0 bit's high time, a 1 bit's, the whole bit) and
// the reset time in us. 350, 700, 1250 and 300 to start with: the WS2812B,
// the WS2813 and the SK6812 all take that. A WS2811 at 400 kHz: 500, 1200,
// 2500, 300. False unless t0h, t1h - t0h and bit - t1h are 100 ns or more,
// the bit 1 ms at most, the reset 1 s at most, and the board comes within
// 10% of each time.
extern fn leds_timing(strip: i32, t0h_ns: i32, t1h_ns: i32, bit_ns: i32, reset_us: i32) -> bool = "mg_leds_timing";
extern fn leds_close(strip: i32) = "mg_leds_close";     // the pin is an output again, low

// One WS2812, such as the ESP32-S3 DevKitC-1's (GPIO48 on v1.0, GPIO38 on
// v1.1): a strip of one LED, opened again by each rgb_init.
extern fn rgb_init(pin: i32) = "mg_rgb_init";
extern fn rgb(r: i32, g: i32, b: i32) = "mg_rgb";

// --- ADC ------------------------------------------------------------------
// Reads fail with -1 on a pin without an ADC (and, on the classic ESP32, on
// an ADC2 pin while WiFi runs).
extern fn adc_read_mv(pin: i32) -> i32 = "mg_adc_read_mv";      // calibrated millivolts
extern fn adc_read_raw(pin: i32) -> i32 = "mg_adc_read_raw";    // 0 .. 2^adc_bits() - 1
extern fn adc_to_mv(pin: i32, raw: i32) -> i32 = "mg_adc_to_mv";
extern fn adc_bits() -> i32 = "mg_adc_bits";                    // 12 on the ESP32s, 16 on the H7
// The narrowest input range that reaches max_mv; returns its top in mV.
// The ESP32s have 950, 1250, 1750 and full scale; the H7 always reads to VDDA.
extern fn adc_range(pin: i32, max_mv: i32) -> i32 = "mg_adc_range";
// Fills `out` with raw readings rate_hz apart and returns the rate it kept,
// in Hz (lower than asked if the ADC can't keep up), or -1.
extern fn adc_capture(pin: i32, rate_hz: i32, out: u16[:]) -> i32 = "mg_adc_capture";

// The mean of n readings, in millivolts: steadier than one.
fn adc_average_mv(pin: i32, n: i32) -> i32 {
    var sum: i64 = 0;
    for i: i32 in n {
        let raw = adc_read_raw(pin);
        if raw < 0 { return -1; }
        sum += raw;
    }
    if n <= 0 { return -1; }
    let mean = (sum + n / 2) / n;
    return adc_to_mv(pin, mean as i32);
}

// --- DAC ------------------------------------------------------------------
// The classic ESP32: GPIO25 and GPIO26, 8 bits. The STM32H7: PA4 and PA5
// (pins 4 and 5), 12 bits. The ESP32-S3 has none: dac_bits() is 0 and
// writes return false.
extern fn dac_bits() -> i32 = "mg_dac_bits";
extern fn dac_write(pin: i32, value: i32) -> bool = "mg_dac_write";   // 0 .. 2^dac_bits() - 1
extern fn dac_write_mv(pin: i32, mv: i32) -> bool = "mg_dac_write_mv";
extern fn dac_off(pin: i32) = "mg_dac_off";

// --- PWM ------------------------------------------------------------------
// Starts a square wave on `pin` at freq_hz, low until pwm_duty or
// pwm_pulse_us sets it. Returns the frequency the hardware hit, or -1 (no
// PWM on that pin, or no timer free for that frequency). Starting a running
// pin again changes its frequency. pin_read() still reads the pin's level.
extern fn pwm_start(pin: i32, freq_hz: i32) -> i32 = "mg_pwm_start";
// The share of each period the pin is high: 0.0 (low) to 1.0 (high).
extern fn pwm_duty(pin: i32, duty: f32) -> bool = "mg_pwm_duty";
// The high time of each period in microseconds: servos take 1000 to 2000
// at 50 Hz.
extern fn pwm_pulse_us(pin: i32, us: i32) -> bool = "mg_pwm_pulse_us";
// Ends the wave; the pin stays an output, low.
extern fn pwm_stop(pin: i32) = "mg_pwm_stop";

// --- UART -----------------------------------------------------------------
// A serial port on pins tx and rx at `baud`, 8N1. Returns the port for the
// calls below, or -1. Either pin can be -1 for one direction only. tx == rx
// is a one-wire link (open-drain, pull-up on) that hears what it sends.
// Received bytes wait in a buffer until read.
extern fn uart_open(tx: i32, rx: i32, baud: i32) -> i32 = "mg_uart_open";
extern fn uart_write(port: i32, data: const u8[:]) -> i32 = "mg_uart_write";   // bytes sent, or -1
// Fills `out`, waiting at most timeout_ms (0: only what has arrived, -1: no
// limit). Returns how many bytes it read, or -1.
extern fn uart_read(port: i32, out: u8[:], timeout_ms: i32) -> i32 = "mg_uart_read";
extern fn uart_available(port: i32) -> i32 = "mg_uart_available";   // bytes waiting
extern fn uart_close(port: i32) = "mg_uart_close";

// The frame: `bits` data bits (5 to 8; 7 or 8 on the H7), a parity bit or
// none, and 1 or 2 stop bits. A port opens at 8N1. False if the board
// can't make that frame.
let PARITY_NONE = 0;
let PARITY_EVEN = 1;
let PARITY_ODD = 2;
extern fn uart_format(port: i32, bits: i32, parity: i32, stop_bits: i32) -> bool = "mg_uart_format";
// Inverts the TX line, the RX line, or both, so they idle low, as SBUS
// receivers send. Not a one-wire port on the H7: it lets go of the line
// between bytes.
extern fn uart_invert(port: i32, tx: bool, rx: bool) -> bool = "mg_uart_invert";
// Sends a break: once what was written has gone out, holds TX at the level
// of a 0 bit for at least `us` microseconds, then idle for a bit time (12
// us at least) before it returns. DMX512 starts each packet with one.
extern fn uart_break(port: i32, us: i32) -> bool = "mg_uart_break";
// RS-485 through a transceiver: drives `pin` high while the port sends, and
// through a break, and low otherwise; wire it to the transceiver's DE and
// /RE, tied together. -1 stops, leaving the pin an output, low.
extern fn uart_rs485(port: i32, pin: i32) -> bool = "mg_uart_rs485";

// Reads one line into `line` (cleared first), without its "\n" or "\r\n".
// False when timeout_ms passes before the line ends: `line` holds what came.
fn uart_read_line(port: i32, line: u8[>..]&, timeout_ms: i32) -> bool {
    line.clear();
    var b: u8[1] = [0];
    let t0 = millis();
    while true {
        var wait: i32 = -1;
        if timeout_ms >= 0 {
            let left = timeout_ms - (millis() - t0);
            if left < 0 { return false; }
            wait = left as i32;
        }
        if uart_read(port, b, wait) != 1 { return false; }
        if b[0] == 10 {
            if line.len > 0 && line[line.len - 1] == 13 { line.pop(); }
            return true;
        }
        line.push(b[0]);
    }
    return false;
}

// --- I2C ------------------------------------------------------------------
// A bus master on pins sda and scl at hz (100000 and 400000 are the usual).
// Returns the bus for the calls below, or -1. The internal pull-ups are on;
// a real bus wants resistors (2.2 to 10 kOhm to 3.3 V) too. Addresses are
// 7-bit (0x00 to 0x7F). Each call is false when nothing answers.
extern fn i2c_open(sda: i32, scl: i32, hz: i32) -> i32 = "mg_i2c_open";
extern fn i2c_write(bus: i32, addr: i32, data: const u8[:]) -> bool = "mg_i2c_write";
extern fn i2c_read(bus: i32, addr: i32, out: u8[:]) -> bool = "mg_i2c_read";
// Writes `data`, then reads `out` after a repeated start: how most devices'
// registers are read.
extern fn i2c_write_read(bus: i32, addr: i32, data: const u8[:], out: u8[:]) -> bool = "mg_i2c_write_read";
extern fn i2c_probe(bus: i32, addr: i32) -> bool = "mg_i2c_probe";   // does addr answer?
extern fn i2c_close(bus: i32) = "mg_i2c_close";

// --- SPI ------------------------------------------------------------------
// A bus master on pins sck, mosi and miso at hz or the nearest rate below,
// in SPI mode 0 to 3, MSB first. Returns the bus for the calls below, or -1.
// mosi or miso can be -1 for one direction only. On the ESP32s,
// miso == mosi reads back what the bus sends (the H7 returns -1).
extern fn spi_open(sck: i32, mosi: i32, miso: i32, hz: i32, mode: i32) -> i32 = "mg_spi_open";
// Each call holds pin `cs` low throughout (-1: no chip select). Past the
// end of the data sent, the bus sends 0xFF.
// Sends tx while reading rx: as many bytes as the longer of the two.
extern fn spi_transfer(bus: i32, cs: i32, tx: const u8[:], rx: u8[:]) -> bool = "mg_spi_transfer";
extern fn spi_write(bus: i32, cs: i32, data: const u8[:]) -> bool = "mg_spi_write";
// Sends `data`, then reads `out`.
extern fn spi_write_read(bus: i32, cs: i32, data: const u8[:], out: u8[:]) -> bool = "mg_spi_write_read";
extern fn spi_close(bus: i32) = "mg_spi_close";

// --- I2S: digital audio ----------------------------------------------------
// Standard (Philips) I2S with the board making the clocks, for amplifiers and
// DACs (MAX98357A, PCM5102, UDA1334) and microphones (INMP441, SPH0645). The
// bit clock is on `bclk`, the word select (LRCLK, low for the left channel)
// on `ws`; samples go out on `dout` and come in on `din`, and either can be
// -1 for one direction. A frame is a left and a right slot of `bits` bits,
// 16 or 32, and rate_hz frames go by each second. With `channels` 2 the
// samples are left, right, left, ...; with 1, each sample goes out in both
// slots, and only the left slot comes in. A 24-bit device takes 32 bits,
// its sample in the top 24. din is pulled down. dout == din hears what it
// sends (the ESP32s and the Pico 2 W). The ESP32s and the Pico 2 W take any
// pins, two ports at once; the H7 the pins of SPI1-SPI3. A port on the same
// bclk closes first. Returns the port, or -1.
extern fn i2s_open(bclk: i32, ws: i32, dout: i32, din: i32, rate_hz: i32, bits: i32, channels: i32) -> i32 = "mg_i2s_open";
// The frame rate the clocks make, in Hz, as near rate_hz as the board gets;
// -1 if `port` isn't open.
extern fn i2s_rate(port: i32) -> i32 = "mg_i2s_rate";
// Queues samples to send, waiting at most timeout_ms (-1: no limit) for
// room, and returns how many it took: whole frames, so a multiple of
// `channels`. -1: the port doesn't send samples of that width. At least
// 50 ms of audio fit in the queue; when it runs dry the port sends zeros.
extern fn i2s_write(port: i32, samples: const i16[:], timeout_ms: i32) -> i32 = "mg_i2s_write";
extern fn i2s_write32(port: i32, samples: const i32[:], timeout_ms: i32) -> i32 = "mg_i2s_write32";   // bits 32
// Fills `out` with the samples that came in, waiting at most timeout_ms
// (0: only what has come, -1: until `out` is full), and returns how many:
// whole frames. -1: the port doesn't take in samples of that width. The
// port keeps at least the last 50 ms and drops what is older.
extern fn i2s_read(port: i32, out: i16[:], timeout_ms: i32) -> i32 = "mg_i2s_read";
extern fn i2s_read32(port: i32, out: i32[:], timeout_ms: i32) -> i32 = "mg_i2s_read32";     // bits 32
// Sends what is queued and a frame of zeros after it, then stops the
// clocks; the pins are inputs again.
extern fn i2s_close(port: i32) = "mg_i2s_close";

// --- CAN: classic frames, up to 8 bytes ------------------------------------
// The ESP32s have one controller (bus 0) on any pins, through a transceiver
// on a real bus. The H7 has FDCAN1 and FDCAN2, on their own pins.
let CAN_NORMAL = 0;
let CAN_LOOPBACK = 1;    // hears its own frames, no ACK needed (ESP32s: tx == rx needs no transceiver)
let CAN_LISTEN = 2;      // only listens: never sends, never acknowledges
let CAN_EXT = 1;         // a 29-bit id (else 11 bits)
let CAN_RTR = 2;         // a remote frame: a request, no data
// Returns the bus for the calls below, or -1.
extern fn can_open(tx: i32, rx: i32, bitrate: i32, mode: i32) -> i32 = "mg_can_open";
// Queues a frame; waits at most timeout_ms (-1: no limit) for room. CAN
// resends a frame until a node acknowledges it.
extern fn can_send(bus: i32, id: i32, data: const u8[:], flags: i32, timeout_ms: i32) -> bool = "mg_can_send";
// The next frame's data into `out`; returns its length (0 to 8), or -1 if
// none came in timeout_ms. can_last_id and can_last_flags describe it.
extern fn can_receive(bus: i32, out: u8[:], timeout_ms: i32) -> i32 = "mg_can_receive";
extern fn can_last_id(bus: i32) -> i32 = "mg_can_last_id";
extern fn can_last_flags(bus: i32) -> i32 = "mg_can_last_flags";
extern fn can_available(bus: i32) -> i32 = "mg_can_available";   // frames waiting (64 at most)
extern fn can_dropped(bus: i32) -> i64 = "mg_can_dropped";        // lost while 64 waited
// Keeps only frames of one kind (CAN_EXT in flags, or not) whose id matches
// `id` on the bits set in `mask`. (0, 0, 0) takes every frame again.
extern fn can_filter(bus: i32, id: i32, mask: i32, flags: i32) -> bool = "mg_can_filter";
// 0 error active, 1 warning, 2 error passive, 3 bus off
extern fn can_state(bus: i32) -> i32 = "mg_can_state";
extern fn can_tx_errors(bus: i32) -> i32 = "mg_can_tx_errors";
extern fn can_rx_errors(bus: i32) -> i32 = "mg_can_rx_errors";
extern fn can_recover(bus: i32) -> bool = "mg_can_recover";       // back on the bus after bus off
extern fn can_close(bus: i32) = "mg_can_close";

// can_receive, with the frame's length, id and flags.
fn can_read(bus: i32, out: u8[:], timeout_ms: i32) -> i32, i32, i32 {
    let n = can_receive(bus, out, timeout_ms);
    return n, can_last_id(bus), can_last_flags(bus);
}

// --- interrupts: pin edges and timers, as events ---------------------------
// Interrupts are handled in C: each pin edge or timer tick is queued as an
// event with its time, and event_wait() hands the program the next one.
let RISING = 1;
let FALLING = 2;
let CHANGE = 3;          // both edges
let COUNT_ONLY = 4;      // with an edge: count it (pin_count), but don't queue it
// Watches `pin` for `edges` (RISING, FALLING or CHANGE, maybe | COUNT_ONLY),
// ignoring edges less than debounce_us after the last one it took. Set the
// pin up first (pin_input, or an output or PWM pin, which watches itself).
// edges 0 stops; each call drops the pin's queued events. False if the pin
// can't interrupt (on the H7: when PA3 is watched, PB3 can't be, and so on).
// A pin edging faster than the chip keeps up with (100 kHz on the ESP32s,
// 1 MHz on the H7) stops its own watch and queues an event of level -1.
extern fn pin_watch(pin: i32, edges: i32, debounce_us: i32) -> bool = "mg_pin_watch";
extern fn pin_count(pin: i32) -> i64 = "mg_pin_count";      // edges taken since pin_watch; kept after a stop
// A timer that queues an event every period_us (at least 100); returns its
// id, 1000 and up so it never equals a pin, or -1 when all 4 are running.
extern fn timer_every(period_us: i32) -> i32 = "mg_timer_every";
extern fn timer_stop(id: i32) = "mg_timer_stop";      // drops its queued ticks too
// Waits at most timeout_ms (-1: no limit) for the next event and returns its
// source: the pin, or the timer's id. -1: none came.
extern fn event_wait(timeout_ms: i32) -> i32 = "mg_event_wait";
extern fn event_us() -> i64 = "mg_event_us";            // when it happened, as micros()
extern fn event_level() -> i32 = "mg_event_level";      // the pin's level then; 1 for a timer; -1: too fast, stopped
extern fn event_pending() -> i32 = "mg_event_pending";  // events waiting (the queue holds 255)
extern fn event_dropped() -> i64 = "mg_event_dropped";  // lost to a full queue

// The next event: its source (-1: none within timeout_ms), time and level.
fn event_next(timeout_ms: i32) -> i32, i64, i32 {
    let src = event_wait(timeout_ms);
    return src, event_us(), event_level();
}

// --- sensors and system -------------------------------------------------
extern fn chip_temp_c() -> f32 = "mg_chip_temp_c";
extern fn hw_random() -> u32 = "mg_random";
extern fn free_heap() -> i32 = "mg_free_heap";
extern fn cpu_mhz() -> i32 = "mg_cpu_mhz";
extern fn core_id() -> i32 = "mg_core_id";
// Prints how much of each stack the program has used so far. Data stacks
// are measured only in a build with --stack-report.
extern fn stack_report() = "mg_stack_report";
// The calling thread's priority, in steps above the one every thread of a
// program starts at: 0, or 1 to 3 (1 on the H7) to run ahead of the threads
// at 0 whenever it is ready. A thread that waits for events at 1 has each
// one as it comes, whatever the workers at 0 are doing; while it runs, a
// worker on its core waits. Returns the level set.
extern fn task_priority(up: i32) -> i32 = "mg_task_priority";
