# apply.py <worktree>: EXPERIMENT ONLY. Records, for each worker's globals,
# internal RAM free before the allocation and where they went (i internal,
# p PSRAM), and prints the record at the program's exit (@mgg lines), so
# the spawns being timed don't print.
import sys
wt = sys.argv[1]
def edit(path, pairs):
    s = open(path, 'rb').read().decode()
    nl = '\r\n' if '\r\n' in s else '\n'
    s = s.replace('\r\n', '\n')
    for a, b in pairs:
        assert s.count(a) == 1, (path, a)
        s = s.replace(a, b)
    open(path, 'wb').write(s.replace('\n', nl).encode())
edit(wt + '/components/microgoose/mg_compat.c', [(
r'''void *mg_globals_alloc(size_t n) {
#if CONFIG_SPIRAM && !CONFIG_MICROGOOSE_STACKS_IN_PSRAM
    if (s_has_psram < 0) s_has_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
    if (s_has_psram &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= n + MG_INTERNAL_KEEP) {
        void *p = heap_caps_calloc(1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p) return p;
    }
#endif
    return calloc(1, n);
}''',
r'''/* EXPERIMENT ONLY: each worker's globals, internal RAM free before and
   where they went; printed at exit (mg_globals_dump). */
#define MGG_N 512
static uint32_t s_mgg_free[MGG_N];
static uint8_t s_mgg_where[MGG_N];
static unsigned s_mgg_n;
void mg_globals_dump(void) {
    unsigned n = s_mgg_n < MGG_N ? s_mgg_n : MGG_N;
    printf("@mgg n %u keep %u\n", s_mgg_n, (unsigned)MG_INTERNAL_KEEP);
    for (unsigned i = 0; i < n; i += 8) {
        printf("@mgg %u:", i);
        for (unsigned j = i; j < n && j < i + 8; j++)
            printf(" %u%c", (unsigned)s_mgg_free[j], s_mgg_where[j] == 1 ? 'i' : 'p');
        printf("\n");
    }
}

void *mg_globals_alloc(size_t n) {
#if CONFIG_SPIRAM && !CONFIG_MICROGOOSE_STACKS_IN_PSRAM
    if (s_has_psram < 0) s_has_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
    size_t f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    unsigned k = __atomic_fetch_add(&s_mgg_n, 1, __ATOMIC_RELAXED);
    if (k < MGG_N) { s_mgg_free[k] = (uint32_t)f; s_mgg_where[k] = 2; }
    if (s_has_psram && f >= n + MG_INTERNAL_KEEP) {
        void *p = heap_caps_calloc(1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p) {
            if (k < MGG_N) s_mgg_where[k] = 1;
            return p;
        }
    }
#endif
    return calloc(1, n);
}''')])
edit(wt + '/components/microgoose/mg_main.c', [(
r'''    mg_check_guards();
    printf("\n[microgoose] program exited with code %d (free heap %u", code,''',
r'''    mg_check_guards();
    { extern void mg_globals_dump(void); mg_globals_dump(); }   /* EXPERIMENT ONLY */
    printf("\n[microgoose] program exited with code %d (free heap %u", code,''')])
print('applied to', wt)
