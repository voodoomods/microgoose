// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 voodoomods
/* MicroGoose: the slice of <sys/mman.h> the Goose runtime uses for its data
   stacks. There is no MMU over internal SRAM on the ESP32-S3, so "reserving"
   address space means allocating the usable part from the heap; the guard
   gap is emulated by mg_compat.c (canary + optional hardware watchpoint). */
#pragma once
#include <stddef.h>
#include <sys/types.h>

#define PROT_NONE  0x0
#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define PROT_EXEC  0x4
#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON      MAP_ANONYMOUS
#define MAP_NORESERVE 0x4000
#define MAP_FAILED ((void *)-1)
#define MADV_DONTNEED 4

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
int munmap(void *addr, size_t len);
int mprotect(void *addr, size_t len, int prot);
int madvise(void *addr, size_t len, int advice);
