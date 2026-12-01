# setpad_esp.py <mg_sync.c> <bytes>: sets the experiment's padding after
# sleep_on (in its section) to <bytes> zero bytes, for the ESP32s, adding the
# line if it isn't there; 0 removes it. The bytes are never run: they move
# the code after them.
import re, sys
p, n = sys.argv[1], int(sys.argv[2])
s = open(p, 'rb').read().decode()
nl = '\r\n' if '\r\n' in s else '\n'
pad = ('/* EXPERIMENT ONLY: ' + str(n) + ' bytes in sleep_on\'s section, to move the code' + nl +
       '   after it without changing any code that runs. */' + nl +
       r'__asm__(".pushsection .text.sleep_on,\"ax\",@progbits\n\t.space ' + str(n) +
       r'\n\t.popsection");' + nl + nl)
s = re.sub(r'/\* EXPERIMENT ONLY: .*?\.popsection"\);(\r?\n){2}', '', s, flags=re.S)
mark = '/* Mutexes. */'
assert s.count(mark) == 1
if n:
    s = s.replace(mark, pad + mark)
open(p, 'wb').write(s.encode())
