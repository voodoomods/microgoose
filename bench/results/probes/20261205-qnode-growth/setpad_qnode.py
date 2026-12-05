# setpad_qnode.py <mg_qnode.c> <bytes>: sets the experiment's padding at the
# end of mg_qnode_free's section to <bytes> zero bytes, for the ESP32s,
# adding the line if it isn't there; 0 removes it. The bytes are never run:
# they move the code after them, as section 5's setpad_esp.py did after
# sleep_on (bench/results/probes/20261201-pingpong).
import re, sys
p, n = sys.argv[1], int(sys.argv[2])
s = open(p, 'rb').read().decode()
nl = '\r\n' if '\r\n' in s else '\n'
pad = ('/* EXPERIMENT ONLY: ' + str(n) + ' bytes in mg_qnode_free\'s section, to move the code' + nl +
       '   after it without changing any code that runs. */' + nl +
       r'__asm__(".pushsection .text.mg_qnode_free,\"ax\",@progbits\n\t.space ' + str(n) +
       r'\n\t.popsection");' + nl + nl)
s = re.sub(r'/\* EXPERIMENT ONLY: .*?\.popsection"\);(\r?\n){2}', '', s, flags=re.S)
mark = 'void mg_qnode_get_stats(mg_qnode_stats *s) {'
assert s.count(mark) == 1
if n:
    s = s.replace(mark, pad + mark)
open(p, 'wb').write(s.encode())
