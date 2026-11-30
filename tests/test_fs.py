# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The board's file tree: the build side (core.py) and mg_fs.c itself, built
for the PC. Run: python -m pytest tests"""
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from microgoose import core as mg  # noqa: E402

RUNTIME_BITS = """\
#define GS_OS_PATH_MAX 4096
GS_API uint8_t gs_os_read_file(sl_u8 path, gs_rref out) {
    uint8_t buf[65536];
}
GS_API void gs_os_read_stdin(gs_rref out) {
    uint8_t buf[65536];
}
"""


# ---- small_stack_io ---------------------------------------------------------
def test_small_stack_io_shrinks_buffers():
    c = mg.small_stack_io(RUNTIME_BITS)
    assert "buf[65536]" not in c and c.count("uint8_t buf[1024];") == 2
    assert "#define GS_OS_PATH_MAX 256" in c


def test_small_stack_io_is_idempotent():
    once = mg.small_stack_io(RUNTIME_BITS)
    assert mg.small_stack_io(once) == once


def test_small_stack_io_refuses_unknown_runtime():
    with pytest.raises(SystemExit):
        mg.small_stack_io("int main(void) { return 0; }\n")


# ---- own_sync ---------------------------------------------------------------
SYNC_BITS = """\
#include <pthread.h>

typedef pthread_mutex_t gs_mutex;
#define gs_mutex_lock(m)   pthread_mutex_lock(m)
"""


def test_own_sync_includes_mg_sync_after_pthread():
    c = mg.own_sync(SYNC_BITS)
    assert c.startswith(mg.SYNC_MARK)
    body = c[len(mg.SYNC_MARK):]
    assert body.index("#include <pthread.h>") < body.index('#include "mg_sync.h"') \
        < body.index("typedef pthread_mutex_t gs_mutex;")
    assert "#ifdef MICROGOOSE" in body       # the host build keeps the PC's pthreads


def test_own_sync_is_idempotent():
    once = mg.own_sync(SYNC_BITS)
    assert mg.own_sync(once) == once


def test_own_sync_refuses_unknown_runtime():
    with pytest.raises(SystemExit):
        mg.own_sync("int main(void) { return 0; }\n")


# ---- own_qnode --------------------------------------------------------------
QNODE_BITS = """\
GS_API void gs_qlimit(gs_queue *q, int64_t n, const char *file, int line);
GS_API void gs_qfree(gs_queue *q);

GS_API uint8_t gs_qput(gs_queue *q, const void *data, int64_t size) {
    gs_qnode *n = (gs_qnode *)malloc(sizeof(gs_qnode) + (size_t)size);
    free(n);
}
"""


def test_own_qnode_takes_qputs_nodes_from_the_cache():
    c = mg.own_qnode(QNODE_BITS, runtime=True)
    assert c.startswith(mg.QNODE_MARK)
    body = c[len(mg.QNODE_MARK):]
    # The include, and with it the free macro, comes before qput's frees.
    assert body.index("GS_API void gs_qfree(gs_queue *q);") < body.index('#include "mg_qnode.h"') \
        < body.index("GS_API uint8_t gs_qput(")
    assert "(gs_qnode *)mg_qnode_alloc(sizeof(gs_qnode) + (size_t)size)" in body
    assert "malloc(sizeof(gs_qnode)" not in body
    # The host build, and a program without threads, keep malloc and free.
    assert "#if defined(MICROGOOSE) && GS_NEED_THREADS" in body
    assert "#define mg_qnode_alloc malloc" in body


def test_own_qnode_in_a_program_only_includes():
    c = mg.own_qnode(QNODE_BITS, runtime=False)
    assert '#include "mg_qnode.h"' in c
    assert "(gs_qnode *)malloc(sizeof(gs_qnode) + (size_t)size)" in c


def test_own_qnode_is_idempotent():
    once = mg.own_qnode(QNODE_BITS, runtime=True)
    assert mg.own_qnode(once, runtime=True) == once


def test_own_qnode_refuses_unknown_runtime():
    with pytest.raises(SystemExit):
        mg.own_qnode("int main(void) { return 0; }\n", runtime=False)
    with pytest.raises(SystemExit):     # the declarations, but no qput malloc
        mg.own_qnode("GS_API void gs_qfree(gs_queue *q);\n", runtime=True)


# ---- own_globals ------------------------------------------------------------
GLOBALS_BITS = """\
static void gs_tmain_noop_g(uint8_t *p) {
    gs_stack_block(1);
    gs_gl = calloc(1, sizeof(gs_globals_t));
    if (!gs_gl) gs_panic("out of memory copying globals");
    noop_g();
}

