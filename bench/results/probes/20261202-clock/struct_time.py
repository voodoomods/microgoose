# struct_time.py <mg_h7.c> call|inline: EXPERIMENT. Makes the H7 port's
# micros() take the time from time_now() in a struct, as the change's first
# version did, through a function that is called (`call`) or always inline
# (`inline`). The port is built with -fno-tree-sra, which keeps the struct
# in memory.
import sys
p, how = sys.argv[1], sys.argv[2]
s = open(p, 'rb').read().decode()
nl = '\r\n' if '\r\n' in s else '\n'
a = ("static int64_t now_us(void) {\n"
     "    uint32_t sec, usec;\n"
     "    (void)time_now(&sec, &usec);\n"
     "    return (int64_t)((uint64_t)sec * 1000000u + usec);\n"
     "}\n").replace('\n', nl)
attr = {'call': '__attribute__((noinline))', 'inline': 'inline __attribute__((always_inline))'}[how]
b = ("typedef struct { uint32_t sec, usec, cyc; } mg_time;\n"
     f"static {attr} mg_time time_struct(void) {{\n"
     "    mg_time t;\n"
     "    t.cyc = time_now(&t.sec, &t.usec);\n"
     "    return t;\n"
     "}\n"
     "static int64_t now_us(void) {\n"
     "    mg_time t = time_struct();\n"
     "    return (int64_t)((uint64_t)t.sec * 1000000u + t.usec);\n"
     "}\n").replace('\n', nl)
assert s.count(a) == 1
open(p, 'wb').write(s.replace(a, b).encode())
