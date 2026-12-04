// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// The Raspberry Pi Pico 2 W's import mcu, checked on the board with no wiring:
// GPIO, PWM (duty from the pin's own edge events), timers, the ADC and its
// captures, UART (edges counted on the TX pin), I2C on an empty bus, SPI
// through the controller's loopback (MISO = MOSI), chip selects, and two
// workers using pins. Uses GPIO0-7, 14-22 and 26-27: nothing may be wired
// to them. Ends with "fails: 0".
//   microgoose run tests/stress/pico_hal.goose --target pico2w --seconds 60
import mcu;

var FAILS: i64 = 0;

fn check(ok: bool, what: u8[]) {
    if ok { print("ok   ", what); }
    else { FAILS += 1; print("FAIL ", what); }
}

fn near(v: i64, want: i64, tol: i64) -> bool { return v >= want - tol && v <= want + tol; }

// The mean high time over 10 periods, from the pin's own edge events.
fn high_us(pin: i32) -> i64 {
    pin_watch(pin, CHANGE, 0);
    var rise: i64 = -1;
    var sum: i64 = 0;
    var n: i64 = 0;
    while n < 10 {
        let src, us, level = event_next(200);
        if src < 0 { break; }
        if src != pin { continue; }
        if level == 1 { rise = us; }
        else if rise >= 0 { sum += us - rise; n += 1; }
    }
    pin_watch(pin, 0, 0);
    if n == 0 { return -1; }
    return sum / n;
}

thread_fn toggler(pin: i32) {
    for i: i32 in 2000 { pin_write(pin, i % 2); }
    qput(pin);
}

fn gpio() {
    pin_output(15);
    pin_write(15, 1);
    check(pin_read(15) == 1, "GPIO15 output high reads 1");
    pin_write(15, 0);
    check(pin_read(15) == 0, "GPIO15 output low reads 0");
    pin_input(14, PULL_UP);
    delay_ms(1);
    check(pin_read(14) == 1, "GPIO14 pulled up reads 1");
    pin_input(14, PULL_DOWN);
    delay_ms(1);
    check(pin_read(14) == 0, "GPIO14 pulled down reads 0");
    check(pin_read(23) == -1 && pin_read(29) == -1 && pin_read(30) == -1, "WiFi chip pins and 30 read -1");
}

fn pwm() {
    check(pwm_start(14, 2000) == 2000, "PWM GPIO14 at 2 kHz");
    check(pwm_start(15, 3000) == -1, "GPIO15 shares GPIO14's slice: another frequency is refused");
    check(pwm_start(15, 2000) == 2000, "GPIO15 at the same frequency runs");
    pwm_duty(14, 0.25);
    pwm_duty(15, 0.75);
    delay_ms(2);
    let h14 = high_us(14);
    let h15 = high_us(15);
    print("     high times ", h14, " us and ", h15, " us (want 125, 375)");
    check(near(h14, 125, 4) && near(h15, 375, 4), "duty 25% and 75% at 2 kHz");
    pwm_stop(15);
    pwm_start(14, 50);
    pwm_pulse_us(14, 1500);
    delay_ms(45);
    let p = high_us(14);
    print("     servo pulse ", p, " us");
    check(near(p, 1500, 4), "50 Hz, 1500 us pulses");
    pwm_stop(14);
    check(pin_read(14) == 0, "stopped pin reads 0");
    check(pwm_start(0, 500) == 500, "GPIO0 at 500 Hz");
    check(pwm_start(16, 500) == -1, "GPIO16 is GPIO0's channel: refused while it runs");
    pwm_stop(0);
    check(pwm_start(16, 500) == 500, "GPIO16 runs once GPIO0 stops");
    pwm_stop(16);
    let slow = pwm_start(2, 10);
    let fast = pwm_start(6, 1000000);
    print("     10 Hz gave ", slow, ", 5 Hz gave ", pwm_start(4, 5), ", 1 MHz gave ", fast);
    check(slow == 10 && fast == 1000000, "10 Hz and 1 MHz");
    pwm_stop(2);
    pwm_stop(6);
    pwm_stop(4);
}

