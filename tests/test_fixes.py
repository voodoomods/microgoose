# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Unit tests for the source fixes in microgoose/core.py. Run: python -m pytest tests"""
import os
import re
import shlex
import shutil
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


GLOBALS_PROGRAM = (
    "var BIG: u8[20000] = [0; 20000];\n"
    "var N: i64 = 3;\n"
    "var M: i64 = 4;\n"
    "recursive fn bump(k: i64) -> i64 {\n"      # recursive, so it isn't inlined
    "    if k > 0 { return bump(k - 1) + 1; }\n"
    "    M += 1;\n"
    "    return M;\n"
    "}\n"
    "thread_fn a() { print(N); }\n"
    "thread_fn b(k: i64) { BIG[0] = 1; print(k + bump(k)); }\n"
    "thread_fn c(k: i64) { print(k); }\n"
    "fn main() {\n"
    "    N += 1;\n"
    "    thread_wait(thread_spawn(a));\n"
    "    thread_wait(thread_spawn(b, 2));\n"
    "    thread_wait(thread_spawn(c, 2));\n"
    "    print(BIG[0]);\n"
    "}\n")


def _pristine(tmp_path: Path) -> str:
    """The compiler's own C for GLOBALS_PROGRAM, before MicroGoose's fixes."""
    src = tmp_path / "g.goose"
    src.write_text(GLOBALS_PROGRAM, encoding="utf-8")
    return mg.generate_program(src, tmp_path / "g.c", 16 * 1024)


def _worker_entries(c: str) -> dict[str, str]:
    """Each worker entry's body, as a board's build compiles it."""
    board = re.sub(r"#else\n[^#]*#endif\n", "", c)
    return dict(re.findall(r"^static void (gs_tmain_\w+)\(uint8_t \*p\) \{\n(.*?)^\}\n", board,
                           re.M | re.S))


@needs_goose
def test_a_workers_globals_are_the_part_it_uses(tmp_path):
    """In a board's build each worker's entry takes, from the port, the part
    of the globals its program uses, after reserving its stacks: the fields
    its entry names, those a function it calls uses included. A worker that
    uses none allocates nothing. None is left calling the compiler's allocator, and the
    release frees what the entry allocated."""
    pristine = _pristine(tmp_path)
    assert mg.worker_globals(pristine) == (
        {"gs_tmain_a_g": ["N_g"], "gs_tmain_b_g": ["BIG_g", "M_g"], "gs_tmain_c_g": []}, "")
    c = (tmp_path / "g.c").read_text(encoding="utf-8")
    board = re.sub(r"#else\n[^#]*#endif\n", "", c)
    assert "gs_aligned_calloc(sizeof(gs_globals_t))" not in board
    assert "    free(mg_gl_block);\n    mg_gl_block = NULL;\n    gs_gl = NULL;\n" in board
    entries = _worker_entries(c)
    assert "size_t lo = MG_GL_LO(N_g), hi = MG_GL_HI(N_g);\n        mg_gl_part(lo, hi);" \
        in entries["gs_tmain_a_g"]
    assert ("size_t lo = MG_GL_LO(BIG_g), hi = MG_GL_HI(BIG_g);\n"
            "        MG_GL_ADD(lo, hi, M_g);\n        mg_gl_part(lo, hi);") in entries["gs_tmain_b_g"]
    assert "gs_gl = MG_GL_NONE;" in entries["gs_tmain_c_g"]
    assert "mg_gl_part" not in entries["gs_tmain_c_g"]
    for body in entries.values():
        assert body.index("gs_stack_block(") < body.index("#ifdef MICROGOOSE")
        assert 'if (!gs_gl) gs_panic("out of memory copying globals");' in body
    # The host build is the compiler's: a whole copy in every entry.
    host = re.sub(r"#ifdef MICROGOOSE\n[^#]*#else\n", "", c)
    assert host.count("gs_gl = gs_aligned_calloc(sizeof(gs_globals_t));") == 3


