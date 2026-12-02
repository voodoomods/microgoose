// What does a write at MG_GL_NONE (0xF0000000) do? See gl_none.goose,
// which reads there, and stops at the read.
import mcu;
extern fn gn_read(off: i64) -> i64;
extern fn gn_write(off: i64);

fn main() {
    print("@writing at 0xF0000000 + 36000");
    gn_write(36000);
    print("@write returned: no fault");
    print("@done");
}
