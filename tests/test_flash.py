# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""flash/, the folder of the board's file tree that survives a reset
(mg_fs_flash.c on LittleFS), built for the PC over a file that stands in for
the flash chip. Each step runs as a process of its own, so what one writes,
the next finds after a real restart. Run: python -m pytest tests"""
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
COMP = ROOT / "components/microgoose"
EXE = ".exe" if sys.platform == "win32" else ""
# As the board builds LittleFS (components/microgoose/CMakeLists.txt).
LFS_DEFS = ["-DLFS_NO_ERROR", "-DLFS_NO_WARN", "-DLFS_NO_DEBUG"]

FLASH_TEST = r"""
#undef NDEBUG                /* the checks below are asserts: keep them */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mg_fs.h"
#undef fopen
#undef open
#undef stat
#undef rename
#undef unlink
#undef mkdir
#undef rmdir
#undef opendir

static const uint8_t note[] = "from the image";
const mg_fs_file_t mg_fs_image[] = { {"note.txt", note, sizeof note - 1} };
const int mg_fs_image_count = 1;
const uint8_t *const mg_fs_stdin = NULL;
const size_t mg_fs_stdin_len = 0;

/* The flash chip: a file. Programming only clears bits, as on real flash,
   so a write over data that was never erased shows up as corruption. */
#define BLOCK 4096
static FILE *s_chip;
static uint32_t s_blocks;
static long s_prog_budget = -1;          /* > 0: the power fails after this many writes */

static int d_read(void *c, uint32_t off, void *dst, size_t n) {
    (void)c;
    return fseek(s_chip, (long)off, SEEK_SET) || fread(dst, 1, n, s_chip) != n ? -1 : 0;
}
static int d_prog(void *c, uint32_t off, const void *src, size_t n) {
    (void)c;
    if (s_prog_budget == 0) { fflush(s_chip); _Exit(3); }   /* the power goes */
    if (s_prog_budget > 0) s_prog_budget--;
    unsigned char old[4096];
    const unsigned char *p = src;
    for (size_t at = 0; at < n; at += sizeof old) {
        size_t k = n - at < sizeof old ? n - at : sizeof old;
        if (d_read(c, off + (uint32_t)at, old, k)) return -1;
        for (size_t i = 0; i < k; i++) old[i] &= p[at + i];
        if (fseek(s_chip, (long)(off + at), SEEK_SET) || fwrite(old, 1, k, s_chip) != k) return -1;
    }
    return fflush(s_chip) ? -1 : 0;
}
static int d_erase(void *c, uint32_t off, size_t n) {
    (void)c;
    static unsigned char ff[BLOCK];
    memset(ff, 0xff, sizeof ff);
    for (size_t at = 0; at < n; at += BLOCK)
        if (fseek(s_chip, (long)(off + at), SEEK_SET) || fwrite(ff, 1, BLOCK, s_chip) != BLOCK)
            return -1;
    return fflush(s_chip) ? -1 : 0;
}

static int mount(void) {
    mgfs_flash_dev_t dev = { NULL, d_read, d_prog, d_erase, BLOCK, s_blocks };
    return mgfs_flash_mount(&dev);
}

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

