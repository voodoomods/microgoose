# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""PlatformIO extra script: builds the FreeRTOS kernel that STM32CubeH7
ships (Middlewares/Third_Party/FreeRTOS, MIT licensed) into the H7 port.
Goose threads run as its tasks; FreeRTOSConfig.h is in include/."""
import threading
from os.path import basename, join

Import("env")  # noqa: F821 (PlatformIO defines it)

# One archiver at a time. The H7's toolchain (GCC 7.2.1, binutils 2.29)
# writes an archive through a temporary file in the archive's folder, and on
# Windows two ar or ranlib runs at once in one folder can take the same one.
# This library and the framework's libFrameworkCMSISDevice.a are archived in
# $BUILD_DIR side by side, so a parallel build could end with "unable to
# rename" or "Permission denied", or with one archive holding the other's
# objects, which the next build takes as up to date and fails to link. Two
# archivers started together in one folder went wrong in 36 rounds of 200.
# Compiling and linking don't wait for this lock.
_archiving = threading.Lock()
_spawn = env["SPAWN"]  # noqa: F821


def _archivers_one_at_a_time(sh, escape, cmd, args, spawn_env):
    name = basename(str(cmd).strip('"')).lower()
    if name.endswith(".exe"):
        name = name[:-4]
    if name.endswith(("-ar", "-ranlib")) or name in ("ar", "ranlib"):
        with _archiving:
            return _spawn(sh, escape, cmd, args, spawn_env)
    return _spawn(sh, escape, cmd, args, spawn_env)


env.Replace(SPAWN=_archivers_one_at_a_time)  # noqa: F821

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
