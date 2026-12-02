#!/bin/bash
# The H7's board runs that section 9 still owed, after its ST-Link was
# replugged: the stress programs and the new tests at the branch's head
# (REV; the H7's code there is f1fc54f's), then the conformance samples one
# at a time. Every flash is followed by a pause, and the chain stops at the
# first run the ST-Link doesn't answer: it wedged before under back-to-back
# flashes.
REV=$1
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs14"
PAUSE=20
mkdir -p "$OUT"
W=clock-main
git -C "$WT/$W" checkout -q --detach $REV || { echo "checkout failed" >> "$OUT/progress"; exit 1; }
down() { grep -a -q "unable to connect\|openocd exited\|VID:PID 0000:0000" "$1"; }
run1() {  # dir program tag [flags]
    local dir=$1 p=$2 tag=$3; shift 3
    local log="$OUT/$p-h7-$tag.log"
    echo "[h7] $W $(git -C "$WT/$W" log --oneline -1 | cut -c1-7) $p $*" > "$log"
    (cd "$dir" && PYTHONPATH="$WT/$W" timeout 900 python -m microgoose run $p.goose --target h7 "$@" >> "$log" 2>&1; echo "exit $?" >> "$log")
    echo "$p $tag $(date +%T) $(grep -a '^@done\|^@pass\|^@FAIL\|runtime error\|Fault' "$log" | tail -1 | cut -c1-80)" >> "$OUT/progress"
    if down "$log"; then echo "ST-Link down at $p" >> "$OUT/progress"; touch "$OUT/chainH2.done"; exit 1; fi
    sleep $PAUSE
}
ST="$WT/$W/tests/stress"
run1 "$ST" pingpong_costs after --include pingpong_costs.h --seconds 60
run1 "$ST" clock_costs after --include clock_costs.h --seconds 60
run1 "$ST" delay_early after --include delay_early.h --seconds 60
run1 "$ST" spawn_costs after --include spawn_costs.h
run1 "$ST" abort_records after
run1 "$ST" spawn_reclaim after
run1 "$ST" region_shrink after
run1 "$ST" worker_globals after --seconds 40
run1 "$ST" worker_globals after-worker-reserve-1k --seconds 40 --worker-reserve 1024
run1 "$SP/st3" gl_none_write after --seconds 20 --include gl_none.h
echo "stress done $(date +%T)" >> "$OUT/progress"
for s in 01_tour 03_strings 04_errors 05_shapes 06_functions 08_bignum 10_sudoku 11_maze 12_huffman 13_linked_list 14_bst 15_word_freq 16_records 17_calc 18_json 19_vm 20_life 23_mandelbrot_threads 24_call_c 25_serialize 26_file_tree 32_pool_worker_snapshots; do
    log="$OUT/conformance-h7-one-$s.log"
    (cd "$WT/$W" && timeout 600 python tests/conformance.py --target h7 $s > "$log" 2>&1; echo "exit $?" >> "$log")
    grep -a "^$s " "$log" | cut -c1-110 >> "$OUT/conformance-h7-after.log"
    echo "conformance $s $(date +%T) $(grep -a "^$s " "$log" | cut -c18-40)" >> "$OUT/progress"
    if down "$log"; then echo "ST-Link down at conformance $s" >> "$OUT/progress"; touch "$OUT/chainH2.done"; exit 1; fi
    sleep $PAUSE
done
echo "conformance done $(date +%T), $(git -C "$WT/$W" status --short | grep -v '^??' | wc -l) tracked files changed" >> "$OUT/progress"
touch "$OUT/chainH2.done"