static void put(const char *path, const char *text) {
    int fd = mgfs_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    assert(fd >= 0);
    assert(mgfs_write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    assert(mgfs_close(fd) == 0);
}

static int get(const char *path, char *buf, size_t max) {
    int fd = mgfs_open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t k = mgfs_read(fd, buf, max - 1);
    mgfs_close(fd);
    if (k < 0) return -1;
    buf[k] = 0;
    return (int)k;
}

static unsigned char big(size_t i) { return (unsigned char)(i * 131 + (i >> 8)); }

int main(int argc, char **argv) {
    char buf[512], ls[1024];
    struct stat st;
    const char *step = argv[2];
    s_blocks = (uint32_t)atoi(argv[3]);
    s_chip = fopen(argv[1], "r+b");
    assert(s_chip);
    mgfs_init();

    if (!strcmp(step, "first")) {
        assert(mount() == 2);                              /* blank: formatted */
        assert(mgfs_stat("flash", &st) == 0 && S_ISDIR(st.st_mode));
        assert(names("", ls) == 2 && strstr(ls, "note.txt;") && strstr(ls, "flash;"));
        assert(names("flash", ls) == 0);
        put("flash/hello.txt", "kept");
        assert(mgfs_mkdir("flash/logs") == 0);
        assert(mgfs_mkdir("flash/logs") < 0 && errno == EEXIST);
        assert(mgfs_mkdir("flash") < 0 && errno == EEXIST);
        put("flash/logs/a.txt", "first line\n");
        int fd = mgfs_open("flash/logs/a.txt", O_WRONLY | O_APPEND);
        assert(fd >= 0 && mgfs_write(fd, "second\n", 7) == 7 && mgfs_close(fd) == 0);
        /* 100 KB: many blocks */
        fd = mgfs_open("/mg/flash/big.bin", O_WRONLY | O_CREAT | O_EXCL);
        assert(fd >= 0);
        for (size_t i = 0; i < 100000; i += 250) {
            unsigned char b[250];
            for (size_t j = 0; j < 250; j++) b[j] = big(i + j);
            assert(mgfs_write(fd, b, 250) == 250);
        }
        assert(mgfs_fstat(fd, &st) == 0 && st.st_size == 100000);
        assert(mgfs_close(fd) == 0);
        assert(mgfs_open("flash/big.bin", O_WRONLY | O_CREAT | O_EXCL) < 0 && errno == EEXIST);
        /* errors come back as errno, as in RAM */
        assert(mgfs_open("flash/missing", O_RDONLY) < 0 && errno == ENOENT);
        assert(mgfs_open("flash/nodir/x", O_WRONLY | O_CREAT) < 0 && errno == ENOENT);
        assert(mgfs_rmdir("flash/logs") < 0 && errno == ENOTEMPTY);
        assert(mgfs_unlink("flash/logs") < 0 && errno == EISDIR);
        assert(mgfs_rmdir("flash") < 0 && errno == EBUSY);
        assert(mgfs_open("flash/logs", O_WRONLY) < 0 && errno == EISDIR);
        /* across: a RAM file into flash/ and one back out */
        put("scratch.txt", "moved in");
        assert(mgfs_rename("scratch.txt", "flash/moved.txt") == 0);
        assert(mgfs_stat("scratch.txt", &st) < 0 && errno == ENOENT);
        put("flash/out.txt", "moved out");
        assert(mgfs_rename("flash/out.txt", "out.txt") == 0);
        assert(get("out.txt", buf, sizeof buf) == 9 && !strcmp(buf, "moved out"));
        assert(mgfs_stat("flash/out.txt", &st) < 0);
        assert(mgfs_rename("flash/logs", "logs") < 0 && errno == EXDEV);
        assert(mgfs_rename("flash", "elsewhere") < 0 && errno == EBUSY);
        /* rename inside, replacing, the way write_file_atomic does */
        put("flash/hello.tmp", "kept, again");
        assert(mgfs_rename("flash/hello.tmp", "flash/hello.txt") == 0);
        puts("first ok");
    } else if (!strcmp(step, "again")) {
        assert(mount() == 1);                              /* found, not formatted */
        assert(get("flash/hello.txt", buf, sizeof buf) > 0 && !strcmp(buf, "kept, again"));
        assert(get("flash/logs/a.txt", buf, sizeof buf) > 0 && !strcmp(buf, "first line\nsecond\n"));
        assert(get("flash/moved.txt", buf, sizeof buf) > 0 && !strcmp(buf, "moved in"));
        assert(mgfs_stat("out.txt", &st) < 0);             /* RAM files do not last */
        assert(names("flash", ls) == 4 && strstr(ls, "hello.txt;") && strstr(ls, "logs;") &&
               strstr(ls, "big.bin;") && strstr(ls, "moved.txt;"));
        int fd = mgfs_open("flash/big.bin", O_RDONLY);
        assert(fd >= 0 && mgfs_lseek(fd, 77777, SEEK_SET) == 77777);
        unsigned char b[300];
        assert(mgfs_read(fd, b, 300) == 300);
        for (size_t j = 0; j < 300; j++) assert(b[j] == big(77777 + j));
        assert(mgfs_lseek(fd, 0, SEEK_END) == 100000 && mgfs_read(fd, b, 1) == 0);
        mgfs_close(fd);
        size_t used, total;
        assert(mgfs_flash_usage(&used, &total) && total == (size_t)s_blocks * BLOCK);
        assert(used > 100000 && used < total);
        assert(mgfs_unlink("flash/big.bin") == 0);
        assert(mgfs_unlink("flash/logs/a.txt") == 0 && mgfs_rmdir("flash/logs") == 0);
        puts("again ok");
    } else if (!strcmp(step, "full")) {
        assert(mount() == 1);
        int fd = mgfs_open("flash/fill.bin", O_WRONLY | O_CREAT | O_TRUNC);
        assert(fd >= 0);
        memset(buf, 'x', sizeof buf);
        ssize_t k;
        while ((k = mgfs_write(fd, buf, sizeof buf)) == (ssize_t)sizeof buf) {}
        int e = errno;
        mgfs_close(fd);
        assert(k < 0 && e == ENOSPC);
        assert(mgfs_unlink("flash/fill.bin") == 0);
        put("flash/after.txt", "room again");
        puts("full ok");
    } else if (!strcmp(step, "cut")) {
        /* The power fails while hello.txt is being replaced. */
        assert(mount() == 1);
        int fd = mgfs_open("flash/hello.txt", O_WRONLY | O_TRUNC);
        assert(fd >= 0);
        memset(buf, 'n', sizeof buf);
        for (int i = 0; i < 40; i++) assert(mgfs_write(fd, buf, sizeof buf) == (ssize_t)sizeof buf);
        s_prog_budget = 0;                                /* the next flash write never lands */
        mgfs_fsync(fd);                                   /* dies in here */
        mgfs_close(fd);
        puts("cut did not cut");
    } else if (!strcmp(step, "after_cut")) {
        assert(mount() == 1);                              /* not corrupted */
        int k = get("flash/hello.txt", buf, sizeof buf);
        assert(k == 11 && !strcmp(buf, "kept, again"));   /* the old version, whole */
        assert(get("flash/after.txt", buf, sizeof buf) > 0 && !strcmp(buf, "room again"));
        puts("after_cut ok");
    }
    mgfs_flash_unmount();
    assert(mgfs_stat("flash", &st) < 0);                   /* gone with the backend */
    fclose(s_chip);
    return 0;
}
"""


def _cc():
    if os.environ.get("CC"):
        return shlex.split(os.environ["CC"])
    for c in ("gcc", "clang", "cc"):
        if shutil.which(c):
            return [c]
    return None


@pytest.fixture(scope="module")
def flash_test(tmp_path_factory):
    if _cc() is None:
        pytest.skip("needs a C compiler (set CC)")
    d = tmp_path_factory.mktemp("flash")
    (d / "flash_test.c").write_text(FLASH_TEST)
    exe = d / f"flash_test{EXE}"
    srcs = [d / "flash_test.c", COMP / "mg_fs.c", COMP / "mg_fs_flash.c",
            COMP / "third_party/littlefs/lfs.c", COMP / "third_party/littlefs/lfs_util.c"]
    b = subprocess.run([*_cc(), "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter",
                        "-Wno-unused-function", "-Werror", "-DMG_BAREMETAL", *LFS_DEFS,
                        f"-I{COMP / 'compat'}", f"-I{COMP / 'third_party/littlefs'}",
                        *map(str, srcs), "-o", str(exe)], capture_output=True, text=True)
    assert b.returncode == 0, b.stderr
    return d, exe


def _step(exe, chip, step, blocks=64):
    return subprocess.run([str(exe), str(chip), step, str(blocks)], capture_output=True,
                          text=True, timeout=60)


def test_flash_folder_survives_a_restart(flash_test, tmp_path):
    _, exe = flash_test
    chip = tmp_path / "chip.bin"
    chip.write_bytes(b"\xff" * 64 * 4096)                  # erased flash
    for step in ("first", "again", "full"):
        r = _step(exe, chip, step)
        assert r.returncode == 0 and r.stdout.strip() == f"{step} ok", step + r.stdout + r.stderr


def test_a_power_cut_keeps_the_old_file(flash_test, tmp_path):
    _, exe = flash_test
    chip = tmp_path / "chip.bin"
    chip.write_bytes(b"\xff" * 64 * 4096)
    for step in ("first", "again", "full"):
        assert _step(exe, chip, step).returncode == 0, step
    r = _step(exe, chip, "cut")
    assert r.returncode == 3, r.stdout + r.stderr          # died mid-write
    r = _step(exe, chip, "after_cut")
    assert r.returncode == 0 and r.stdout.strip() == "after_cut ok", r.stdout + r.stderr


def test_a_chip_with_something_else_on_it_is_formatted(flash_test, tmp_path):
    _, exe = flash_test
    chip = tmp_path / "chip.bin"
    chip.write_bytes(os.urandom(64 * 4096))
    r = _step(exe, chip, "first")
    assert r.returncode == 0 and r.stdout.strip() == "first ok", r.stdout + r.stderr
