// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// Counts the board's boots in flash/boots.txt: files under flash/ survive a
// reset, a power cut and a new firmware. Everything else in the file tree
// lives in RAM. Run it, press the board's reset button, run it again:
//   microgoose new boots --example boots
//   microgoose run boots/main.goose --seconds 5
import std;
import os;

fn main() {
    var text: u8[>..] = [];
    var boots: i64 = 0;
    if read_file("flash/boots.txt", text) {
        let n, ok = parse_int(trim(text));
        if ok { boots = n; }
    }
    boots += 1;
    var out: u8[>..] = [];
    format_int(out, boots, 10, 0, ' ');
    if !write_file("flash/boots.txt", out) {
        // The STM32H7 has no flash/ yet; an ESP32 flashed with an older
        // MicroGoose gets one at its next USB flash.
        print("this board keeps no files across a reset: no flash/ folder");
        return;
    }
    print("boot number ", boots, " of this board (kept in flash/boots.txt)");
    // Outside flash/, files are in RAM: this one never outlives a boot.
    print("scratch.txt left from the boot before: ", file_exists("scratch.txt"));
    write_file("scratch.txt", out);
}