static void gs_tmain_faulty_g(uint8_t *p) {
    gs_stack_block(1);
    gs_i64 a0 = *(gs_i64u *)p; p += 8;
    gs_gl = calloc(1, sizeof(gs_globals_t));
    if (!gs_gl) gs_panic("out of memory copying globals");
    faulty_g(a0);
}
"""


def test_own_globals_lets_the_port_allocate_every_workers_globals():
    c = mg.own_globals(GLOBALS_BITS)
    assert c.startswith(mg.GLOBALS_MARK)
    assert c.count("    gs_gl = mg_globals_alloc(sizeof(gs_globals_t));") == 2
    # Only a board's build: the host build keeps calloc.
    assert c.count("#ifdef MICROGOOSE\n") == 2
    assert c.count("#else\n    gs_gl = calloc(1, sizeof(gs_globals_t));\n#endif\n") == 2
    # Each thread entry still reserves its stacks first and checks the result.
    body = c[c.index("gs_tmain_noop_g"):]
    assert body.index("gs_stack_block(1);") < body.index("mg_globals_alloc") \
        < body.index('gs_panic("out of memory copying globals")')


def test_own_globals_leaves_a_program_without_workers_alone():
    plain = "static gs_globals_t gs_globals_main;\nint main(void) { return 0; }\n"
    assert mg.own_globals(plain) == mg.GLOBALS_MARK + plain


def test_own_globals_is_idempotent():
    once = mg.own_globals(GLOBALS_BITS)
    assert mg.own_globals(once) == once


def test_own_globals_refuses_an_allocation_it_does_not_know():
    with pytest.raises(SystemExit):
        mg.own_globals("    gs_gl = (gs_globals_t *)calloc(1, sizeof(gs_globals_t)) ;\n"
                       "    x = calloc(1, sizeof(gs_globals_t));\n")


# ---- collect_data / write_fs_image -------------------------------------------
def test_data_named_relative_to_the_program(tmp_path):
    (tmp_path / "data/sub").mkdir(parents=True)
    (tmp_path / "data/a.txt").write_bytes(b"A")
    (tmp_path / "data/sub/b.bin").write_bytes(b"\0\1")
    files = mg.collect_data(tmp_path, [tmp_path / "data"])
    assert files == {"data/a.txt": b"A", "data/sub/b.bin": b"\0\1"}


def test_data_cannot_go_into_flash(tmp_path):
    """flash/ is the board's storage, kept across resets: an image can't fill it."""
    (tmp_path / "flash").mkdir()
    (tmp_path / "flash/a.txt").write_bytes(b"A")
    with pytest.raises(SystemExit, match="board's own storage"):
        mg.collect_data(tmp_path, [tmp_path / "flash"])
    (tmp_path / "flashy").mkdir()
    (tmp_path / "flashy/b.txt").write_bytes(b"B")
    assert mg.collect_data(tmp_path, [tmp_path / "flashy"]) == {"flashy/b.txt": b"B"}


def test_data_outside_the_program_keeps_its_folder(tmp_path):
    (tmp_path / "prog").mkdir()
    (tmp_path / "assets").mkdir()
    (tmp_path / "assets/x.txt").write_bytes(b"x")
    assert mg.collect_data(tmp_path / "prog", [tmp_path / "assets"]) == {"assets/x.txt": b"x"}


def test_missing_data_is_an_error(tmp_path):
    with pytest.raises(SystemExit):
        mg.collect_data(tmp_path, [tmp_path / "nope"])


def test_image_lists_files_and_stdin(tmp_path):
    out = tmp_path / "img.c"
    mg.write_fs_image(out, {"data/a.txt": b"hi", 'q"uote.txt': b""}, b"1+1\n")
    c = out.read_text()
    assert '{"data/a.txt", f0, 2u}' in c and '{"q\\"uote.txt", f1, 0u}' in c
    assert "mg_fs_image_count = 2;" in c and "mg_fs_stdin = in;" in c
    assert "mg_fs_stdin_len = 4u;" in c


def test_image_without_files(tmp_path):
    out = tmp_path / "img.c"
    mg.write_fs_image(out, {}, None)
    c = out.read_text()
    assert "mg_fs_image_count = 0;" in c and "mg_fs_stdin = NULL;" in c


# ---- mg_fs.c on the PC ---------------------------------------------------------
FS_TEST = r"""
#undef NDEBUG                /* the checks below are asserts: keep them */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include "mg_fs.h"
#undef open
#undef stat
#undef rename
#undef unlink
#undef mkdir
#undef rmdir
#undef opendir

static const uint8_t alice[] = "down the rabbit hole";
const mg_fs_file_t mg_fs_image[] = { {"data/alice.txt", alice, sizeof alice - 1} };
const int mg_fs_image_count = 1;
const uint8_t *const mg_fs_stdin = NULL;
const size_t mg_fs_stdin_len = 0;

static int names(const char *dir, char *out) {
    mgfs_dir_t *d = mgfs_opendir(dir);
    if (!d) return -1;
    int n = 0;
    out[0] = 0;
    struct dirent *e;
    while ((e = mgfs_readdir(d))) { strcat(out, e->d_name); strcat(out, ";"); n++; }
    mgfs_closedir(d);
    return n;
}

