// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of loops_costs.goose: the suite's heapsort and matmul_f32 in
   C, as bench/c/bench.c has them, and with one of Goose's ingredients added
   at a time, each on C arrays of its own.

   heapsort:
     1 c_ref         as bench/c: int indexes
     2 c_i64         int64_t indexes, computed as Goose computes i64, and
                       nothing else
     3 c_i32_idx     int indexes, with the two bounds checks Goose keeps
                       (bench.goose line 100)
     4 c_i64_idx     2 and 3 together: int64_t indexes, the same two bounds
                       checks, made as Goose's GS_IDX makes them
   matmul_f32:
     1 c_ref_fma     as bench/c builds it: GCC's default fp-contract=fast
                       fuses each multiply and add, with one rounding
                       (written out with fmaf, as the H7's GCC 7.2 doesn't
                       take fp-contract from a function's attribute)
     2 c_ref         the same, each * and + rounded on its own, as Goose's
                       C must be (it is compiled under
                       `#pragma GCC optimize("fp-contract=off")`)
     3 c_i32_b8      2 in the "sum terms in blocks of 8" shape Goose emits
                       (implementation.md section 6.12)
     4 c_i64_b8      3 with int64_t counters, as Goose's i64
     5 c_i64         2 with int64_t counters: 4 one term at a time

   The bounds checks fail into the runtime's gs_idxfail, as Goose's do.
   Goose's release C (GS_DEBUG 0, as MicroGoose builds it) has no overflow
   checks: its i64 arithmetic wraps, through uint64_t (LC_ADD64, LC_MUL64,
   as its gs_add_i64 and gs_mul_i64), and its loop counters count up with
   ++. The int64_t variants here do the same. */
#include <stdint.h>

#define LC_N 2048
#define LC_M 32
#define LC_F __FILE__

static int32_t lc_A[LC_N];
static float lc_MA[LC_M * LC_M], lc_MB[LC_M * LC_M], lc_MC[LC_M * LC_M];
typedef float lc_f32 __attribute__((aligned(1)));   /* as Goose's gs_f32 */

#define LC_IDX32(i, n, l) \
    ((uint32_t)(i) < (uint32_t)(n) ? (i) \
                                   : (gs_idxfail((int64_t)(i), (n), LC_F, (l)), 0))
#define LC_IDX64(i, n, l) \
    ((uint64_t)(i) < (uint64_t)(n) ? (i) \
                                   : (gs_idxfail((int64_t)(i), (n), LC_F, (l)), (int64_t)0))

#define LC_ADD64(a, b) ((int64_t)((uint64_t)(a) + (uint64_t)(b)))
#define LC_MUL64(a, b) ((int64_t)((uint64_t)(a) * (uint64_t)(b)))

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
        int64_t child = LC_ADD64(LC_MUL64(2, root), 1);
        if (child > end) break;
        int64_t sw = root;
        if (lc_A[sw] < lc_A[child]) sw = child;
        if (LC_ADD64(child, 1) <= end && lc_A[sw] < lc_A[LC_ADD64(child, 1)])
            sw = LC_ADD64(child, 1);
        if (sw == root) break;
        int32_t t = lc_A[root];
        lc_A[root] = lc_A[sw];
        lc_A[sw] = t;
        root = sw;
    }
}
static void h2(void) {
    int64_t n = LC_N;
    for (int64_t start = (n - 2) / 2; start >= 0; start = LC_ADD64(start, -1))
        h2_sift(start, LC_ADD64(n, -1));
    for (int64_t end = LC_ADD64(n, -1); end > 0;) {
        int32_t t = lc_A[end];
        lc_A[end] = lc_A[0];
        lc_A[0] = t;
        end = LC_ADD64(end, -1);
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

/* 4 c_i64_idx */
static void h4_sift(int64_t start, int64_t end) {
    int64_t root = start;
    for (;;) {
        int64_t child = LC_ADD64(LC_MUL64(2, root), 1);
        if (child > end) break;
        int64_t sw = root;
        if (lc_A[LC_IDX64(sw, LC_N, 100)] < lc_A[LC_IDX64(child, LC_N, 100)]) sw = child;
        if (LC_ADD64(child, 1) <= end && lc_A[sw] < lc_A[LC_ADD64(child, 1)])
            sw = LC_ADD64(child, 1);
        if (sw == root) break;
        int32_t t = lc_A[root];
        lc_A[root] = lc_A[sw];
        lc_A[sw] = t;
        root = sw;
    }
}
static void h4(void) {
    int64_t n = LC_N;
    for (int64_t start = (n - 2) / 2; start >= 0; start = LC_ADD64(start, -1))
        h4_sift(start, LC_ADD64(n, -1));
    for (int64_t end = LC_ADD64(n, -1); end > 0;) {
        int32_t t = lc_A[end];
        lc_A[end] = lc_A[0];
        lc_A[0] = t;
        end = LC_ADD64(end, -1);
        h4_sift(0, end);
    }
}

static void lc_heap(int64_t v) {
    switch (v) {
    case 1: h1(); break;
    case 2: h2(); break;
    case 3: h3(); break;
    case 4: h4(); break;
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
            int n = LC_M;
            k = 0;
            while (n - k >= 8) {
                lc_f32 t[8];
                for (int u = 0; u < 8; u++, k++) t[u] = lc_MA[i * LC_M + k] * lc_MB[k * LC_M + j];
                for (int u = 0; u < 8; u++) s = s + t[u];
            }
            for (; k < n; k++) s = s + lc_MA[i * LC_M + k] * lc_MB[k * LC_M + j];
            lc_MC[i * LC_M + j] = s;
        }
}
/* 4 c_i64_b8 */
static void m4(void) {
    int64_t k;
    for (int64_t i = 0; i < LC_M; i++)
        for (int64_t j = 0; j < LC_M; j++) {
            float s = 0.0f;
            int64_t n = LC_M;
            k = 0;
            while (n - k >= 8) {
                lc_f32 t[8];
                for (int64_t u = 0; u < 8; u++, k++)
                    t[u] = lc_MA[LC_ADD64(LC_MUL64(i, LC_M), k)] * lc_MB[LC_ADD64(LC_MUL64(k, LC_M), j)];
                for (int64_t u = 0; u < 8; u++) s = s + t[u];
            }
            for (; k < n; k++)
                s = s + lc_MA[LC_ADD64(LC_MUL64(i, LC_M), k)] * lc_MB[LC_ADD64(LC_MUL64(k, LC_M), j)];
            lc_MC[LC_ADD64(LC_MUL64(i, LC_M), j)] = s;
        }
}
/* 5 c_i64 */
static void m5(void) {
    for (int64_t i = 0; i < LC_M; i++)
        for (int64_t j = 0; j < LC_M; j++) {
            float s = 0.0f;
            for (int64_t k = 0; k < LC_M; k++)
                s = s + lc_MA[LC_ADD64(LC_MUL64(i, LC_M), k)] * lc_MB[LC_ADD64(LC_MUL64(k, LC_M), j)];
            lc_MC[LC_ADD64(LC_MUL64(i, LC_M), j)] = s;
        }
}

static void lc_mat(int64_t v) {
    switch (v) {
    case 1: m1(); break;
    case 2: m2(); break;
    case 3: m3(); break;
    case 4: m4(); break;
    case 5: m5(); break;
    }
}
