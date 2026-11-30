// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build esp32s3

package main

import (
	"device/esp"
	"runtime/interrupt"
)

// The benchmark timer is TIMG1's timer 0, counting microseconds (the
// 80 MHz APB clock divided by 80), its alarm interrupt on CPU interrupt
// 12, a level-1 interrupt the runtime and machine package don't use
// (the S3's interrupt matrix routes it to core 0).
// TinyGo's runtime keeps time with TIMG0.
const timerCPUInterrupt = 12

var tick interrupt.Interrupt

func boardInit() {
	esp.TIMG1.T0CONFIG.Set(esp.TIMG_TCONFIG_INCREASE | esp.TIMG_TCONFIG_AUTORELOAD |
		80<<esp.TIMG_TCONFIG_DIVIDER_Pos)
	esp.INTERRUPT_CORE0.SetTG1_T0_INT_MAP(timerCPUInterrupt)
	tick = interrupt.New(timerCPUInterrupt, onTick)
	tick.Enable()
}

func onTick(interrupt.Interrupt) {
	now := nowUS()
	esp.TIMG1.INT_CLR_TIMERS.Set(1)
	// The ESP32-S3 clears ALARM_EN when the alarm fires; the counter has
	// already reloaded to 0.
	esp.TIMG1.T0CONFIG.SetBits(esp.TIMG_TCONFIG_ALARM_EN)
	select {
	case ticks <- now:
	default:
	}
}

func timerStart(periodUS uint32) {
	t := esp.TIMG1
	t.T0CONFIG.ClearBits(esp.TIMG_TCONFIG_EN | esp.TIMG_TCONFIG_ALARM_EN)
	t.T0LOADLO.Set(0)
	t.T0LOADHI.Set(0)
	t.T0LOAD.Set(1) // any write loads the counter
	t.T0ALARMLO.Set(periodUS)
	t.T0ALARMHI.Set(0)
	t.INT_CLR_TIMERS.Set(1)
	t.INT_ENA_TIMERS.SetBits(1)
	t.T0CONFIG.SetBits(esp.TIMG_TCONFIG_EN | esp.TIMG_TCONFIG_ALARM_EN)
}

func timerStop() {
	t := esp.TIMG1
	t.INT_ENA_TIMERS.ClearBits(1)
	t.T0CONFIG.ClearBits(esp.TIMG_TCONFIG_EN | esp.TIMG_TCONFIG_ALARM_EN)
	t.INT_CLR_TIMERS.Set(1)
}