@needs_goose
def test_a_worker_keeps_a_whole_copy_where_the_c_does_not_agree(tmp_path):
    """worker_globals takes an entry's set of globals only where the C
    agrees with it: a reachable function that uses a global the entry does
    not name, or the globals as a whole, leaves that worker a whole copy,
    and code in a shape not expected leaves every worker one."""
    c = _pristine(tmp_path)
    code = c.index("/* ---- code ---- */\n")
    m = re.compile(r"^static [\w ]+\bbump_g\([^)]*\) \{\n", re.M).search(c, code)
    start, end = m.start(), c.index("\n}\n", m.end())
    # bump() reads a global that b's entry does not name
    assert "GS_GL->M_g" in c[start:end]
    extra = c[:start] + c[start:end].replace("GS_GL->M_g", "GS_GL->N_g") + c[end:]
    fields, why = mg.worker_globals(extra)
    assert why == "" and fields["gs_tmain_b_g"] is None and fields["gs_tmain_a_g"] == ["N_g"]
    # a function that takes the globals whole
    whole = c[:m.end()] + "    (void)GS_GL;\n" + c[m.end():]
    fields, why = mg.worker_globals(whole)
    assert why == "" and fields["gs_tmain_b_g"] is None and fields["gs_tmain_c_g"] == []
    # the pointer used somewhere else
    fields, why = mg.worker_globals(c[:start] + "static void *peek(void) {\n    return gs_gl;\n}\n"
                                    + c[start:])
    assert why and all(v is None for v in fields.values())
    # something between the functions that is not one
    fields, why = mg.worker_globals(c[:start] + "static int table[] = { 1 };\n" + c[start:])
    assert why and all(v is None for v in fields.values())
    # a function named in a table before the code reaches every worker
    loose = c[:code] + "static void *mg_test_table[] = { bump_g };\n" + c[code:]
    fields, why = mg.worker_globals(loose)
    assert why == "" and fields["gs_tmain_c_g"] is None and fields["gs_tmain_a_g"] is None
    assert fields["gs_tmain_b_g"] == ["BIG_g", "M_g"]
    # and the build still writes every entry: a whole copy through the port
    out = mg.own_globals(whole)
    assert _worker_entries(out)["gs_tmain_b_g"].count("mg_gl_part(0, sizeof(gs_globals_t));") == 1


def test_own_globals_refuses_unknown_compiler_output():
    with pytest.raises(SystemExit):
        mg.own_globals("static void gs_tmain_x(uint8_t *p) {\n    gs_gl = malloc(4);\n}\n"
                       "void f(void) {\n    gs_gl = gs_aligned_calloc(sizeof(gs_globals_t));\n}\n")


@needs_goose
def test_a_workers_data_stacks_can_have_their_own_size(tmp_path):
    """--worker-reserve reaches the runtime as mg_worker_reserve, defined in
    the program's C (0 without it), and the runtime sizes a region reserved
    on a worker's thread by it, in whole pages. Only a board's build sees
    either."""
    src = tmp_path / "g.goose"
    src.write_text(GLOBALS_PROGRAM, encoding="utf-8")
    out = tmp_path / "g.c"
    mg.generate_program(src, out, 16 * 1024)
    c = out.read_text(encoding="utf-8")
    assert ("#define GS_STACK_RESERVE 16384ull\n#ifdef MICROGOOSE\n"
            "const unsigned long long mg_worker_reserve = 0ull;") in c
    mg.generate_program(src, out, 16 * 1024, worker_reserve=4096)
    c = out.read_text(encoding="utf-8")
    assert "const unsigned long long mg_worker_reserve = 4096ull;" in c
    assert c.count("mg_worker_reserve") == 1
    rt = tmp_path / "rt.c"
    mg.generate_runtime(rt)
    r = rt.read_text(encoding="utf-8")
    at = r.index("GS_API uint8_t *gs_reserve_region(gs_stack *stack) {\n")
    body = r[at:r.index("\n}\n", at)]
    assert r[:at].endswith("extern const unsigned long long mg_worker_reserve;\n#endif\n")
    assert body.index("size_t usable = gs_region_usable;") \
        < body.index("if (gs_current_thread_id >= 0 && mg_worker_reserve) {") \
        < body.index("usable -= usable % gs_region_page;") \
        < body.index("p = gs_os_reserve(usable, usable + gs_region_gap);")
    host = re.sub(r"#ifdef MICROGOOSE\n[^#]*#endif\n", "", r)
    assert "mg_worker_reserve" not in host
    assert mg.worker_stacks(r) == r


