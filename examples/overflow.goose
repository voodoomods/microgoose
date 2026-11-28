// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// Deliberately overrun a data stack: on a PC the guard page faults; on the
// ESP32-S3 the MicroGoose guard (watchpoint + canary) has to catch it.
fn main() {
    var xs: i64[>..] = [];
    var i = 0;
    loop {
        xs.push(i);
        i++;
        if i % 256 == 0 { print("pushed ", i, " (", i * 8, " bytes)"); }
    }
}