int main(void) {
    char buf[64], ls[256];
    struct stat st;
    assert(mgfs_init() == 1);

    /* embedded file, through every spelling of its path */
    int fd = mgfs_open("/mg/./data/../data/alice.txt", O_RDONLY);
    assert(fd >= 0);
    assert(mgfs_read(fd, buf, 4) == 4 && memcmp(buf, "down", 4) == 0);
    assert(mgfs_lseek(fd, -4, SEEK_END) == 16);
    assert(mgfs_read(fd, buf, 64) == 4 && memcmp(buf, "hole", 4) == 0);
    assert(mgfs_read(fd, buf, 64) == 0);
    assert(mgfs_close(fd) == 0);
    assert(mgfs_stat("data", &st) == 0 && S_ISDIR(st.st_mode));
    assert(mgfs_stat("data/alice.txt", &st) == 0 && st.st_size == 20);
    assert(mgfs_open("../escape", O_RDONLY) < 0);

    /* copy on write: the flash copy is never touched */
    fd = mgfs_open("data/alice.txt", O_WRONLY | O_APPEND);
    assert(mgfs_write(fd, "!", 1) == 1);
    mgfs_close(fd);
    assert(mgfs_stat("data/alice.txt", &st) == 0 && st.st_size == 21);
    assert(alice[19] == 'e' && alice[20] == 0);

    /* create, exclusive create, truncate */
    fd = mgfs_open("out.txt", O_WRONLY | O_CREAT | O_TRUNC);
    for (int i = 0; i < 1000; i++) assert(mgfs_write(fd, "0123456789", 10) == 10);
    mgfs_close(fd);
    assert(mgfs_stat("out.txt", &st) == 0 && st.st_size == 10000);
    assert(mgfs_open("out.txt", O_WRONLY | O_CREAT | O_EXCL) < 0 && errno == EEXIST);
    assert(mgfs_open("nodir/x", O_WRONLY | O_CREAT) < 0 && errno == ENOENT);
    assert(mgfs_open("missing", O_RDONLY) < 0 && errno == ENOENT);

    /* atomic replace, the way write_file_atomic does it */
    fd = mgfs_open("out.tmp", O_WRONLY | O_CREAT | O_EXCL);
    assert(mgfs_write(fd, "new", 3) == 3);
    mgfs_close(fd);
    assert(mgfs_rename("out.tmp", "out.txt") == 0);
    assert(mgfs_stat("out.txt", &st) == 0 && st.st_size == 3);
    assert(mgfs_stat("out.tmp", &st) < 0);

    /* directories */
    assert(mgfs_mkdir("d") == 0 && mgfs_mkdir("d") < 0 && errno == EEXIST);
    assert(mgfs_mkdir("d/e") == 0);
    assert(mgfs_mkdir("x/y") < 0 && errno == ENOENT);
    fd = mgfs_open("d/e/f.txt", O_WRONLY | O_CREAT);
    mgfs_close(fd);
    assert(mgfs_rmdir("d") < 0 && errno == ENOTEMPTY);
    assert(names("", ls) == 3 && strstr(ls, "data;") && strstr(ls, "out.txt;") && strstr(ls, "d;"));
    assert(names("d", ls) == 1 && strcmp(ls, "e;") == 0);
    assert(mgfs_rename("d", "g") == 0);
    assert(mgfs_stat("g/e/f.txt", &st) == 0 && mgfs_stat("d", &st) < 0);
    assert(mgfs_unlink("g/e/f.txt") == 0 && mgfs_rmdir("g/e") == 0 && mgfs_rmdir("g") == 0);
    assert(mgfs_unlink("data") < 0 && errno == EISDIR);

    /* an unlinked file stays readable while it is open */
    fd = mgfs_open("out.txt", O_RDONLY);
    assert(mgfs_unlink("out.txt") == 0 && mgfs_stat("out.txt", &st) < 0);
    assert(mgfs_read(fd, buf, 64) == 3 && memcmp(buf, "new", 3) == 0);
    mgfs_close(fd);
    puts("mg_fs ok");
    return 0;
}
"""


def _host_cc() -> list[str] | None:
    if os.environ.get("CC"):
        return shlex.split(os.environ["CC"])
    for cc in ("gcc", "clang", "cc"):
        if shutil.which(cc):
            return [cc]
    return None


@pytest.mark.skipif(_host_cc() is None, reason="needs a C compiler (set CC)")
def test_mg_fs_on_the_host(tmp_path):
    exe = tmp_path / ("fs_test.exe" if sys.platform == "win32" else "fs_test")
    (tmp_path / "fs_test.c").write_text(FS_TEST)
    comp = ROOT / "components/microgoose"
    b = subprocess.run([*_host_cc(), "-O1", "-g", "-Wall", "-DMG_BAREMETAL",
                        f"-I{comp / 'compat'}", str(tmp_path / "fs_test.c"), str(comp / "mg_fs.c"),
                        "-o", str(exe)], capture_output=True, text=True)
    assert b.returncode == 0, b.stderr
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert r.returncode == 0 and r.stdout.strip() == "mg_fs ok", r.stdout + r.stderr
