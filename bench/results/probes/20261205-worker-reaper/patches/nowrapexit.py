"""nowrapexit.py WORKTREE: take --wrap=pthread_exit and __wrap_pthread_exit
out of the change (e53e7d1), so the firmware links ESP-IDF's pthread_exit
directly, as main does. A worker the reaper joins still ends through
mg_worker_entry, so only a thread that calls pthread_exit itself is missed."""
import sys
from pathlib import Path

root = Path(sys.argv[1]) / "components" / "microgoose"
edits = {
    root / "CMakeLists.txt": [('"-Wl,--wrap=pthread_create" "-Wl,--wrap=pthread_exit")',
                               '"-Wl,--wrap=pthread_create")')],
    root / "mg_compat.c": [("void __real_pthread_exit(void *value) __attribute__((noreturn));\n"
                            "void __wrap_pthread_exit(void *value) {\n"
                            "    if (t_worker) mg_worker_ended(t_worker);\n"
                            "    __real_pthread_exit(value);\n"
                            "}\n", "")],
}
for f, es in edits.items():
    s = f.read_bytes().decode("utf-8")
    crlf = "\r\n" in s
    s = s.replace("\r\n", "\n")
    for a, b in es:
        assert s.count(a) == 1, (f.name, a[:50])
        s = s.replace(a, b)
    if crlf:
        s = s.replace("\n", "\r\n")
    f.write_bytes(s.encode("utf-8"))
print("no pthread_exit wrap")
