/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 VoodooMods */
/* As the C reference (PlatformIO's STM32H743VITX_FLASH.ld plus
   bench/c/h7/src/port_h7.c): code in flash, data in the AXI SRAM, the stack
   at the top of DTCM, and the RTT console at the start of DTCM, where
   OpenOCD looks for it (main.rs). */
MEMORY
{
  FLASH : ORIGIN = 0x08000000, LENGTH = 2048K
  RAM   : ORIGIN = 0x24000000, LENGTH = 512K
  DTCM  : ORIGIN = 0x20000000, LENGTH = 128K
}

_stack_start = ORIGIN(DTCM) + LENGTH(DTCM);
/* Above the RTT block and its buffers, as mg_h7.c's PSP_STACK_LO. */
_stack_end = ORIGIN(DTCM) + 0x2420;
