// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// Compute benchmark: primes below N with a byte sieve on a data stack.
import esp;

fn main() {
    let n = 200000;
    let t0 = micros();
    var composite: u8[>..] = [];
    for i in n { composite.push(0); }
    var count = 0;
    for i in 2..n {
        if composite[i] == 0 {
            count++;
            var j = i * i;
            while j < n { composite[j] = 1; j += i; }
        }
    }
    let us = micros() - t0;
    print(count, " primes below ", n, " in ", us / 1000, " ms (", cpu_mhz(), " MHz)");
}
