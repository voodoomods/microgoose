# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""PlatformIO extra script: builds the FreeRTOS kernel that STM32CubeH7
ships (Middlewares/Third_Party/FreeRTOS, MIT licensed) into the H7 port.
Goose threads run as its tasks; FreeRTOSConfig.h is in include/."""
from os.path import join

Import("env")  # noqa: F821 (PlatformIO defines it)

fw = env.PioPlatform().get_package_dir("framework-stm32cubeh7")  # noqa: F821
rtos = join(fw, "Middlewares", "Third_Party", "FreeRTOS", "Source")
# The H7 port is hard-float, so tasks need the ARM_CM4F port, which saves
# a task's FPU registers when it has used them. A soft-float build (the
# benchmarks' C reference) has no FPU state, and the Cortex-M3 port fits.
hard = "-mfloat-abi=hard" in " ".join(env.get("CCFLAGS", []) + env.get("LINKFLAGS", []))  # noqa: F821
port = join("portable", "GCC", "ARM_CM4F" if hard else "ARM_CM3")
env.Append(CPPPATH=[join(rtos, "include"), join(rtos, port)])  # noqa: F821
lib = env.BuildLibrary(  # noqa: F821
    join("$BUILD_DIR", "FreeRTOS"), rtos,
    src_filter=["-<*>", "+<tasks.c>", "+<list.c>", "+<queue.c>", f"+<{port}/port.c>"])
env.Append(LIBS=[lib])  # noqa: F821
