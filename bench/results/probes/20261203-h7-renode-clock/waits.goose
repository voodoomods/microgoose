// What the clock does where the cycle counter doesn't count (Renode):
// micros() around a delay, and a wait with a timeout that nothing ends.
import mcu;

fn main() {
    let a = micros();
    delay_ms(3);
    let b = micros();
    print("micros ", a, " then ", b, " after delay_ms(3); millis ", millis());
    for i: i32 in 3 {
        let t = micros();
        delay_ms(1);
        print("delay_ms(1) took ", micros() - t, " us");
    }
    let t0 = millis();
    let got = event_wait(200);
    print("event_wait(200) gave ", got, " after ", millis() - t0, " ms");
}
