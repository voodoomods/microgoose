// What does a read or a write at MG_GL_NONE (0xF0000000) do? own_globals
// gives that address to a worker that uses no global, so that a use the
// build did not foresee stops the program where it happens.
import mcu;
extern fn gn_read(off: i64) -> i64;
extern fn gn_write(off: i64);

fn main() {
    print("@reading at 0xF0000000 + 36000");
    let v = gn_read(36000);
    print("@read gave ", v, ": no fault");
    print("@writing at 0xF0000000");
    gn_write(0);
    print("@write returned: no fault");
    print("@done");
}
