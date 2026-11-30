# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""PlatformIO extra script: recompiles the objects that get a header with
-include (compat/mg_prefix.h, from components/microgoose/CMakeLists.txt) when
that header changes, or a header it includes (compat/mg_fs.h, ...).

Under PlatformIO, ESP-IDF's CMake only configures. PlatformIO's espidf.py
reads each component's flags from CMake's code model and compiles its sources
with SCons, which learns a source's headers from its #include lines and never
sees -include. Ninja and GCC's depfiles, which would, aren't used. An edit to
mg_prefix.h used to compile nothing and link the objects from before it.

The flag is a PUBLIC option of the microgoose component, so its objects and
firmware/src's have it. ESP-IDF's own components are compiled without it and
are left alone.
"""
from SCons.Script import CScanner


def program_objects(env):
    """The objects espidf.py builds for the program: firmware/src's, in
    PIOBUILDFILES, and each component's, in the libraries in LIBS."""
    for node in env.Flatten([env.get("PIOBUILDFILES", []), env.get("LIBS", [])]):
        if isinstance(node, str):   # a library the linker finds by name
            continue
        if node.has_builder() and node.get_suffix() == env.subst("$LIBSUFFIX"):
            yield from node.sources
        else:
            yield node


def forced_headers(objenv):
    """The headers an object's environment gives with -include. SCons's
    ParseFlags keeps "-include name" as the pair ("-include", File)."""
    return [objenv.File(f[1]) for f in objenv.get("CCFLAGS", [])
            if isinstance(f, tuple) and len(f) == 2 and f[0] == "-include"]


def with_included(headers, objenv, found):
    """The headers and every header they include that SCons finds on the
    object's include path, as it follows a source's own #includes."""
    path = CScanner.path(objenv)
    key = (tuple(headers), path)
    if key not in found:
        result, todo = [], list(headers)
        while todo:
            h = todo.pop()
            if h not in result:
                result.append(h)
                todo.extend(CScanner(h, objenv, path))
        found[key] = result
    return found[key]


def depend_on_forced_headers(env):
    found = {}
    for obj in program_objects(env):
        if not obj.has_builder():
            continue
        objenv = obj.get_build_env()
        headers = forced_headers(objenv)
        if headers:
            env.Depends(obj, with_included(headers, objenv, found))


Import("env")  # noqa: F821 (SCons provides Import and env)
depend_on_forced_headers(env)  # noqa: F821
