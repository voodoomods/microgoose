// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build esp32

package main

import (
	"device/esp"
	"runtime/interrupt"
)

// The benchmark timer is TIMG1's timer 0, counting microseconds (the
// 80 MHz APB clock divided by 80), its alarm interrupt on CPU interrupt
// 12, a level-1 interrupt the runtime and machine package don't use.
// TinyGo's runtime keeps time with TIMG0.
const timerCPUInterrupt = 12

var tick interrupt.Interrupt

func boardInit() {
	esp.TIMG1.T0CONFIG.Set(esp.TIMG_T0CONFIG_INCREASE | esp.TIMG_T0CONFIG_AUTORELOAD |
		esp.TIMG_T0CONFIG_LEVEL_INT_EN | 80<<esp.TIMG_T0CONFIG_DIVIDER_Pos)
	esp.DPORT.PRO_TG1_T0_LEVEL_INT_MAP.Set(timerCPUInterrupt)
	tick = interrupt.New(timerCPUInterrupt, onTick)
	tick.Enable()
}

func onTick(interrupt.Interrupt) {
	now := nowUS()
	esp.TIMG1.INT_CLR_TIMERS.Set(1)
	// The ESP32 clears ALARM_EN when the alarm fires; the counter has
	// already reloaded to 0.
	esp.TIMG1.T0CONFIG.SetBits(esp.TIMG_T0CONFIG_ALARM_EN)
	select {
	case ticks <- now:
	default:
	}
}

func timerStart(periodUS uint32) {
	t := esp.TIMG1
	t.T0CONFIG.ClearBits(esp.TIMG_T0CONFIG_EN | esp.TIMG_T0CONFIG_ALARM_EN)
	t.T0LOADLO.Set(0)
	t.T0LOADHI.Set(0)
	t.T0LOAD.Set(1) // any write loads the counter
	t.T0ALARMLO.Set(periodUS)
	t.T0ALARMHI.Set(0)
	t.INT_CLR_TIMERS.Set(1)
	t.INT_ENA_TIMERS.SetBits(1)
	t.T0CONFIG.SetBits(esp.TIMG_T0CONFIG_EN | esp.TIMG_T0CONFIG_ALARM_EN)
}

func timerStop() {
	t := esp.TIMG1
	t.INT_ENA_TIMERS.ClearBits(1)
	t.T0CONFIG.ClearBits(esp.TIMG_T0CONFIG_EN | esp.TIMG_T0CONFIG_ALARM_EN)
	t.INT_CLR_TIMERS.Set(1)
}
