# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Unit tests for the source fixes in microgoose/core.py. Run: python -m pytest tests"""
import re
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from microgoose import core as mg  # noqa: E402

SCALARS = """\
#define GS_ALIGN1 __attribute__((aligned(1)))
typedef int64_t gs_i64 GS_ALIGN1;
typedef uint64_t gs_u64 GS_ALIGN1;
typedef double gs_f64 GS_ALIGN1;
gs_f64 ldexp(gs_f64, int32_t);
gs_f64 frexp(gs_f64, int32_t *);
static void put(gs_i64 *p, gs_i64 v) { *p = v; }
static gs_f64 get(const gs_f64 *p) { return *p; }
"""


# ---- xtensa_abi_fix ---------------------------------------------------------
def test_abi_fix_gives_values_natural_alignment():
    c = mg.xtensa_abi_fix(SCALARS)
    for t, ct in (("i64", "int64_t"), ("u64", "uint64_t"), ("f64", "double")):
        assert f"typedef {ct} gs_{t};\n" in c                 # value type: natural
        assert f"typedef {ct} gs_{t}u GS_ALIGN1;" in c         # pointee type: unaligned


def test_abi_fix_keeps_pointers_unaligned():
    c = mg.xtensa_abi_fix(SCALARS)
    assert "put(gs_i64u *p, gs_i64 v)" in c
    assert "get(const gs_f64u *p)" in c
    assert not re.search(r"\bgs_(i64|u64|f64)\s*\*", c)


def test_abi_fix_drops_clashing_libm_prototypes():
    c = mg.xtensa_abi_fix(SCALARS)
    assert "ldexp(" not in c and "frexp(" not in c


def test_abi_fix_is_idempotent():
    once = mg.xtensa_abi_fix(SCALARS)
    assert mg.xtensa_abi_fix(once) == once


def test_abi_fix_refuses_unknown_compiler_output():
    with pytest.raises(SystemExit):
        mg.xtensa_abi_fix("int main(void) { return 0; }\n")


# ---- ptr64_layout -----------------------------------------------------------
LAYOUT = """\
typedef struct Node *r_Node GS_ALIGN1;
#pragma pack(push, 1)
typedef struct { uint8_t *data; gs_i64 len; } gs_slice_u8;
struct Node { r_Node next; int32_t v; const char *name; };
#pragma pack(pop)
struct Native { char *p; };
"""


def test_layout_pads_first_and_later_pointer_members():
    c = mg.ptr64_layout(LAYOUT)
    assert "union { uint8_t *data; uint64_t data__mgpad; };" in c   # first member
    assert "union { const char *name; uint64_t name__mgpad; };" in c


def test_layout_pads_goose_reference_typedefs():
    c = mg.ptr64_layout(LAYOUT)
    assert "union { r_Node next; uint64_t next__mgpad; };" in c


def test_layout_leaves_scalars_and_unpacked_structs():
    c = mg.ptr64_layout(LAYOUT)
    assert "gs_i64 len;" in c and "int32_t v;" in c
    assert "struct Native { char *p; };" in c           # outside the packed region


def test_layout_is_idempotent():
    once = mg.ptr64_layout(LAYOUT)
    assert mg.ptr64_layout(once) == once


# ---- against the real compiler ----------------------------------------------
needs_goose = pytest.mark.skipif(not mg.GOOSE.exists(), reason="Goose compiler not installed")


@needs_goose
def test_fixes_apply_to_real_compiler_output(tmp_path):
    out = tmp_path / "hello.c"
    raw = mg.generate_program(ROOT / "examples/hello.goose", out, 16 * 1024)
    c = out.read_text(encoding="utf-8")
    assert c.startswith(mg.PTR_MARK) and mg.ABI_MARK in c
    assert "#define GS_STACK_RESERVE 16384ull" in c
    assert not re.search(r"\bgs_(i64|u64|f64)\s*\*", c)
    assert raw != c


@needs_goose
def test_queue_nodes_are_freed_through_the_cache(tmp_path):
    """Every node free in the program and the runtime must come after the
    include that makes free mg_qnode_free: a cache node given to the C
    library's free would corrupt the heap."""
    src = tmp_path / "q.goose"
    src.write_text("struct Msg { v: i64 }\n"
                   "thread_fn worker() { qput(Msg { v: 1 }); qput(Msg { v: 2 }); }\n"
                   "fn main() {\n"
                   "    let w = thread_spawn(worker);\n"
                   "    let m = qget<Msg>();\n"
                   "    thread_wait(w);\n"
                   "    let n, ok = qpoll<Msg>();\n"
                   "    print(m.v, n.v, ok);\n"
                   "}\n", encoding="utf-8")
    out = tmp_path / "q.c"
    mg.generate_program(src, out, 16 * 1024)
    c = out.read_text(encoding="utf-8")
    inc = c.index('#include "mg_qnode.h"')
    takes = [m.start() for m in re.finditer(r"= gs_q(get|wait|poll)\(", c)]
    assert takes and min(takes) > inc
    rt = tmp_path / "rt.c"
    mg.generate_runtime(rt)
    r = rt.read_text(encoding="utf-8")
    inc = r.index('#include "mg_qnode.h"')
    assert inc < r.index("GS_API uint8_t gs_qput(gs_queue *q, const void *data, int64_t size) {") \
        < r.index("GS_API void gs_qfree(gs_queue *q) {")
    assert "mg_qnode_alloc(sizeof(gs_qnode)" in r


