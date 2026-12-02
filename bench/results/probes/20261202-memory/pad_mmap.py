"""pad_mmap.py <worktree> <n>: n nops at the top of the ESP32 port's mmap()
(an experiment: it moves the code after it and changes nothing else)."""
import io
import sys

p = sys.argv[1].rstrip('/') + '/components/microgoose/mg_compat.c'
n = int(sys.argv[2])
s = io.open(p, encoding='utf-8', newline='').read()
crlf = '\r\n' in s
s = s.replace('\r\n', '\n')
a = '''void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)addr; (void)prot; (void)fd; (void)off;
'''
assert s.count(a) == 1
s = s.replace(a, a + '    __asm__ volatile("' + 'nop\\n' * n + '");\n')
if crlf:
    s = s.replace('\n', '\r\n')
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('padded mmap with', n, 'nops')
