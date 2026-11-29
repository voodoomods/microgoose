# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
# The FPU flags at link time too, so the hard-float newlib is linked.
Import("env")  # noqa: F821
env.Append(LINKFLAGS=["-mfpu=fpv5-d16", "-mfloat-abi=hard"])  # noqa: F821
