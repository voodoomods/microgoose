// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 voodoomods
/* MicroGoose bare-metal: no filesystem. opendir fails with ENOSYS. */
#pragma once
#include <sys/types.h>
struct dirent { ino_t d_ino; unsigned char d_type; char d_name[256]; };
typedef struct mg_dir DIR;
#define DT_UNKNOWN 0
#define DT_REG 8
#define DT_DIR 4
DIR *opendir(const char *name);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);
