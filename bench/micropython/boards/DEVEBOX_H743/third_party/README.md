Two files here come unchanged from MicroPython's VCC_GND_H743VI board
(MicroPython v1.29.0, ports/stm32/boards/VCC_GND_H743VI), under the MIT
License, Copyright (c) 2013-2026 Damien P. George and the MicroPython
contributors. That board has the DevEBox's chip and a 25 MHz crystal too.

- third_party/stm32h7xx_hal_conf.h: the HAL configuration, which the board
  folder's own stm32h7xx_hal_conf.h includes.
- ../pins.csv: the pin list. It stays in the board folder because
  MicroPython's Makefile reads it from there.
