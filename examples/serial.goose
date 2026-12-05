// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// UART, SPI and I2C with no wiring: each bus checks itself.
//  - UART: one pin as both TX and RX, so the port hears what it sends. The
//    Pico 2 W can't share a pin that way: connect GPIO0 (TX) to GPIO1 (RX).
//  - SPI: on the ESP32s and the Pico 2 W, MISO on the MOSI pin reads back
//    what goes out. On the H7, connect PB15 (MOSI) to PB14 (MISO).
//  - I2C: a scan of every address, which lists what's connected.
import mcu;

fn main() {
    let h7 = adc_bits() == 16;
    let pico = cpu_mhz() == 150;
    // ESP32s: UART on GPIO4; SPI SCK GPIO14, MOSI and MISO GPIO13; I2C SDA
    // GPIO5, SCL GPIO18. H7: UART on PB10 (USART3); SPI2 on PB13, PB15,
    // PB14; I2C1 on PB9 (SDA), PB8 (SCL). Pico 2 W: UART0 on GPIO0 (TX) and
    // GPIO1 (RX); SPI0 on GPIO18, GPIO19; I2C0 on GPIO4 (SDA), GPIO5 (SCL).
    var uart_tx: i32 = 4;
    var uart_rx: i32 = 4;
    var sck: i32 = 14;
    var mosi: i32 = 13;
    var miso: i32 = 13;
    var sda: i32 = 5;
    var scl: i32 = 18;
    if h7 { uart_tx = 26; uart_rx = 26; sck = 29; mosi = 31; miso = 30; sda = 25; scl = 24; }
    if pico { uart_tx = 0; uart_rx = 1; sck = 18; mosi = 19; miso = 19; sda = 4; scl = 5; }

    let port = uart_open(uart_tx, uart_rx, 115200);
    uart_write(port, "hello over one wire\n");
    var line: u8[>..] = [];
    if uart_read_line(port, line, 100) {
        print("UART: heard \"", line, "\"");
    } else {
        print("UART: heard nothing back");
    }
    uart_close(port);

    let bus = spi_open(sck, mosi, miso, 1000000, 0);
    let tx: u8[4] = [0xDE, 0xAD, 0xBE, 0xEF];
    var rx: u8[4] = [0, 0, 0, 0];
    spi_transfer(bus, -1, tx, rx);
    if rx[0] == tx[0] && rx[1] == tx[1] && rx[2] == tx[2] && rx[3] == tx[3] {
        print("SPI: read back the 4 bytes it sent");
    } else {
        print("SPI: sent 222 173 190 239, read ", rx[0], " ", rx[1], " ", rx[2], " ", rx[3]);
    }
    spi_close(bus);

    let i2c = i2c_open(sda, scl, 100000);
    var found = 0;
    for addr: i32 in 0x08..0x78 {
        if i2c_probe(i2c, addr) {
            print("I2C: a device answers at address ", addr);
            found++;
        }
    }
    if found == 0 { print("I2C: nothing on the bus"); }
    i2c_close(i2c);
}
