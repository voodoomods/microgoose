// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of realloc_copy.goose: what realloc copies when it moves a
   block to grow it. It should copy what the old block holds, and read
   nothing past its end: the next block can begin with an MPU guard, as a
   worker's stack does on the H7. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Grows a small block that has another just after it, to a size that
   reaches past the other, then looks in the new block for the other's
   bytes. 0: the old block's bytes came across and the other's didn't;
   1: the other's came across too, so realloc read past the old block's
   end; -1: the old block's bytes didn't come across; -2: no two blocks
   came close enough together to tell. */
static int32_t realloc_check(void) {
    enum { OLD = 8, NEXT = 32, NEW = 128, TRIES = 8 };
    static const uint8_t old_bytes[OLD] = {1, 2, 3, 4, 5, 6, 7, 8};
    void *held[2 * TRIES] = {0};
    int32_t r = -2;
    for (int t = 0; t < TRIES && r == -2; t++) {
        /* Pairs that aren't close stay held, so the next pair can't take
           the gaps they left. */
        uint8_t *a = held[2 * t] = malloc(OLD);
        uint8_t *b = held[2 * t + 1] = malloc(NEXT);
        if (!a || !b) break;
        intptr_t gap = b - a;
        if (gap <= 0 || gap + NEXT > NEW) continue;
        memcpy(a, old_bytes, OLD);
        for (int i = 0; i < NEXT; i++) b[i] = (uint8_t)(0xA5 ^ (i * 29));
        uint8_t *c = realloc(a, NEW);
        if (!c) break;
        held[2 * t] = c;
        r = memcmp(c, old_bytes, OLD) ? -1 : memcmp(c + gap, b, NEXT) == 0 ? 1 : 0;
    }
    for (int i = 0; i < 2 * TRIES; i++) free(held[i]);
    return r;
}
