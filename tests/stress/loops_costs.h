// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of loops_costs.goose: the suite's heapsort and matmul_f32 in
   C, as bench/c/bench.c has them, and with Goose's ingredients in, each on
   C arrays of its own.

   heapsort:
     1 c_ref         as bench/c: int indexes
     2 c_i64         int64_t indexes, as Goose's i64, and nothing else
     3 c_i32_idx     int indexes, with the two bounds checks Goose keeps
                       (bench.goose line 100)
   matmul_f32:
     1 c_ref_fma     as bench/c builds it: GCC's default fp-contract=fast
                       fuses each multiply and add, with one rounding
                       (written out with fmaf, as the H7's GCC 7.2 doesn't
                       take fp-contract from a function's attribute)
     2 c_ref         the same, each * and + rounded on its own, as Goose's
                       C must be (it is compiled under
                       `#pragma GCC optimize("fp-contract=off")`)
     3 c_i32_b8      int counters, in the "sum terms in blocks of 8" shape
                       Goose emits (implementation.md section 6.12)
     4 c_i64_ovf_b8  Goose's C for the loop: int64_t counters, its
                       overflow-checked index arithmetic, blocks of 8
     5 c_i64_ovf     4 with the terms added one at a time, as MicroGoose's
                       plain_sums makes of it

   The checks are Goose's own, copied from its C (gs_add_i64, gs_mul_i64,
   GS_IDX), and fail into the runtime's gs_ovf and gs_idxfail as Goose's
   do. They are inline, as GCC makes Goose's. */
#include <stdint.h>

#define LC_N 2048
#define LC_M 32
#define LC_F __FILE__
#define LC_INLINE static inline __attribute__((always_inline))

static int32_t lc_A[LC_N];
static float lc_MA[LC_M * LC_M], lc_MB[LC_M * LC_M], lc_MC[LC_M * LC_M];
typedef float lc_f32 __attribute__((aligned(1)));   /* as Goose's gs_f32 */

LC_INLINE int64_t lc_add_i64(int64_t a, int64_t b, const char *file, int line) {
    int64_t r = (int64_t)((uint64_t)a + (uint64_t)b);
    if (((a ^ r) & (b ^ r)) < 0) gs_ovf(a, "+", b, "i64", file, line);
    return r;
}
LC_INLINE int64_t lc_mul_i64(int64_t a, int64_t b, const char *file, int line) {
    int64_t r = (int64_t)((uint64_t)a * (uint64_t)b);
    if (a && b &&
        ((a == -1 && b == INT64_MIN) || (b == -1 && a == INT64_MIN) || r / b != a))
        gs_ovf(a, "*", b, "i64", file, line);
    return r;
}
#define LC_IDX32(i, n, l) \
    ((uint32_t)(i) < (uint32_t)(n) ? (i) \
                                   : (gs_idxfail((int64_t)(i), (n), LC_F, (l)), 0))

static inline uint32_t lc_lcg(uint32_t s) { return s * 1103515245u + 12345u; }

static void lc_heap_fill(void) {
    uint32_t s = 2;
    for (int i = 0; i < LC_N; i++) { s = lc_lcg(s); lc_A[i] = (int32_t)(s >> 1); }
}

/* A hash of the sorted array, or 0 if it isn't sorted (bench.c's sort_check). */
static int64_t lc_heap_check(void) {
    uint32_t h = 0;
    for (int i = 0; i < LC_N; i++) {
        if (i > 0 && lc_A[i - 1] > lc_A[i]) return 0;
        h = h * 31 + (uint32_t)lc_A[i];
    }
    return h;
}

/* 1 c_ref */
static void h1_sift(int start, int end) {
    int root = start;
    for (;;) {
        int child = 2 * root + 1;
        if (child > end) break;
        int sw = root;
        if (lc_A[sw] < lc_A[child]) sw = child;
        if (child + 1 <= end && lc_A[sw] < lc_A[child + 1]) sw = child + 1;
        if (sw == root) break;
        int32_t t = lc_A[root];
        lc_A[root] = lc_A[sw];
        lc_A[sw] = t;
        root = sw;
    }
}
static void h1(void) {
    int n = LC_N;
    for (int start = (n - 2) / 2; start >= 0; start--) h1_sift(start, n - 1);
    for (int end = n - 1; end > 0;) {
        int32_t t = lc_A[end];
        lc_A[end] = lc_A[0];
        lc_A[0] = t;
        end--;
        h1_sift(0, end);
    }
}

/* 2 c_i64 */
static void h2_sift(int64_t start, int64_t end) {
    int64_t root = start;
    for (;;) {
        int64_t child = 2 * root + 1;
        if (child > end) break;
        int64_t sw = root;
        if (lc_A[sw] < lc_A[child]) sw = child;
        if (child + 1 <= end && lc_A[sw] < lc_A[child + 1]) sw = child + 1;
        if (sw == root) break;
        int32_t t = lc_A[root];
        lc_A[root] = lc_A[sw];
        lc_A[sw] = t;
        root = sw;
    }
}
static void h2(void) {
    int64_t n = LC_N;
    for (int64_t start = (n - 2) / 2; start >= 0; start--) h2_sift(start, n - 1);
    for (int64_t end = n - 1; end > 0;) {
        int32_t t = lc_A[end];
        lc_A[end] = lc_A[0];
        lc_A[0] = t;
        end--;
        h2_sift(0, end);
    }
}