@needs_goose
def test_every_workers_globals_come_from_the_port(tmp_path):
    """Each worker's thread entry allocates its copy of the globals through
    mg_globals_alloc in a board's build, after reserving its stacks; none is
    left calling calloc there."""
    src = tmp_path / "g.goose"
    src.write_text("var BIG: u8[20000] = [0; 20000];\n"
                   "var N: i64 = 3;\n"
                   "thread_fn a() { print(N); }\n"
                   "thread_fn b(k: i64) { BIG[0] = 1; print(k); }\n"
                   "fn main() {\n"
                   "    thread_wait(thread_spawn(a));\n"
                   "    thread_wait(thread_spawn(b, 2));\n"
                   "    print(BIG[0]);\n"
                   "}\n", encoding="utf-8")
    out = tmp_path / "g.c"
    mg.generate_program(src, out, 16 * 1024)
    c = out.read_text(encoding="utf-8")
    board = re.sub(r"#else\n[^#]*#endif\n", "", c)          # what MICROGOOSE compiles
    assert board.count("gs_gl = mg_globals_alloc(sizeof(gs_globals_t));") == 2
    assert "calloc(1, sizeof(gs_globals_t))" not in board
    for name in ("gs_tmain_a_g", "gs_tmain_b_g"):
        body = board[board.index(f"static void {name}(uint8_t *p) {{"):]
        assert body.index("gs_stack_block(") < body.index("mg_globals_alloc(")


@needs_goose
def test_sums_run_one_term_at_a_time(tmp_path):
    """Goose's in-order sums keep only their one-at-a-time copy on a board:
    the blocked copy's condition is false, the rest of the loop is as Goose
    wrote it, and other loop shapes are left alone."""
    src = tmp_path / "s.goose"
    src.write_text("var A: f32[64] = [0.5; 64];\n"
                   "var B: f32[64] = [0.25; 64];\n"
                   "fn dot() -> f32 {\n"
                   "    var s: f32 = 0.0;\n"
                   "    for k in 64 { s += A[k] * B[k]; }\n"
                   "    return s;\n"
                   "}\n"
                   "fn main() { print(dot()); }\n", encoding="utf-8")
    out = tmp_path / "s.c"
    raw = mg.generate_program(src, out, 16 * 1024)
    c = out.read_text(encoding="utf-8")
    blocked = re.findall(r"/\* loop shape: sum terms in blocks of \d+ \*/\n *while \((.+)\) \{", raw)
    assert blocked, "the compiler no longer restates this sum (implementation.md §6.12)"
    assert mg.SUMS_MARK in c
    for cond in blocked:
        assert f"while (0 && ({cond})) {{" in c
    assert "sum terms in blocks of" not in re.sub(r".*run one at a time by microgoose.*", "", c)
    assert mg.plain_sums(c) == c


def test_plain_sums_leaves_other_shapes():
    c = ("    /* loop shape: strip-mined by 4 */\n    while (n - i >= 4) {\n"
         "    /* loop shape: trip count bounded by 4 */\n    for (int64_t t = 0; t < 4; t++) {\n")
    assert mg.plain_sums(c) == mg.SUMS_MARK + c


@needs_goose
def test_runtime_version_matches_compiler(tmp_path):
    rt = tmp_path / "rt.c"
    mg.generate_runtime(rt)
    prog = tmp_path / "p.c"
    subprocess.run([str(mg.GOOSE), "-o", str(prog), str(ROOT / "examples/hello.goose")], check=True)
    ver = re.search(r"#define GS_RUNTIME_VERSION (\w+)", prog.read_text(encoding="utf-8")).group(1)
    assert ver in rt.read_text(encoding="utf-8")[:4000]


# ---- reading a console ------------------------------------------------------
def test_console_keeps_characters_split_across_reads():
    """A UTF-8 character can arrive in two reads; it must come out whole
    (QEMU's console file once split a check mark and printed two U+FFFD)."""
    line, end = '"unicode":"café ✓"\n', "[microgoose] program exited with code 0\n"
    text = line + end
    data = line.encode()
    chunks = [data[i:i + 1] for i in range(len(data))]   # every character split
    reads = iter(chunks + [end.encode()])
    got = mg._drain(lambda: next(reads, b""), 5, until_end=True, echo=False)
    assert got == text