def test_worker_stacks_refuses_an_unknown_runtime():
    with pytest.raises(SystemExit):
        mg.worker_stacks("GS_API uint8_t *gs_reserve_region(gs_stack *stack) {\n    return 0;\n}\n")


def test_worker_reserve_is_whole_pages(tmp_path):
    """A worker's size that isn't whole pages of the target's runtime stops
    the build before anything is written: 4 KB on the ESP32s, 32 bytes on
    the H7."""
    src = tmp_path / "p.goose"
    src.write_text("fn main() { print(1); }\n", encoding="utf-8")
    for target, size in (("s3", 6000), ("esp32", 1024), ("h7", 1000)):
        with pytest.raises(SystemExit) as e:
            mg.emit(src, 16 * 1024, False, target, worker_reserve=size)
        assert "--worker-reserve" in str(e.value)


@needs_goose
def test_a_workers_native_stack_can_have_its_own_size(tmp_path):
    """--worker-stack reaches the runtime as mg_worker_stack, defined in the
    program's C (0 without it), and the runtime sets it on a worker's thread
    attributes before the thread starts. Only a board's build sees either."""
    src = tmp_path / "g.goose"
    src.write_text(GLOBALS_PROGRAM, encoding="utf-8")
    out = tmp_path / "g.c"
    mg.generate_program(src, out, 16 * 1024)
    assert "const unsigned long long mg_worker_stack = 0ull;" in out.read_text(encoding="utf-8")
    mg.generate_program(src, out, 16 * 1024, worker_stack=4096)
    c = out.read_text(encoding="utf-8")
    assert "const unsigned long long mg_worker_stack = 4096ull;" in c
    assert c.count("mg_worker_stack") == 1
    rt = tmp_path / "rt.c"
    mg.generate_runtime(rt)
    r = rt.read_text(encoding="utf-8")
    assert mg.NATIVE_MARK in r[:800]
    assert r.index("failed = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);") \
        < r.index("failed = pthread_attr_setstacksize(&attr, (size_t)mg_worker_stack);") \
        < r.index("failed = pthread_create(&handle, &attr, gs_thread_main, t);")
    host = re.sub(r"#ifdef MICROGOOSE\n[^#]*#endif\n", "", r)
    assert "mg_worker_stack" not in host
    assert mg.worker_native_stack(r) == r


def test_worker_native_stack_refuses_an_unknown_runtime():
    with pytest.raises(SystemExit):
        mg.worker_native_stack("pthread_create(&handle, NULL, gs_thread_main, t);\n")


@needs_goose
def test_an_esp32_worker_starts_through_the_pool(tmp_path):
    """On the ESP32s the runtime starts a worker through mg_worker_create,
    which can hand it a parked thread; every other build keeps
    pthread_create. The runtime's and a program's thread-locals are the
    ones checked for a parked thread's reuse."""
    rt = tmp_path / "rt.c"
    mg.generate_runtime(rt)
    r = rt.read_text(encoding="utf-8")
    assert mg.POOL_MARK in r[:800] and mg.NATIVE_MARK in r[:800]
    at = r.index("#if defined(MICROGOOSE) && defined(ESP_PLATFORM)\n")
    block = r[at:r.index("#endif\n", at)]
    assert "failed = mg_worker_create(&handle, &attr, gs_thread_main, t);" in block
    assert block.index("#else\n") < block.index(
        "failed = pthread_create(&handle, &attr, gs_thread_main, t);")
    assert r.count("mg_worker_create(&handle") == 1
    assert set(mg.thread_locals(r)) == mg.POOL_TLS_RUNTIME
    assert mg.worker_pool(r) == r
    src = tmp_path / "g.goose"
    src.write_text(GLOBALS_PROGRAM, encoding="utf-8")
    out = tmp_path / "g.c"
    mg.generate_program(src, out, 16 * 1024)
    c = out.read_text(encoding="utf-8")
    entries = re.findall(r"^static void gs_tmain_\w+\(uint8_t \*p\) \{\n((?:.*\n){12})", c, re.M)
    assert entries
    for e in entries:
        assert e.startswith("#if defined(MICROGOOSE) && defined(ESP_PLATFORM)\n")
        for name in mg.thread_locals(c):
            assert f"memset((void *)&{name}, 0, sizeof({name}));" in e


