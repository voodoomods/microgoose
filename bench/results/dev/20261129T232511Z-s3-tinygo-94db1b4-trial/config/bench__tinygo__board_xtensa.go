// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build esp32 || esp32s3

package main

import (
	"device"
	"os"
	"time"
)

// The ESP32s' console is UART0 at 115200 baud, through the runtime.
func write(b []byte) { os.Stdout.Write(b) }

// coreID reads the core number from the PRID register.
func coreID() int64 { return int64(device.AsmFull("rsr {}, PRID", nil)>>13) & 1 }

func cycles() uint32 { return uint32(device.AsmFull("rsr {}, CCOUNT", nil)) }

// cpuMHz counts this core's cycles over 100 ms of the runtime's clock. It
// spins rather than sleeps, so the goroutine stays on one core and reads
// one core's counter.
func cpuMHz() int64 {
	t0 := time.Now()
	c0 := cycles()
	for time.Since(t0) < 100*time.Millisecond {
	}
	c1 := cycles()
	return (int64(c1-c0) + 50_000) / 100_000
}
