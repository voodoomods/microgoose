// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build stm32h7

package main

import (
	"device/stm32"
	"machine"
	"os"
	"runtime/volatile"
	"time"
	"unsafe"
)

// The H7's console is SEGGER RTT (-serial=rtt). TinyGo's RTT drops what
// doesn't fit in its 1 KB buffer, and the timer benchmarks print 6 KB at
// once, so write waits for room, as long as the debugger keeps reading:
// after 2 s with no progress (no debugger attached) it writes anyway.
func write(b []byte) {
	cb := unsafe.Pointer(machine.Serial) // SEGGER_RTT_CB; up buffer 0 at offset 24
	size := (*volatile.Register32)(unsafe.Add(cb, 32)).Get()
	wr := (*volatile.Register32)(unsafe.Add(cb, 36))
	rd := (*volatile.Register32)(unsafe.Add(cb, 40))
	if uint32(len(b)) < size {
		last, since := rd.Get(), time.Now()
		for (rd.Get()+size-wr.Get()-1)%size < uint32(len(b)) {
			if r := rd.Get(); r != last {
				last, since = r, time.Now()
			} else if time.Since(since) > 2*time.Second {
				break
			}
		}
	}
	os.Stdout.Write(b)
}

func coreID() int64 { return 0 }

var (
	demcr  = (*volatile.Register32)(unsafe.Pointer(uintptr(0xE000EDFC)))
	dwtCtl = (*volatile.Register32)(unsafe.Pointer(uintptr(0xE0001000)))
	cyccnt = (*volatile.Register32)(unsafe.Pointer(uintptr(0xE0001004)))
	dwtLAR = (*volatile.Register32)(unsafe.Pointer(uintptr(0xE0001FB0)))
)

// cpuMHz counts DWT cycles over 100 ms of the runtime's clock.
func cpuMHz() int64 {
	t0 := time.Now()
	c0 := cyccnt.Get()
	for time.Since(t0) < 100*time.Millisecond {
	}
	c1 := cyccnt.Get()
	return (int64(c1-c0) + 50_000) / 100_000
}

// The benchmark timer is TIM5 with a 1 ms period, through TinyGo's timer
// API, its interrupt raised to priority 3 as in the C and Rust builds
// (TinyGo's default is 0xc1). TinyGo's runtime keeps time with TIM3.
func boardInit() {
	demcr.SetBits(1 << 24) // TRCENA
	dwtLAR.Set(0xC5ACCE55)
	dwtCtl.SetBits(1) // CYCCNTENA
}

func onTick() {
	select {
	case ticks <- nowUS():
	default:
	}
}

func timerStart(periodUS uint32) {
	t := &machine.TIM5
	t.Configure(machine.PWMConfig{Period: uint64(periodUS) * 1000})
	t.SetWraparoundInterrupt(onTick)
	t.UpInterrupt.SetPriority(3 << 4)
}

func timerStop() {
	t := &machine.TIM5
	t.Device.CR1.ClearBits(stm32.TIM_CR1_CEN)
	t.Device.DIER.ClearBits(stm32.TIM_DIER_UIE)
	t.UpInterrupt.Disable()
}
