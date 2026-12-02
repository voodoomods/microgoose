// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* low_heap.goose's view of the heap: the largest block a native stack or a
   data stack could take, and what the port leaves free on this board. */
#include <stdint.h>
#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"

static int64_t lh_largest(void) {
    return (int64_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

/* MG_INTERNAL_FLOOR (mg_compat.c) where there's no PSRAM; MG_INTERNAL_KEEP
   where there is, though a stack then spills to PSRAM and isn't refused. */
static int64_t lh_floor(void) {
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0 ? 64 * 1024 : 8 * 1024;
}
#else
#include <malloc.h>

static int64_t lh_largest(void) {
    struct mallinfo m = mallinfo();
    return (int64_t)m.fordblks;
}

static int64_t lh_floor(void) { return 8 * 1024; }
#endif