fn timers() {
    let t = timer_every(1000);
    var first: i64 = -1;
    var last: i64 = 0;
    var n: i64 = 0;
    var late: i64 = 0;
    var lo: i64 = 1000000;
    var hi: i64 = 0;
    while n < 200 {
        let src, us, level = event_next(100);
        if src < 0 { break; }
        if src != t { continue; }
        late += micros() - us;
        if first >= 0 {
            let gap = us - last;
            if gap < lo { lo = gap; }
            if gap > hi { hi = gap; }
        }
        if first < 0 { first = us; }
        last = us;
        n += 1;
    }
    let mean = (last - first) / (n - 1);
    print("     200 ticks, ", mean, " us apart on average; in the program ", late * 10 / n, " tenths of a us after the tick; gaps ", lo, " to ", hi, " us");
    check(n == 200 && near(mean, 1000, 1), "a 1 ms timer");
    let a = timer_every(5000);
    let b = timer_every(5000);
    let c = timer_every(5000);
    check(a > 0 && b > 0 && c > 0 && timer_every(5000) == -1, "four timers, then -1");
    check(timer_every(99) == -1, "under 100 us is refused");
    timer_stop(t);
    timer_stop(a);
    timer_stop(b);
    timer_stop(c);
    check(event_pending() == 0, "stopped timers leave nothing queued");
    check(event_wait(20) == -1, "and nothing more comes");
}

fn adc() {
    check(adc_bits() == 12 && adc_read_raw(15) == -1 && adc_range(26, 1000) == 3300, "ADC: 12 bits, GPIO15 has none, 3.3 V range");
    let mv = adc_read_mv(26);
    print("     GPIO26 floats at ", mv, " mV");
    check(mv >= 0 && mv <= 3300, "GPIO26 reads 0 to 3300 mV");
    let temp = chip_temp_c();
    print("     chip at ", temp, " C");
    check(temp > 5.0 && temp < 70.0, "chip temperature");
    var buf: u16[>..] = [];
    for i in 1000 { buf.push(0); }
    var t0 = micros();
    var hz = adc_capture(27, 10000, buf);
    var dt = micros() - t0;
    print("     10 kHz capture: ", hz, " Hz, ", dt, " us for 1000");
    check(hz == 10000 && near(dt, 100000, 2000), "10 kHz capture");
    t0 = micros();
    hz = adc_capture(27, 1000000, buf);
    dt = micros() - t0;
    print("     1 MHz asked: ", hz, " Hz, ", dt, " us for 1000");
    check(hz == 500000 && near(dt, 2000, 300), "the fastest capture is 500 kHz");
    var few: u16[>..] = [];
    for i in 20 { few.push(0); }
    t0 = micros();
    hz = adc_capture(27, 200, few);
    dt = micros() - t0;
    print("     200 Hz capture: ", hz, " Hz, ", dt, " us for 20");
    check(near(hz, 200, 2) && near(dt, 95000, 2000), "200 Hz capture (timed by the CPU)");
    var top: i64 = 0;
    for v in buf { if v > top { top = v; } }
    check(top <= 4095, "readings fit 12 bits");
    check(dac_bits() == 0 && !dac_write(26, 100), "no DAC");
}

fn uart() {
    check(uart_open(0, 0, 9600) == -1, "UART: one pin for both is refused");
    check(uart_open(1, 0, 9600) == -1, "TX and RX swapped are refused");
    check(uart_open(0, 5, 9600) == -1, "pins of two ports are refused");
    let u = uart_open(0, 1, 9600);
    check(u == 0, "GPIO0, GPIO1 are UART0");
    check(uart_open(12, 13, 9600) == -1, "UART0 on other pins while open is refused");
    check(uart_open(4, 5, 115200) == 1, "GPIO4, GPIO5 are UART1");
    check(uart_open(2, 3, 9600) == -1, "GPIO2, 3 (UART0's aux pins) while UART0 is open");
    pin_watch(0, CHANGE | COUNT_ONLY, 0);
    let msg: u8[10] = [0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55];
    check(uart_write(u, msg) == 10, "10 bytes written");
    delay_ms(20);
    print("     TX pin edges: ", pin_count(0));
    check(pin_count(0) == 100, "10 x 0x55 at 9600 baud: 100 edges on the TX pin");
    pin_watch(0, 0, 0);
    var rx: u8[4] = [0, 0, 0, 0];
    let t0 = micros();
    let n = uart_read(u, rx, 50);
    let dt = micros() - t0;
    check(n == 0 && near(dt, 50000, 1500) && uart_available(u) == 0, "nothing to read: 50 ms timeout");
    uart_close(u);
    uart_close(1);
    let aux = uart_open(2, 3, 9600);
    check(aux == 0, "GPIO2, GPIO3 (aux) are UART0 once it's closed");
    pin_watch(2, CHANGE | COUNT_ONLY, 0);
    uart_write(aux, msg);
    delay_ms(20);
    check(pin_count(2) == 100, "and GPIO2 sends");
    pin_watch(2, 0, 0);
    uart_close(aux);
    let u26 = uart_open(26, 27, 9600);
    pin_watch(26, CHANGE | COUNT_ONLY, 0);
    uart_write(u26, msg);
    delay_ms(20);
    check(u26 == 1 && pin_count(26) == 100, "GPIO26 sends as UART1 (aux)");
    pin_watch(26, 0, 0);
    uart_close(u26);
}

