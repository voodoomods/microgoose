// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// The smallest MicroGoose program: plain Goose, no hardware.
struct Point { x: i32, y: i32 }

fn sum_to(n: i32) -> i32 {
    var total: i32 = 0;
    for i: i32 in 1..n + 1 { total += i; }
    return total;
}

fn main() {
    let p = Point { 3, 4 };
    print("hello from Goose on a microcontroller");
    print("p = ", p.x, ",", p.y, "  sum_to(10) = ", sum_to(10));
    var squares: i64[>..] = [];
    for i in 100 { squares.push(i * i); }
    print("pushed ", squares.len, " squares, last ", squares[99]);
}