def test_worker_pool_refuses_an_unknown_runtime():
    with pytest.raises(SystemExit):
        mg.worker_pool("pthread_create(&handle, NULL, gs_thread_main, t);\n")


def test_worker_pool_stops_at_an_unchecked_thread_local():
    """A thread-local the pool's check hasn't seen would carry from one
    worker to the next on a parked thread: the build stops and names it."""
    c = ("#define GS_TLS __thread\n"
         "static GS_TLS gs_stack *gs_stks;\n"
         "static GS_TLS uintptr_t gs_native_lo, gs_native_hi;\n"
         "static GS_TLS int64_t gs_current_thread_id = -1;\n"
         "static GS_TLS int gs_new_cache = 3;\n" + mg.NATIVE_AT)
    assert mg.thread_locals(c) == {"gs_stks": None, "gs_native_lo": None, "gs_native_hi": None,
                                   "gs_current_thread_id": "-1", "gs_new_cache": "3"}
    with pytest.raises(SystemExit) as e:
        mg.worker_pool(c)
    assert "gs_new_cache" in str(e.value) and "gs_stks" not in str(e.value)
    mg.check_thread_locals(c.replace("gs_new_cache", "gs_stks"), mg.POOL_TLS_RUNTIME, "runtime")


def test_a_worker_starts_with_fresh_thread_locals():
    """A worker that a parked thread runs starts with the program's
    thread-locals at their initial values, as on a new thread: the reset
    opens each worker's entry, on the ESP32s only."""
    c = ("static GS_TLS int32_t gs_rf;\n"
         "static GS_TLS gs_stack *gs_fdst_1_0;\n"
         "static GS_TLS int64_t gs_lret_1_0 = -1, gs_other;\n"
         "static void gs_tmain_w_g(uint8_t *p);\n"
         "static void gs_tmain_w_g(uint8_t *p) {\n    gs_stack_block(0);\n}\n"
         "static void gs_tmain_v_g(uint8_t *p) {\n    v_g();\n}\n")
    f = mg.fresh_thread_locals(c)
    assert f.startswith(mg.FRESH_MARK)
    reset = ("#if defined(MICROGOOSE) && defined(ESP_PLATFORM)\n"
             "    /* As a new thread has them: a parked one may run this worker. */\n"
             "    memset((void *)&gs_fdst_1_0, 0, sizeof(gs_fdst_1_0));\n"
             "    gs_lret_1_0 = -1;\n"
             "    memset((void *)&gs_other, 0, sizeof(gs_other));\n"
             "    memset((void *)&gs_rf, 0, sizeof(gs_rf));\n"
             "#endif\n")
    assert f.count(reset) == 2
    assert "static void gs_tmain_w_g(uint8_t *p) {\n" + reset + "    gs_stack_block(0);" in f
    assert "static void gs_tmain_w_g(uint8_t *p);\nstatic" in f
    assert mg.fresh_thread_locals(f) == f
    assert mg.fresh_thread_locals("int x;\n") == mg.FRESH_MARK + "int x;\n"
    with pytest.raises(SystemExit):
        mg.fresh_thread_locals("static GS_TLS void (*gs_hook)(void);\n" + c)


def test_worker_stack_has_a_floor(tmp_path):
    """A native stack under 2 KB, or not a multiple of 16 bytes, stops the
    build before anything is written."""
    src = tmp_path / "p.goose"
    src.write_text("fn main() { print(1); }\n", encoding="utf-8")
    for target, size in (("s3", 1024), ("esp32", 4100), ("h7", 2000)):
        with pytest.raises(SystemExit) as e:
            mg.emit(src, 16 * 1024, False, target, worker_stack=size)
        assert "--worker-stack" in str(e.value)


