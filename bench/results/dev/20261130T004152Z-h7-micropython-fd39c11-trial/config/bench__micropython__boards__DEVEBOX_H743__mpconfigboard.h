/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 VoodooMods
 *
 * The DevEBox STM32H743VIT6 board, for the MicroPython benchmark build
 * (bench/micropython). Based on MicroPython's VCC_GND_H743VI board, which has
 * the same chip and a 25 MHz crystal too. MicroPython ships no DevEBox board.
 *
 * - 400 MHz from the crystal, as the C reference runs (it uses the HSI) and
 *   with the same 2 flash wait states.
 * - No internal-flash filesystem: MicroPython's H743 builds use DTCM as its
 *   cache, and the benchmark's console (rtt.py) uses DTCM instead. The
 *   benchmark is frozen into the firmware as main.py.
 * - No USB and no LEDs: the console is RTT over the ST-Link, as for the other
 *   H7 builds, and nothing drives PA1, the board's LED.
 */

#define MICROPY_HW_BOARD_NAME       "DevEBox STM32H743VI"
#define MICROPY_HW_MCU_NAME         "STM32H743VI"

#define MICROPY_HW_ENABLE_RTC       (1)
#define MICROPY_HW_ENABLE_RNG       (1)
#define MICROPY_HW_ENABLE_ADC       (1)
#define MICROPY_HW_ENABLE_DAC       (1)
#define MICROPY_HW_ENABLE_USB       (0)
#define MICROPY_HW_HAS_SWITCH       (0)
#define MICROPY_HW_HAS_FLASH        (0)
#define MICROPY_HW_ENABLE_INTERNAL_FLASH_STORAGE (0)

// 25 MHz / 5 = 5 MHz into PLL1, x 160 = 800 MHz VCO, / 2 = 400 MHz
#define MICROPY_HW_CLK_PLLM         (5)
#define MICROPY_HW_CLK_PLLN         (160)
#define MICROPY_HW_CLK_PLLP         (2)
#define MICROPY_HW_CLK_PLLQ         (4)
#define MICROPY_HW_CLK_PLLR         (2)
#define MICROPY_HW_CLK_PLLVCI       (RCC_PLL1VCIRANGE_2)
#define MICROPY_HW_CLK_PLLVCO       (RCC_PLL1VCOWIDE)
#define MICROPY_HW_CLK_PLLFRAC      (0)

// PLL3, the USB clock in MicroPython's H7 clock setup (USB itself is off)
#define MICROPY_HW_CLK_PLL3M        (5)
#define MICROPY_HW_CLK_PLL3N        (48)
#define MICROPY_HW_CLK_PLL3P        (2)
#define MICROPY_HW_CLK_PLL3Q        (5)
#define MICROPY_HW_CLK_PLL3R        (2)
#define MICROPY_HW_CLK_PLL3VCI      (RCC_PLL3VCIRANGE_1)
#define MICROPY_HW_CLK_PLL3VCO      (RCC_PLL3VCOWIDE)
#define MICROPY_HW_CLK_PLL3FRAC     (0)

#define MICROPY_HW_FLASH_LATENCY    FLASH_LATENCY_2

// USART3 on PD8/PD9, as in the TinyGo board file; not the REPL
#define MICROPY_HW_UART3_TX         (pin_D8)
#define MICROPY_HW_UART3_RX         (pin_D9)
