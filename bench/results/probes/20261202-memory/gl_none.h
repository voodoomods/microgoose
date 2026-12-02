#include <stdint.h>
static int64_t gn_read(int64_t off) { return *(volatile unsigned char *)(uintptr_t)(0xF0000000u + (uint32_t)off); }
static void gn_write(int64_t off) { *(volatile unsigned char *)(uintptr_t)(0xF0000000u + (uint32_t)off) = 1; }