@needs_goose
def test_sums_run_one_term_at_a_time(tmp_path):
    """Goose's in-order sums run one term at a time on a board. Where the
    compiler wrote a one-at-a-time copy after the blocks, the blocked copy's
    condition is false. Where it wrote the blocks alone, because the count is
    a whole number of them (`for k in 64` since Goose v2026.5), the blocked
    loop becomes that copy: `for (; k < N; k++)` with the term added straight
    to the sum. Other loop shapes are left alone."""
    src = tmp_path / "s.goose"
    src.write_text("var A: f32[64] = [0.5; 64];\n"
                   "var B: f32[64] = [0.25; 64];\n"
                   "fn dot() -> f32 {\n"
                   "    var s: f32 = 0.0;\n"
                   "    for k in 64 { s += A[k] * B[k]; }\n"
                   "    return s;\n"
                   "}\n"
                   "fn dot_n(n: i64) -> f32 {\n"
                   "    var s: f32 = 0.0;\n"
                   "    for k in n { s += A[k] * B[k]; }\n"
                   "    return s;\n"
                   "}\n"
                   "fn main() { print(dot(), dot_n(13)); }\n", encoding="utf-8")
    out = tmp_path / "s.c"
    raw = mg.generate_program(src, out, 16 * 1024)
    c = out.read_text(encoding="utf-8")
    shape = r"( *)/\* loop shape: sum terms in blocks of \d+ \*/\n *while \((.+)\) \{\n(?:\1 .*\n)*\1\}\n(.*)"
    blocked = [(cond, after.strip().startswith("for (; ")) for _, cond, after in re.findall(shape, raw)]
    assert blocked, "the compiler no longer restates this sum (implementation.md §6.12)"
    assert any(rest for _, rest in blocked), "no sum here has a one-at-a-time copy any more"
    assert mg.SUMS_MARK in c
    for cond, has_rest in blocked:
        if has_rest:
            assert f"while (0 && ({cond})) {{" in c
        else:                                   # the blocked loop is the whole sum
            n, k = re.fullmatch(r"(.+) - (\w+) >= \d+", cond).groups()
            assert f"for (; {k} < {n}; {k}++) {{" in c
    assert "sum terms in blocks of" not in re.sub(r".*run one at a time by microgoose.*", "", c)
    assert mg.plain_sums(c) == c


SUM_ALONE = """\
            k_g = 0;
            /* loop shape: sum terms in blocks of 8 */
            while (t6 - k_g >= 8) {
                gs_f32 t10[8];
                for (int64_t t9 = 0; t9 < 8; t9++, k_g++) {
                    t11 = gs_add_i64((gs_i64)(gs_mul_i64((gs_i64)(i_g), 32, gs_file0, 9)), k_g, gs_file0, 9);
                    t12 = gs_add_i64((gs_i64)(gs_mul_i64((gs_i64)(k_g), 32, gs_file0, 9)), j_g, gs_file0, 9);
                    t10[t9] = ((gs_f32)((gs_f32)(GS_GL->MA_g.e[t11])) * (gs_f32)(GS_GL->MB_g.e[t12]));
                }
                for (int64_t t13 = 0; t13 < 8; t13++) s_g = s_g + t10[t13];
            }
            GS_GL->MC_g.e[t14] = s_g;
"""


MATMUL_TERM = "((gs_f32)((gs_f32)(GS_GL->MA_g.e[t11])) * (gs_f32)(GS_GL->MB_g.e[t12]))"


def test_a_sum_in_blocks_alone_runs_one_term_at_a_time():
    """matmul_f32's inner sum as Goose v2026.5 writes it, and as microgoose
    rewrites it: the loop v2026.4 wrote for the terms after the blocks, with
    the term's own lines first, each term added to the sum as it is made."""
    assert mg.plain_sums(SUM_ALONE) == mg.SUMS_MARK + """\
            k_g = 0;
            /* loop shape: sum terms in blocks of 8, run one at a time by microgoose */
            for (; k_g < t6; k_g++) {
                t11 = gs_add_i64((gs_i64)(gs_mul_i64((gs_i64)(i_g), 32, gs_file0, 9)), k_g, gs_file0, 9);
                t12 = gs_add_i64((gs_i64)(gs_mul_i64((gs_i64)(k_g), 32, gs_file0, 9)), j_g, gs_file0, 9);
""" + f"                s_g = (s_g + (gs_f32)({MATMUL_TERM}));\n" + """\
            }
            GS_GL->MC_g.e[t14] = s_g;
"""


