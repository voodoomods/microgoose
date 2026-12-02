"""memprobe.py <worktree>: apply the memory probe to the ESP32 port (an
experiment, never committed to the port). It fills each data stack with a
pattern when it is reserved, and at release (or at the program's end)
finds how far the stack was written. It also records each reservation,
release, refusal and globals copy with the internal heap's free bytes and
largest block, and each thread's native stack low-water mark. Everything
is kept in RAM and printed when the program ends, so a worker never
prints (which would use its native stack)."""
import io
import sys

W = sys.argv[1].rstrip('/') + '/'


def edit(path, pairs):
    s = io.open(W + path, encoding='utf-8', newline='').read()
    crlf = '\r\n' in s
    s = s.replace('\r\n', '\n')
    for a, b in pairs:
        assert s.count(a) == 1, (path, s.count(a), a[:70])
        s = s.replace(a, b)
    if crlf:
        s = s.replace('\n', '\r\n')
    io.open(W + path, 'w', encoding='utf-8', newline='').write(s)
    print('edited', path)


PROBE = r'''
/* ---- memory probe (experiment) ------------------------------------------- */
#define MP_FILL 0xC3u
#define MP_FIRST 60
#define MP_LAST 100
typedef struct {
    char kind;              /* M map, U unmap, G globals, R refused, W waited */
    void *p, *task;
    uint32_t size, a, free, largest;
} mp_ev_t;
static mp_ev_t mp_first[MP_FIRST], mp_last[MP_LAST];
static unsigned mp_n;
static uint32_t mp_maps, mp_unmaps, mp_globals, mp_refused;
static uint32_t mp_wused_max, mp_wused_min = 0xffffffffu, mp_wnative_min = 0xffffffffu;
static uint32_t mp_gbytes_max;
extern void *mg_probe_main_task;

static void mp_note(char kind, void *p, uint32_t size, uint32_t a) {
    mp_ev_t e = { kind, p, xTaskGetCurrentTaskHandle(), size, a,
                  (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                  (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) };
    taskENTER_CRITICAL(&s_lock);
    if (mp_n < MP_FIRST) mp_first[mp_n] = e;
    mp_last[mp_n % MP_LAST] = e;
    mp_n++;
    taskEXIT_CRITICAL(&s_lock);
}

static uint32_t mp_used(const uint8_t *base, size_t usable) {
    size_t n = usable;
    while (n && base[n - 1] == MP_FILL) n--;
    return (uint32_t)n;
}

static void mp_print(const mp_ev_t *e, unsigned i) {
    printf("#mem ev %u %c p=%p size=%u a=%u free=%u largest=%u task=%s\n", i, e->kind, e->p,
           (unsigned)e->size, (unsigned)e->a, (unsigned)e->free, (unsigned)e->largest,
           e->task == mg_probe_main_task ? "main" : "worker");
}

void mg_probe_report(void) {
    printf("#mem events=%u maps=%u unmaps=%u globals=%u refused=%u\n", mp_n, (unsigned)mp_maps,
           (unsigned)mp_unmaps, (unsigned)mp_globals, (unsigned)mp_refused);
    printf("#mem worker data stacks used: %u to %u bytes\n",
           (unsigned)(mp_wused_min == 0xffffffffu ? 0 : mp_wused_min), (unsigned)mp_wused_max);
    printf("#mem worker native stack: least left %u bytes\n",
           (unsigned)(mp_wnative_min == 0xffffffffu ? 0 : mp_wnative_min));
    printf("#mem largest globals copy %u bytes\n", (unsigned)mp_gbytes_max);
    printf("#mem main native stack: least left %u bytes\n",
           (unsigned)uxTaskGetStackHighWaterMark(mg_probe_main_task));
    for (int i = 0; i < s_nguards; i++)
        printf("#mem live stack %d p=%p usable=%u used=%u pool=%d\n", i, s_guards[i].base,
               (unsigned)s_guards[i].usable,
               (unsigned)mp_used(s_guards[i].base, s_guards[i].usable), in_pool(s_guards[i].base));
    printf("#mem internal free=%u largest=%u lowest-ever=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    unsigned first = mp_n < MP_FIRST ? mp_n : MP_FIRST;
    for (unsigned i = 0; i < first; i++) mp_print(&mp_first[i], i);
    if (mp_n > MP_FIRST) {
        unsigned from = mp_n > MP_LAST ? mp_n - MP_LAST : 0;
        if (from < MP_FIRST) from = MP_FIRST;
        for (unsigned i = from; i < mp_n; i++) mp_print(&mp_last[i % MP_LAST], i);
    }
}
'''

edit('components/microgoose/mg_compat.c', [
    # the helpers, after in_pool (they use it)
    ('''static uint8_t *mg_alloc_internal(size_t want) {
''', PROBE + '''
static uint8_t *mg_alloc_internal(size_t want) {
'''),
    # a worker's globals
    ('''        void *p = heap_caps_calloc(1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p) return p;
    }
#endif
    return calloc(1, n);
''', '''        void *p = heap_caps_calloc(1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p) { mp_globals++; if (n > mp_gbytes_max) mp_gbytes_max = n; mp_note('G', p, n, 1); return p; }
    }
#endif
    void *q = calloc(1, n);
    mp_globals++; if (n > mp_gbytes_max) mp_gbytes_max = n;
    mp_note('G', q, n, 0);
    return q;
'''),
    # waits
    ('''    s_stack_waits++;
    for (int i = 0; i < MG_REFUSE_RETRIES && !p; i++) {
''', '''    s_stack_waits++;
    mp_note('W', NULL, want, 0);
    for (int i = 0; i < MG_REFUSE_RETRIES && !p; i++) {
'''),
    # reservations and refusals
    ('''    uint8_t *p = mg_alloc(want);
    if (!p) { errno = ENOMEM; return MAP_FAILED; }
''', '''    uint8_t *p = mg_alloc(want);
    if (!p) { mp_refused++; mp_note('R', NULL, want, 0); errno = ENOMEM; return MAP_FAILED; }
    memset(p, MP_FILL, want - MG_GUARD_BYTES);
    mp_maps++;
    mp_note('M', p, want, (uint32_t)in_pool(p));
'''),
    # releases
    ('''    if (!in_pool(addr)) heap_caps_free(addr);   /* pool regions live as long as the program */
''', '''    if (g) {
        uint32_t used = mp_used(copy.base, copy.usable);
        uint32_t left = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
        if (xTaskGetCurrentTaskHandle() != mg_probe_main_task) {
            if (used > mp_wused_max) mp_wused_max = used;
            if (used < mp_wused_min) mp_wused_min = used;
            if (left < mp_wnative_min) mp_wnative_min = left;
        }
        mp_unmaps++;
        mp_note('U', addr, used, left);
    }
    if (!in_pool(addr)) heap_caps_free(addr);   /* pool regions live as long as the program */
'''),
])

edit('components/microgoose/mg_main.c', [
    ('''static TaskHandle_t s_task;
''', '''static TaskHandle_t s_task;
void *mg_probe_main_task;
void mg_probe_report(void);
'''),
    ('''    mg_check_guards();
    printf("\\n[microgoose] program exited with code %d (free heap %u", code,
''', '''    mg_check_guards();
    mg_probe_report();
    printf("\\n[microgoose] program exited with code %d (free heap %u", code,
'''),
    ('''    int code = goose_main(1, argv);
''', '''    mg_probe_main_task = xTaskGetCurrentTaskHandle();
    int code = goose_main(1, argv);
'''),
])
