cmake_minimum_required(VERSION 3.16.0)
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Compile only the ESP-IDF components the firmware uses: what src/ and
# components/microgoose list in REQUIRES, and what those require in turn.
# Without this every ESP-IDF component is compiled and the linker drops the
# unused ones, so the firmware is the same and a clean build is shorter. A new
# #include of an ESP-IDF header needs its component in a REQUIRES list.
idf_build_set_property(MINIMAL_BUILD ON)
project(microgoose_app)
