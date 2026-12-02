"""EXPERIMENT ONLY. exp_globals.py <worktree> <pad_bytes>

Counts where each worker's copy of the globals went (internal RAM or
PSRAM, and why), and prints the counts each time the program reads the
free heap (the suite does after every benchmark), as a "[mgg]" line.
The four counters take 16 bytes of static RAM; <pad_bytes> more are
taken by an array that is never used, to move the start of the heap.
"""
import sys
W, PAD = sys.argv[1], int(sys.argv[2])

def load(p):
    return open(W + '/' + p, newline='').read()

def save(p, s):
    open(W + '/' + p, 'w', newline='').write(s)

def rep(s, a, b):
    assert s.count(a) == 1, (s.count(a), a[:60])
    return s.replace(a, b)

p = 'components/microgoose/mg_compat.c'
s = load(p)
crlf = '\r\n' in s
if crlf:
    s = s.replace('\r\n', '\n')
pad = ''
padref = '0'
if PAD > 0:
    pad = 'static volatile char s_xg_pad[%d];\n' % PAD
    padref = '(unsigned)sizeof s_xg_pad + s_xg_pad[0]'
s = rep(s, '''void *mg_globals_alloc(size_t n) {
#if CONFIG_SPIRAM && !CONFIG_MICROGOOSE_STACKS_IN_PSRAM
    if (s_has_psram < 0) s_has_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
    if (s_has_psram &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= n + MG_INTERNAL_KEEP) {
        void *p = heap_caps_calloc(1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p) return p;
    }
#endif
    return calloc(1, n);
}
''', '''/* EXPERIMENT ONLY: where each worker's globals went. */
#include "esp_memory_utils.h"
static unsigned s_xg_int, s_xg_ext, s_xg_refused, s_xg_nofit;
''' + pad + '''void mg_globals_dump(void) {
    printf("[mgg] internal %u psram %u rule_refused %u internal_calloc_failed %u pad %u\\n",
           s_xg_int, s_xg_ext, s_xg_refused, s_xg_nofit, ''' + padref + ''');
}

void *mg_globals_alloc(size_t n) {
#if CONFIG_SPIRAM && !CONFIG_MICROGOOSE_STACKS_IN_PSRAM
    if (s_has_psram < 0) s_has_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
    if (s_has_psram) {
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= n + MG_INTERNAL_KEEP) {
            void *p = heap_caps_calloc(1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (p) { __atomic_fetch_add(&s_xg_int, 1, __ATOMIC_RELAXED); return p; }
            __atomic_fetch_add(&s_xg_nofit, 1, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&s_xg_refused, 1, __ATOMIC_RELAXED);
        }
    }
#endif
    void *q = calloc(1, n);
    if (q && esp_ptr_external_ram(q)) __atomic_fetch_add(&s_xg_ext, 1, __ATOMIC_RELAXED);
    return q;
}
''')
if crlf:
    s = s.replace('\n', '\r\n')
save(p, s)

p = 'components/microgoose/mg_hal.c'
s = load(p)
crlf = '\r\n' in s
if crlf:
    s = s.replace('\r\n', '\n')
s = rep(s, '''int32_t mg_free_heap(void) { return (int32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT); }''',
        '''int32_t mg_free_heap(void) {   /* EXPERIMENT ONLY: the dump */
    extern void mg_globals_dump(void);
    mg_globals_dump();
    return (int32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
}''')
if crlf:
    s = s.replace('\n', '\r\n')
save(p, s)
print('ok', W, PAD)
