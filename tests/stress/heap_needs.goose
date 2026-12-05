// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// How much heap does each thing a program can do take, beyond its data
// stacks? On a board with no PSRAM the port gives a data stack only while
// that leaves room for the rest (MG_INTERNAL_FLOOR in mg_compat.c), and
// this measures the rest: the free heap before each feature, while it is
// open or held, and after it is closed again. Nothing needs to be wired:
// the peripherals are only opened. Pins are the WROOM-32's; it leaves
// GPIO4 alone.
//   microgoose run heap_needs.goose --target esp32
import std;
import os;
import mcu;

struct Up { n: i64 }
struct Hold { n: i64 }

thread_fn holder() {
    qput(Up { n: 1 });
    let h = qget<Hold>();
}

fn need(what: u8[], before: i32, during: i32) {
    delay_ms(20);       // a finished worker's stack can be freed after thread_wait returns
    let after = free_heap();
    print("@need ", what, ": held ", before - during, " bytes, kept after ", before - after);
}

fn main() {
    var text: u8[>..] = [];
    var buf: u8[64] = [0; 64];
    var samples: u16[64] = [0; 64];
    print("@start free ", free_heap());

    var b = free_heap();
    qput(Up { n: 0 });
    let first = qget<Up>();
    need("a queue's first message", b, free_heap());

    b = free_heap();
    for i in 1000 { qput(Up { n: i }); }
    var d = free_heap();
    for i in 1000 { let x = qget<Up>(); }
    need("1000 messages waiting in a queue", b, d);

    b = free_heap();
    var id = thread_spawn(holder);
    var up = qget<Up>();
    d = free_heap();
    qput(Hold { n: 1 });
    thread_wait(id);
    need("a worker, waiting", b, d);

    b = free_heap();
    id = thread_spawn(holder);
    up = qget<Up>();
    d = free_heap();
    qput(Hold { n: 1 });
    thread_wait(id);
    need("a second worker, waiting", b, d);

    b = free_heap();
    let t = timer_every(1000);
    d = free_heap();
    timer_stop(t);
    need("timer_every", b, d);

    b = free_heap();
    pin_input(13, PULL_UP);
    let w = pin_watch(13, CHANGE, 0);
    d = free_heap();
    pin_watch(13, 0, 0);
    need("pin_watch", b, d);

    b = free_heap();
    let u = uart_open(33, 32, 115200);
    d = free_heap();
    uart_close(u);
    need("uart_open", b, d);

    b = free_heap();
    let i2c = i2c_open(21, 22, 100000);
    d = free_heap();
    i2c_close(i2c);
    need("i2c_open", b, d);

    b = free_heap();
    let spi = spi_open(18, 23, 19, 1000000, 0);
    d = free_heap();
    spi_close(spi);
    need("spi_open", b, d);

    b = free_heap();
    let can = can_open(27, 27, 500000, CAN_LOOPBACK);
    d = free_heap();
    can_close(can);
    need("can_open", b, d);

    b = free_heap();
    let hz = pwm_start(26, 1000);
    d = free_heap();
    pwm_stop(26);
    need("pwm_start", b, d);

    b = free_heap();
    let mv = adc_read_mv(34);
    need("adc_read_mv", b, free_heap());

    b = free_heap();
    let got = adc_capture(34, 20000, samples[..]);
    need("adc_capture", b, free_heap());

    b = free_heap();
    let ok = dac_write(25, 100);
    d = free_heap();
    dac_off(25);
    need("dac_write", b, d);

    b = free_heap();
    let c = chip_temp_c();
    need("chip_temp_c", b, free_heap());

    b = free_heap();
    text.append("heap_needs");
    let wrote = write_file("scratch.txt", text);
    d = free_heap();
    need("a file in RAM, written", b, d);

    b = free_heap();
    let kept = write_file("flash/heap_needs.txt", text);
    d = free_heap();
    need("a file in flash/, written", b, d);

    b = free_heap();
    var back: u8[>..] = [];
    let rd = read_file("flash/heap_needs.txt", back);
    need("a file in flash/, read", b, free_heap());

    print("@opened uart ", u, " i2c ", i2c, " spi ", spi, " can ", can, " pwm ", hz,
          " watch ", w, " timer ", t, " adc_mv ", mv, " captured ", got, " dac ", ok,
          " wrote ", wrote, " ", kept, " read ", rd);
    print("@end free ", free_heap());
    print("@done");
}