fn i2c() {
    check(i2c_open(5, 4, 100000) == -1, "I2C: SDA and SCL swapped are refused");
    check(i2c_open(6, 9, 100000) == -1, "pins of two buses are refused");
    check(i2c_open(4, 5, 5000) == -1, "5 kHz is refused");
    let b = i2c_open(4, 5, 100000);
    check(b == 0, "GPIO4, GPIO5 are I2C0");
    check(i2c_open(6, 7, 400000) == 1, "GPIO6, GPIO7 are I2C1");
    var t0 = micros();
    var found = 0;
    for addr: i32 in 0x08..0x78 { if i2c_probe(b, addr) { found += 1; } }
    var dt = micros() - t0;
    print("     scan: ", found, " found in ", dt / 1000, " ms");
    check(found == 0, "an empty bus answers nowhere");
    let w: u8[2] = [1, 2];
    var r: u8[2] = [0, 0];
    check(!i2c_write(b, 0x50, w) && !i2c_read(b, 0x50, r) && !i2c_write_read(b, 0x50, w, r), "write, read, write_read to nobody fail");
    check(!i2c_probe(1, 0x3C) && !i2c_probe(2, 0x3C), "bus 1 empty too; bus 2 doesn't exist");
    i2c_close(b);
    i2c_close(1);
}

fn spi() {
    check(spi_open(10, 19, 19, 1000000, 0) == -1, "SPI: pins of two buses are refused");
    check(spi_open(18, 19, 19, 1000, 0) == -1, "1 kHz is refused");
    let tx: u8[4] = [0xDE, 0xAD, 0xBE, 0xEF];
    for mode: i32 in 4 {
        let s = spi_open(18, 19, 19, 1000000, mode);
        var rx: u8[4] = [0, 0, 0, 0];
        spi_transfer(s, -1, tx, rx);
        check(s == 0 && rx[0] == 0xDE && rx[1] == 0xAD && rx[2] == 0xBE && rx[3] == 0xEF, "loopback (MISO = MOSI) reads back, a mode");
    }
    let s = spi_open(18, 19, 19, 75000000, 0);
    var big_tx: u8[>..] = [];
    var big_rx: u8[>..] = [];
    for i in 300 { big_tx.push((i * 7 % 256) as u8); big_rx.push(0); }
    spi_transfer(s, -1, big_tx, big_rx);
    var same = true;
    for i in 300 { if big_tx[i] != big_rx[i] { same = false; } }
    check(same, "300 bytes at 75 MHz read back");
    let one: u8[1] = [0xA5];
    var three: u8[3] = [0, 0, 0];
    spi_write_read(s, -1, one, three);
    check(three[0] == 0xFF && three[1] == 0xFF && three[2] == 0xFF, "write_read: 0xFF past the data");
    pin_watch(17, FALLING | COUNT_ONLY, 0);
    spi_write(s, 17, tx);
    spi_write(s, 17, tx);
    check(pin_count(17) == 2 && pin_read(17) == 1, "chip select on GPIO17: low per call, high after");
    pin_watch(17, 0, 0);
    spi_close(s);
    let real = spi_open(18, 19, 16, 1000000, 0);
    var rx: u8[4] = [0, 0, 0, 0];
    spi_transfer(real, -1, tx, rx);
    check(real == 0 && rx[0] == 0xFF && rx[3] == 0xFF, "MISO GPIO16, pulled up, reads 0xFF");
    spi_close(real);
}

fn threads() {
    pin_output(20);
    pin_output(21);
    thread_spawn(toggler, 20);
    thread_spawn(toggler, 21);
    let t = timer_every(1000);
    var ticks = 0;
    var done = 0;
    let t0 = millis();
    while done < 2 && millis() - t0 < 2000 {
        if event_wait(10) == t { ticks += 1; }
        let p, ok = qpoll<i32>();
        if ok { done += 1; }
    }
    timer_stop(t);
    print("     workers done: ", done, ", ticks meanwhile: ", ticks);
    check(done == 2, "two workers drive pins while the program takes timer events");
}

fn main() {
    print("Pico 2 W import mcu check, ", cpu_mhz(), " MHz, free heap ", free_heap());
    gpio();
    pwm();
    timers();
    adc();
    uart();
    i2c();
    spi();
    threads();
    check(can_open(0, 1, 500000, CAN_LOOPBACK) == -1, "no CAN");
    print("random ", hw_random(), " ", hw_random(), "; core ", core_id());
    print("fails: ", FAILS);
}
