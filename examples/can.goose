// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// CAN with no wiring: the bus in loopback hears its own frames, so the
// board needs no transceiver. On the ESP32s, TX and RX are one pin
// (GPIO4); on the H7, FDCAN1 on PD1 (TX) and PD0 (RX).
//  - three frames: 11-bit, 29-bit and a remote frame
//  - a filter that keeps ids 0x120 to 0x12F
import mcu;

fn main() {
    let h7 = adc_bits() == 16;
    var tx: i32 = 4;
    var rx: i32 = 4;
    if h7 { tx = 49; rx = 48; }
    let bus = can_open(tx, rx, 500000, CAN_LOOPBACK);
    if bus < 0 { print("no CAN bus"); return; }

    let hello: u8[5] = [0x68, 0x65, 0x6C, 0x6C, 0x6F];
    can_send(bus, 0x123, hello, 0, 100);
    can_send(bus, 0x18FEF100, hello[0..2], CAN_EXT, 100);
    can_send(bus, 0x7DF, hello[0..0], CAN_RTR, 100);
    var data: u8[8] = [0, 0, 0, 0, 0, 0, 0, 0];
    while true {
        let n, id, flags = can_read(bus, data, 100);
        if n < 0 { break; }
        if (flags & CAN_RTR) != 0 {
            print("remote frame for id ", id);
        } else if (flags & CAN_EXT) != 0 {
            print("29-bit id ", id, ": ", n, " bytes, first ", data[0]);
        } else {
            print("11-bit id ", id, ": ", n, " bytes, first ", data[0]);
        }
    }

    can_filter(bus, 0x120, 0x7F0, 0);
    for id: i32 in 0x11E..0x132 { can_send(bus, id, hello, 0, 100); }
    var kept: i32 = 0;
    while can_receive(bus, data, 100) >= 0 { kept++; }
    print("the filter kept ", kept, " of 20 frames (0x120 to 0x12F)");
    print("state ", can_state(bus), ", errors: tx ", can_tx_errors(bus), " rx ", can_rx_errors(bus));
    can_close(bus);
}
