# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""PlatformIO extra script: the H7's double-precision FPU (FPv5-D16) at link
time as well, so the hard-float newlib and libm are linked. platformio.ini
gives the compiler the same flags."""
Import("env")  # noqa: F821 (PlatformIO defines it)
env.Append(LINKFLAGS=["-mfpu=fpv5-d16", "-mfloat-abi=hard"])  # noqa: F821