def test_a_wider_block_keeps_its_conversion():
    """mat_check's sum: f32 values into an f64 sum through an f64 block.
    Each term is converted to the block's type, as storing it there did."""
    widen = ("            int64_t t216 = 0;\n"
             "            /* loop shape: sum terms in blocks of 8 */\n"
             "            while ((1024) - t216 >= 8) {\n"
             "                gs_f64 t220[8];\n"
             "                for (int64_t t219 = 0; t219 < 8; t219++, t216++) {\n"
             "                    v_g = GS_GL->MC_g.e[t216];\n"
             "                    t220[t219] = v_g;\n"
             "                }\n"
             "                for (int64_t t221 = 0; t221 < 8; t221++) s_g_6 = s_g_6 + t220[t221];\n"
             "            }\n")
    assert mg.plain_sums(widen) == mg.SUMS_MARK + (
        "            int64_t t216 = 0;\n"
        "            /* loop shape: sum terms in blocks of 8, run one at a time by microgoose */\n"
        "            for (; t216 < (1024); t216++) {\n"
        "                v_g = GS_GL->MC_g.e[t216];\n"
        "                s_g_6 = (s_g_6 + (gs_f64)(v_g));\n"
        "            }\n")


def test_a_sum_in_blocks_of_another_shape_keeps_running():
    """A blocks-only loop microgoose doesn't recognise is never turned off:
    it runs as the compiler wrote it. So is one whose term reads the block's
    own counter, which the one-at-a-time loop wouldn't have."""
    alone = ("    /* loop shape: sum terms in blocks of 8 */\n    while (n - k >= 8) {\n"
             "        s = s + t[k];\n    }\n    r = s;\n")
    both = ("    /* loop shape: sum terms in blocks of 8 */\n    while (n - k >= 8) {\n"
            "        s = s + t[k];\n    }\n    for (; k < n; k++) {\n        s = s + a[k];\n    }\n")
    assert mg.plain_sums(alone) == mg.SUMS_MARK + alone
    assert "while (0 && (n - k >= 8)) {" in mg.plain_sums(both)
    own = SUM_ALONE.replace("* (gs_f32)(GS_GL->MB_g.e[t12]))", "* (gs_f32)(t9))")
    assert own != SUM_ALONE
    assert mg.plain_sums(own) == mg.SUMS_MARK + own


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


def test_console_shows_the_end_line_whole(capsys):
    """The end marker can arrive before the rest of its line; what comes
    after it must be printed, not only returned (QEMU once showed
    `[microgoose] program exited with c`)."""
    reads = iter([b"tick 4\n[microgoose] program exited with c", b"ode 0 (free heap 1)\n"])
    got = mg._drain(lambda: next(reads, b""), 5, until_end=True, echo=True)
    shown = capsys.readouterr().out
    assert got == shown == "tick 4\n[microgoose] program exited with code 0 (free heap 1)\n"


# ---- what the compiler's messages call the program ---------------------------
def test_errors_name_the_users_file_not_the_staged_copy(tmp_path, capsys):
    src = tmp_path / "main.goose"
    src.write_text("fn main() {\n    let x = 1\n    print(x);\n}\n", encoding="utf-8")
    with pytest.raises(SystemExit):
        mg.generate_program(src, tmp_path / "g.c", 16 * 1024,
                            shown_as={str(src): "lights/main.goose"})
    err = capsys.readouterr().err
    assert "lights/main.goose:3: error" in err and str(src) not in err


