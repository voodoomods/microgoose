# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""PlatformIO extra script: what esptool does after an upload.

`mg run` sets MG_UPLOAD_AFTER=no-reset so the upload leaves the chip in its
bootloader, and the monitor's reset is the program's one start (the output
from boot shows, and nothing the program does happens twice). Unset, the
upload resets the chip into the program as usual (`mg flash`).

An environment variable, not a project option (`-O board_upload...`): the
project options are part of PlatformIO's build checksum, so changing one
rebuilds everything from clean.
"""
import os

Import("env")  # noqa: F821 (SCons provides Import and env)

after = os.environ.get("MG_UPLOAD_AFTER")
if after:
    flags = list(env["UPLOADERFLAGS"])  # noqa: F821
    if "--after" in flags:
        flags[flags.index("--after") + 1] = after
    env.Replace(UPLOADERFLAGS=flags)  # noqa: F821
