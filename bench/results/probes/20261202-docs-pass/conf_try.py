"""conf_try.py <worktree> <mode>: an experiment on tests/conformance.py for
the WROOM. mode "defaults": no smaller stacks for 03_strings and the two
thread samples, and 25_serialize not skipped but given 8 KB stacks."""
import io
import sys

p = sys.argv[1].rstrip('/') + '/tests/conformance.py'
s = io.open(p, encoding='utf-8', newline='').read()
crlf = '\r\n' in s
s = s.replace('\r\n', '\n')
a = '''    "esp32": {"03_strings": 8 * 1024, "23_mandelbrot_threads": 8 * 1024,
              "32_pool_worker_snapshots": 8 * 1024},
'''
b = '''        "25_serialize": "26 data stacks, one over 4 KB; 26 x 8 KB doesn't fit in 300 KB",
'''
assert s.count(a) == 1 and s.count(b) == 1
s = s.replace(a, '''    "esp32": {"25_serialize": 8 * 1024},
''').replace(b, '')
if crlf:
    s = s.replace('\n', '\r\n')
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('patched', p)
