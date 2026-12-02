# first_version.py <mg_h7.c> call|inline: EXPERIMENT. Puts back the first
# version of the H7 port's clock as it was written before the change was
# committed: time_now() returns the time in a struct, built from four
# separate statics while interrupts are masked. `call`: a plain static
# function; `inline`: always inline.
import sys
p, how = sys.argv[1], sys.argv[2]
s = open(p, 'rb').read().decode()
nl = '\r\n' if '\r\n' in s else '\n'
i0 = s.index("static struct { uint32_t last, cyc, usec, sec; } s_t;")
end = "    ts->tv_nsec = (long)(usec * 1000u + cyc * 1000u / (SystemCoreClock / 1000000u));" + nl + "    return 0;" + nl + "}" + nl
i1 = s.index(end, i0) + len(end)
attr = {'call': 'static', 'inline': 'static inline __attribute__((always_inline))'}[how]
new = f"""typedef struct {{ uint32_t sec, usec, cyc; }} mg_time;
static uint32_t s_t_last, s_t_cyc, s_t_usec, s_t_sec;
{attr} mg_time time_now(void) {{
    uint32_t per_us = SystemCoreClock / 1000000u;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t c = DWT->CYCCNT;
    uint32_t d = c - s_t_last + s_t_cyc;
    s_t_last = c;
    if (d >= per_us) {{
        uint32_t q = d / per_us;
        d -= q * per_us;
        s_t_usec += q;
        while (s_t_usec >= 1000000u) {{ s_t_usec -= 1000000u; s_t_sec++; }}
    }}
    s_t_cyc = d;
    mg_time t = {{ s_t_sec, s_t_usec, d }};
    __set_PRIMASK(primask);
    return t;
}}

/* The counter starts here, from 0 (main). */
static void time_start(void) {{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    s_t_last = s_t_cyc = s_t_usec = s_t_sec = 0;
    __set_PRIMASK(primask);
}}

static int64_t now_us(void) {{
    mg_time t = time_now();
    return (int64_t)((uint64_t)t.sec * 1000000u + t.usec);
}}

/* All the cycles counted, for waits shorter than a microsecond can say. */
static uint64_t cycles64(void) {{
    mg_time t = time_now();
    return ((uint64_t)t.sec * 1000000u + t.usec) * (SystemCoreClock / 1000000u) + t.cyc;
}}

int clock_gettime(clockid_t id, struct timespec *ts) {{
    (void)id;
    mg_time t = time_now();
    ts->tv_sec = (time_t)t.sec;
    ts->tv_nsec = (long)(t.usec * 1000u + t.cyc * 1000u / (SystemCoreClock / 1000000u));
    return 0;
}}
""".replace('\n', nl)
s = s[:i0] + new + s[i1:]
a = "    (void)now_us();" + nl
assert s.count(a) == 1
s = s.replace(a, "    (void)time_now();" + nl)
open(p, 'wb').write(s.encode())
