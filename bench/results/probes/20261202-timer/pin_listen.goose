// EXPERIMENT ONLY. Does this board's GPIO4 see another board's? The pin
// is an input, pulled down, and nothing here drives it. Rising edges are
// counted in 5 s windows for 150 s, while the other board runs
// pin_wake.goose (a 997 Hz wave on its GPIO4) for part of that time.
//   microgoose run pin_listen.goose --target esp32 --seconds 170
import mcu;

fn main() {
    pin_input(4, PULL_DOWN);
    pin_watch(4, RISING | COUNT_ONLY, 0);
    print("@meta probe pin_listen pin 4");
    var last: i64 = 0;
    for w in 30 {
        delay_ms(5000);
        let c = pin_count(4);
        print("@e window ", w, " rising_edges ", c - last, " level ", pin_read(4));
        last = c;
    }
    print("@done");
}
