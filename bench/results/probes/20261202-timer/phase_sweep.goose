// EXPERIMENT ONLY. Does a wake's time depend on where in the scheduler's
// 1 ms tick its event falls? Nothing else runs. A 1 kHz source is started
// K * 50 us after a tick, for K = 0..19, so its events fall at one point
// of the tick for a whole run, and that point moves by 50 us from run to
// run. The source is a 1 kHz PWM wave on GPIO4 that the pin watches
// (`pwm`), then a 1 ms timer (`timer`). Each `@s` line is one run of N
// events after WARM: where the events fell (us after a tick, from the
// first one counted), and the fastest, median and slowest wake in us.
// Nothing else may drive GPIO4.
//   microgoose run phase_sweep.goose --target esp32 --include phase_sweep.h --seconds 60
import mcu;

extern fn ps_tick();

let WARM = 10;
let N = 300;
var TOOK: i64[N] = [0; N];
var WRONG: i64 = 0;

fn sort(n: i64) {
    for i in 1..n {
        let v = TOOK[i];
        var j = i - 1;
        while j >= 0 && TOOK[j] > v { TOOK[j + 1] = TOOK[j]; j--; }
        TOOK[j + 1] = v;
    }
}

fn run(kind: u8[:], timer: bool, k: i64) {
    ps_tick();                         // back just after a tick
    let tick = micros();
    while micros() - tick < k * 50 {}
    var want: i32 = 4;
    if timer { want = timer_every(1000); }
    else { pwm_start(4, 1000); pwm_duty(4, 0.5); pin_watch(4, RISING, 0); }
    var n = 0;
    var seen = 0;
    var phase: i64 = -1;
    var bad = 0;
    while seen < WARM + N {
        let src = event_wait(100);
        let now = micros();
        if src != want { bad++; if src < 0 { break; } continue; }
        if seen >= WARM {
            if phase < 0 { phase = (event_us() - tick) % 1000; }
            TOOK[n] = now - event_us();
            n++;
        }
        seen++;
    }
    if timer { timer_stop(want); }
    else { pin_watch(4, 0, 0); pwm_stop(4); }
    if n != N || bad > 0 { WRONG++; }
    sort(n);
    if n > 0 {
        print("@s ", kind, " k ", k, " phase_us ", phase, " n ", n, " us ", TOOK[0], " ", TOOK[n / 2], " ", TOOK[n - 1],
              " other ", bad);
    }
    delay_ms(20);
}

fn main() {
    delay_ms(300);
    print("@meta probe phase_sweep cpu_mhz ", cpu_mhz());
    for round in 2 {
        for k in 20 { run("pwm", false, k); }
        for k in 20 { run("timer", true, k); }
    }
    if WRONG == 0 { print("@pass"); }
    else { print("@fail wrong ", WRONG); }
    print("@done");
}
