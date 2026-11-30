# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""PlatformIO extra script: rebuilds the port's own objects (src/) when a
header that build_src_flags force-includes (-include mg_prefix.h,
mg_baremetal.h) changes, or a header that one of those includes. SCons learns
a source's headers from its #include lines and never sees -include, so an edit
to one of them used to leave the objects stale and link them as they were.
The ST HAL and FreeRTOS are compiled without these flags and are left alone."""
import os

from SCons.Script import CScanner


def forced_headers(projenv):
    """The -include headers, looked up as GCC does (the working directory,
    which is the project, then the include path), and every header they
    include that SCons can find, as it follows a source's own #includes."""
    path = CScanner.path(projenv)
    dirs = (projenv.Dir("$PROJECT_DIR"), *path)
    todo = []
    for flag in projenv.get("CCFLAGS", []):
        # PlatformIO keeps "-include name" as the pair ("-include", "name")
        if isinstance(flag, tuple) and flag[0] == "-include":
            node = projenv.FindFile(str(flag[1]), dirs)
            if node is not None:   # a missing one is GCC's error to report
                todo.append(node)
    headers = []
    while todo:
        h = todo.pop()
        if h not in headers:
            headers.append(h)
            todo.extend(CScanner(h, projenv, path))
    return headers


def depend_on_forced_headers(env, projenv):
    headers = forced_headers(projenv)
    if not headers:
        return
    src = os.path.join(projenv.Dir("$BUILD_SRC_DIR").abspath, "")
    for obj in env.Flatten(env.get("PIOBUILDFILES", [])):
        # the project's objects (the HAL's are in this list too, elsewhere)
        if obj.abspath.startswith(src):
            env.Depends(obj, headers)


Import("env", "projenv")  # noqa: F821 (PlatformIO defines them)
depend_on_forced_headers(env, projenv)  # noqa: F821
