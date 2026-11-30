// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of fpu_registers.goose: whether setjmp and longjmp keep the
   FPU's callee-saved registers d8-d15. Hard-float code keeps values in
   them across calls, and a contained worker's abort returns to the runtime
   through this pair. On the H7 the pair is the port's own (mg_baremetal.h);
   the toolchain's newlib saves only the core registers. */
#include <setjmp.h>
#include <string.h>

/* 0 when all of d8-d15 came back and setjmp returned 1 for longjmp(env, 0);
   otherwise bit k is set for each d(8+k) that changed, and bit 8 for a wrong
   return value. -1 on a build without hardware floating-point registers. */
static int32_t fpu_jump_check(void) {
#if defined(__arm__) && defined(__ARM_FP) && !defined(__SOFTFP__)
    static const double want[8] = {1.25, -2.5, 3.75, 1e300, -1e-300, 0.1, 6.0, 7.5};
    static double got[8];
    static jmp_buf env;
    /* Nothing between these statements uses floating point, so the compiler
       leaves d8-d15 alone; the clobbers make it save the caller's copies. */
    __asm volatile("vldmia %0, {d8-d15}" : : "r"(want)
                   : "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15", "memory");
    int r = setjmp(env);
    if (r == 0) {
        __asm volatile("vmov.f64 d8, #-1.0\n\tvmov.f64 d9, #-1.0\n\t"
                       "vmov.f64 d10, #-1.0\n\tvmov.f64 d11, #-1.0\n\t"
                       "vmov.f64 d12, #-1.0\n\tvmov.f64 d13, #-1.0\n\t"
                       "vmov.f64 d14, #-1.0\n\tvmov.f64 d15, #-1.0"
                       : : : "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15");
        longjmp(env, 0);
    }
    __asm volatile("vstmia %0, {d8-d15}" : : "r"(got) : "memory");
    int32_t lost = r == 1 ? 0 : 1 << 8;
    for (int k = 0; k < 8; k++)
        if (memcmp(&got[k], &want[k], sizeof got[k]) != 0) lost |= 1 << k;
    return lost;
#else
    return -1;
#endif
}
