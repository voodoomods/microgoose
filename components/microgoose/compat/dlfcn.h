// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: no dynamic loading on a microcontroller. `extern "lib" {}`
   blocks fail at start-up with the runtime's usual error. */
#pragma once
#define RTLD_LAZY 1
#define RTLD_NOW  2
#define RTLD_LOCAL 0
#define RTLD_GLOBAL 0x100
void *dlopen(const char *file, int mode);
void *dlsym(void *handle, const char *name);
int dlclose(void *handle);
char *dlerror(void);
