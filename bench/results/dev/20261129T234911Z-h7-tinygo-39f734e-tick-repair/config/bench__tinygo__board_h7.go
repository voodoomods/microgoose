// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build stm32h7

package main

import (
	"device/arm"
	"device/stm32"
	"machine"
	"math/bits"
	"os"
	"runtime/volatile"
	"time"
	"unsafe"
)

// The H7's console is SEGGER RTT (-serial=rtt). TinyGo's RTT drops what
// doesn't fit in its 1 KB buffer, and the timer benchmarks print 6 KB at
// once, so write waits for room, as long as the debugger keeps reading:
// after 2 s with no progress (no debugger attached) it writes anyway.
// After writing it cleans the data buffer's cache lines, so the debugger,
// which reads memory and not the cache, sees what was written.
func write(b []byte) {
	cb := unsafe.Pointer(machine.Serial) // SEGGER_RTT_CB; up buffer 0 at offset 24
	data := uintptr(*(*uint32)(unsafe.Add(cb, 28)))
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
	machine.DCacheClean(data, uintptr(size))
}

// uncacheRTT gives the RTT control block an MPU region of its own,
// uncached. TinyGo's MPU setup makes AXI SRAM, where the block is,
// write-back cacheable, and the block's write offset (the CPU's) and read
// offset (the debugger's) share a cache line: writing the line back would
// overwrite the debugger's read offset. The region is the smallest
// aligned power of two that holds the block's 72 bytes; the C and Rust
// builds put their blocks in DTCM, which isn't cached.
func uncacheRTT() {
	const cbSize = 72
	cb := uintptr(unsafe.Pointer(machine.Serial))
	size := uintptr(32)
	for cb&^(size-1)+size < cb+cbSize {
		size *= 2
	}
	base := cb &^ (size - 1)
	machine.DCacheFlush(base, size)
	arm.MPU.RNR.Set(3) // TinyGo's runtime uses regions 0 to 2
	arm.MPU.RBAR.Set(uint32(base))
	arm.MPU.RASR.Set(arm.MPU_RASR_XN | 1<<arm.MPU_RASR_TEX_Pos | // normal memory, not cacheable
		0x3<<arm.MPU_RASR_AP_Pos | uint32(bits.Len(uint(size))-2)<<arm.MPU_RASR_SIZE_Pos |
		arm.MPU_RASR_ENABLE)
	arm.Asm("dsb 0xF")
	arm.Asm("isb 0xF")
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
	uncacheRTT()
	demcr.SetBits(1 << 24) // TRCENA
	dwtLAR.Set(0xC5ACCE55)
	dwtCtl.SetBits(1) // CYCCNTENA
	checkTickTimer()
}

// checkTickTimer repairs TIM3, the runtime's clock, when its prescaler
// write was lost, and reports what it found. TinyGo's TIM.Configure writes
// the prescaler right after enabling the timer's clock; on the H7 that
// first write can be lost (ST's HAL reads the RCC register back first:
// "Delay after an RCC peripheral clock enabling"). With the prescaler at 0
// instead of 30, TIM3 counts 31 times too fast, and so does every time
// the runtime reports. The repair runs TinyGo's own Configure again, with
// the runtime's 10 ms period (TICK_INTR_PERIOD_NS), before the suite reads
// the clock.
//
// @meta tim3_psc is the prescaler the runtime left; cycles_per_count is
// CPU cycles per TIM3 count afterwards, 62 at 400 MHz.
func checkTickTimer() {
	psc := stm32.TIM3.PSC.Get()
	if psc == 0 {
		machine.TIM3.Configure(machine.PWMConfig{Period: 10e6})
	}
	c0, t0 := cyccnt.Get(), stm32.TIM3.CNT.Get()
	for cyccnt.Get()-c0 < 100_000 {
	}
	c1, t1 := cyccnt.Get(), stm32.TIM3.CNT.Get()
	s("@meta tim3_psc ")
	n(int64(psc))
	s(" cycles_per_count ")
	n(int64(c1-c0) / max(int64(uint16(t1-t0)), 1))
	end()
}

func onTick() {
	select {
	case ticks <- nowUS():
	default:
	}
}

func timerStart(periodUS uint32) {
	// Enable TIM5's clock and read the register back before Configure
	// writes the prescaler (see checkTickTimer).
	stm32.RCC.APB1LENR.SetBits(stm32.RCC_APB1LENR_TIM5EN)
	_ = stm32.RCC.APB1LENR.Get()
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