def test_shown_path_is_relative_inside_the_current_folder(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    assert mg.shown_path(tmp_path / "lights" / "main.goose") == "lights/main.goose"
    assert mg.shown_path(tmp_path.parent / "elsewhere.goose") == str(tmp_path.parent / "elsewhere.goose")


def test_runtime_errors_name_the_users_file(tmp_path):
    src = tmp_path / "main.goose"
    src.write_text("fn main() {\n    var xs: i32[>..] = [];\n    print(xs[5]);\n}\n",
                   encoding="utf-8")
    mg.generate_program(src, tmp_path / "g.c", 16 * 1024,
                        shown_as={src.as_posix(): "basics/main.goose"})
    c = (tmp_path / "g.c").read_text(encoding="utf-8")
    assert "basics/main.goose" in c and src.as_posix() not in c


def _host_cc() -> list[str] | None:
    if os.environ.get("CC"):
        return shlex.split(os.environ["CC"])
    for cc in ("gcc", "clang", "cc"):
        if shutil.which(cc):
            return [cc]
    return None


@needs_goose
def test_runtime_errors_name_a_windows_path_in_valid_c(tmp_path):
    """A file outside the current folder is shown by its absolute path, which
    on Windows has backslashes: in the C's string literal they must be escaped
    (an unescaped `\\U` is an error), and print as the user typed them."""
    src = tmp_path / "main.goose"
    src.write_text("fn main() {\n    var xs: i32[>..] = [];\n    print(xs[5]);\n}\n",
                   encoding="utf-8")
    shown = r'C:\Users\someone\new "lights"\main.goose'
    mg.generate_program(src, tmp_path / "g.c", 16 * 1024,
                        shown_as={str(src): shown, src.as_posix(): shown})
    c = (tmp_path / "g.c").read_text(encoding="utf-8")
    m = re.search(r'static const char gs_file0\[\] = ("(?:[^"\\\n]|\\.)*");', c)
    assert m, "the compiler no longer names the file in gs_file0"
    literal = m.group(1)
    assert re.fullmatch(r'"(?:[^"\\]|\\[\\"])*"', literal), literal   # every \ and " escaped
    assert literal == '"' + mg.c_string_escape(shown) + '"'
    assert str(src) not in c and src.as_posix() not in c
    cc = _host_cc()
    if cc is None:
        return
    exe = tmp_path / ("name.exe" if sys.platform == "win32" else "name")
    (tmp_path / "name.c").write_text(
        f"#include <stdio.h>\nstatic const char gs_file0[] = {literal};\n"
        "int main(void) { fputs(gs_file0, stdout); return 0; }\n", encoding="utf-8")
    b = subprocess.run([*cc, "-Wall", "-Werror", str(tmp_path / "name.c"), "-o", str(exe)],
                       capture_output=True, text=True)
    assert b.returncode == 0, b.stderr
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert r.stdout == shown


def test_name_users_files_escapes_only_inside_string_literals():
    c = ('/* Generated from C:\\stage\\main.goose. */\n'
         "static const char q = '\"';\n"
         'static const char gs_file0[] = "C:/stage/main.goose";\n'
         '// C:/stage/main.goose\n')
    shown = r"D:\work\main.goose"
    got = mg.name_users_files(c, {"C:\\stage\\main.goose": shown, "C:/stage/main.goose": shown})
    assert got == ('/* Generated from D:\\work\\main.goose. */\n'
                   "static const char q = '\"';\n"
                   'static const char gs_file0[] = "D:\\\\work\\\\main.goose";\n'
                   '// D:\\work\\main.goose\n')


def test_every_targets_project_ships_in_the_package():
    import tomllib
    wheel = tomllib.loads((ROOT / "pyproject.toml").read_text(encoding="utf-8"))
    shipped = wheel["tool"]["hatch"]["build"]["targets"]["wheel"]["force-include"]
    for t, v in mg.TARGETS.items():
        rel = v["project"].relative_to(mg.WS).as_posix()
        assert rel in mg.TEMPLATE_DIRS, t
        assert shipped.get(rel) == f"microgoose/templates/{rel}", t


def test_missing_hal_names_the_mcu_functions_a_port_lacks(tmp_path):
    (tmp_path / "src").mkdir()
    (tmp_path / "src/port.c").write_text(
        "int64_t mg_millis(void) { return 0; }\n"
        "void mg_pin_write(int32_t pin,\n                  int32_t level) { }\n"
        "void mg_pin_read(int32_t pin);\n", encoding="utf-8")
    (tmp_path / "src/app.c").write_text("void mg_rgb(int r) { }\n", encoding="utf-8")
    c = ("gs_i64 mg_millis(void);\nvoid mg_pin_write(gs_i32, gs_i32);\ngs_i32 mg_pin_read(gs_i32);\n"
         "void mg_rgb(gs_i32, gs_i32, gs_i32);\n")
    assert mg.missing_hal(c, tmp_path) == ["pin_read", "rgb"]
    assert mg.missing_hal("int main(void) { return 0; }\n", tmp_path) == []
