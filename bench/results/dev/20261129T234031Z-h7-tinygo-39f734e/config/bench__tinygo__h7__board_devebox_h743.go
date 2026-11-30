// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods

//go:build devebox_h743

// The DevEBox STM32H743VITX board, for TinyGo's machine package: TinyGo
// has no board file for it. bench/run.py copies this file into a TinyGo
// tree of its own (build/tinygo-root), next to TinyGo's board files.
//
// What differs from TinyGo's Nucleo-H753ZI: a 25 MHz crystal, not the
// ST-Link's 8 MHz clock in bypass mode. The rest (USART3 on PD8/PD9,
// SPI1, I2C1) only satisfies the machine package; the benchmarks use RTT.

package machine

import (
	"device/stm32"
	"runtime/interrupt"
)

const xtalHz = 25_000_000
const hseBypass = false

const (
	LED         = LED_BUILTIN
	LED_BUILTIN = PA1
)

const (
	UART_TX_PIN = PD8
	UART_RX_PIN = PD9
	UART_ALT_FN = AF7_SPI2_3_USART1_2_3_UART5_SPDIFRX
)

var (
	UART1  = &_UART1
	_UART1 = UART{
		Buffer:            NewRingBuffer(),
		Bus:               stm32.USART3,
		TxAltFuncSelector: UART_ALT_FN,
		RxAltFuncSelector: UART_ALT_FN,
	}
	DefaultUART = UART1
)

func init() {
	UART1.Interrupt = interrupt.New(stm32.IRQ_USART3, _UART1.handleInterrupt)
}

const (
	SPI0_SCK_PIN = PA5
	SPI0_SDI_PIN = PA6
	SPI0_SDO_PIN = PA7
)

var (
	SPI1 = &SPI{
		Bus:             stm32.SPI1,
		AltFuncSelector: AF5_SPI1_2_3_4_5_6_I2S,
	}
	SPI0 = SPI1
)

const (
	I2C0_SCL_PIN = PB8
	I2C0_SDA_PIN = PB9
)

var (
	I2C1 = &I2C{
		Bus:             stm32.I2C1,
		AltFuncSelector: AF4_I2C1_2_3_4_USART1,
	}
	I2C0 = I2C1
)