/* 3 c_i32_idx */
static void h3_sift(int start, int end) {
    int root = start;
    for (;;) {
        int child = 2 * root + 1;
        if (child > end) break;
        int sw = root;
        if (lc_A[LC_IDX32(sw, LC_N, 100)] < lc_A[LC_IDX32(child, LC_N, 100)]) sw = child;
        if (child + 1 <= end && lc_A[sw] < lc_A[child + 1]) sw = child + 1;
        if (sw == root) break;
        int32_t t = lc_A[root];
        lc_A[root] = lc_A[sw];
        lc_A[sw] = t;
        root = sw;
    }
}
static void h3(void) {
    int n = LC_N;
    for (int start = (n - 2) / 2; start >= 0; start--) h3_sift(start, n - 1);
    for (int end = n - 1; end > 0;) {
        int32_t t = lc_A[end];
        lc_A[end] = lc_A[0];
        lc_A[0] = t;
        end--;
        h3_sift(0, end);
    }
}

static void lc_heap(int64_t v) {
    switch (v) {
    case 1: h1(); break;
    case 2: h2(); break;
    case 3: h3(); break;
    }
}

/* ---- matmul_f32 ---- */
static void lc_mat_fill(void) {
    for (int i = 0; i < LC_M; i++)
        for (int j = 0; j < LC_M; j++) {
            lc_MA[i * LC_M + j] = (float)((i * j) % 7 - 3) * 0.25f;
            lc_MB[i * LC_M + j] = (float)((i + j) % 5 - 2) * 0.5f;
        }
}
static int64_t lc_mat_check(void) {
    double s = 0.0;
    for (int i = 0; i < LC_M * LC_M; i++) s += lc_MC[i];
    return (int64_t)(s * 4.0);
}

/* 1 c_ref_fma */
static void m1(void) {
    for (int i = 0; i < LC_M; i++)
        for (int j = 0; j < LC_M; j++) {
            float s = 0.0f;
            for (int k = 0; k < LC_M; k++)
                s = __builtin_fmaf(lc_MA[i * LC_M + k], lc_MB[k * LC_M + j], s);
            lc_MC[i * LC_M + j] = s;
        }
}
/* 2 c_ref */
static void m2(void) {
    for (int i = 0; i < LC_M; i++)
        for (int j = 0; j < LC_M; j++) {
            float s = 0.0f;
            for (int k = 0; k < LC_M; k++) s += lc_MA[i * LC_M + k] * lc_MB[k * LC_M + j];
            lc_MC[i * LC_M + j] = s;
        }
}
/* 3 c_i32_b8 */
static void m3(void) {
    int k;
    for (int i = 0; i < LC_M; i++)
        for (int j = 0; j < LC_M; j++) {
            float s = 0.0f;
            int n = 32;
            k = 0;
            while (n - k >= 8) {
                lc_f32 t[8];
                for (int u = 0; u < 8; u++, k++) t[u] = lc_MA[i * 32 + k] * lc_MB[k * 32 + j];
                for (int u = 0; u < 8; u++) s = s + t[u];
            }
            for (; k < n; k++) s = s + lc_MA[i * 32 + k] * lc_MB[k * 32 + j];
            lc_MC[i * 32 + j] = s;
        }
}
/* 4 c_i64_ovf_b8 (blocked) and 5 c_i64_ovf (not): Goose's C, names aside */
LC_INLINE void m45(int blocked) {
    int64_t k;
    for (int64_t i = 0; i < LC_M; i++)
        for (int64_t j = 0; j < LC_M; j++) {
            float s = 0.0f;
            int64_t n = 32;
            k = 0;
            while (blocked && n - k >= 8) {
                lc_f32 t[8];
                for (int64_t u = 0; u < 8; u++, k++) {
                    int64_t a = lc_add_i64(lc_mul_i64(i, 32, LC_F, 197), k, LC_F, 197);
                    int64_t b = lc_add_i64(lc_mul_i64(k, 32, LC_F, 197), j, LC_F, 197);
                    t[u] = lc_MA[a] * lc_MB[b];
                }
                for (int64_t u = 0; u < 8; u++) s = s + t[u];
            }
            for (; k < n; k++) {
                int64_t a = lc_add_i64(lc_mul_i64(i, 32, LC_F, 197), k, LC_F, 197);
                int64_t b = lc_add_i64(lc_mul_i64(k, 32, LC_F, 197), j, LC_F, 197);
                s = s + lc_MA[a] * lc_MB[b];
            }
            lc_MC[lc_add_i64(lc_mul_i64(i, 32, LC_F, 198), j, LC_F, 198)] = s;
        }
}
static void m4(void) { m45(1); }
static void m5(void) { m45(0); }

static void lc_mat(int64_t v) {
    switch (v) {
    case 1: m1(); break;
    case 2: m2(); break;
    case 3: m3(); break;
    case 4: m4(); break;
    case 5: m5(); break;
    }
}
