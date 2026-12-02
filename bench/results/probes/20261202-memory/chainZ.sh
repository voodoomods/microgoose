#!/bin/bash
# Last runs for section 9. The new tests in their final form on main
# (BEFORE), where only their first versions ran: worker_globals on the S3
# and the WROOM, low_heap on the WROOM. Then, on the WROOM, the suite's
# program once more with the memory probe at the change's last code (REV)
# and 4 KB worker stacks, for the heap's lowest point over a whole run.
# BEFORE's build tool keeps a generated runtime that REV patched, so that
# git-ignored file is deleted before each BEFORE build.
BEFORE=$1
REV=$2
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs13"
NEW="$SP/st3"
mkdir -p "$OUT"
port() { case $1 in s3) echo COM5;; esp32) echo COM3;; esac; }
new1() {  # worktree board tag program [args...]
    local wt=$1 b=$2 tag=$3 p=$4; shift 4
    local log="$OUT/$p-$b-$tag.log"
    echo "[new] $wt $(git -C "$WT/$wt" log --oneline -1 | cut -c1-7), the test as in st3 $*" > "$log"
    (cd "$NEW" && MG_PORT=$(port $b) PYTHONPATH="$WT/$wt" timeout 1500 python -m microgoose run $p.goose "$@" --target $b >> "$log" 2>&1; echo "exit $?" >> "$log")
    sleep 10
}
s3() {
    rm -f ~/Projects/microgoose/.claude/worktrees/timer-main/components/microgoose/goose_runtime.c
    git -C "$WT/timer-main" checkout -q --detach $BEFORE || return
    new1 timer-main s3 main worker_globals --seconds 40
    git -C "$WT/timer-main" checkout -q --detach $REV
    echo "s3 done $(date +%T), $(git -C "$WT/timer-main" status --short | grep -v '^??' | wc -l) tracked files changed" >> "$OUT/progress"
}
wroom() {
    until [ -f "$SP/runs12/esp32.done" ]; do sleep 15; done
    rm -f ~/Projects/microgoose/.claude/worktrees/timer-vary/components/microgoose/goose_runtime.c
    git -C "$WT/timer-vary" checkout -q --detach $BEFORE || return
    new1 timer-vary esp32 main worker_globals --seconds 40
    new1 timer-vary esp32 main low_heap --seconds 90 --include low_heap.h
    git -C "$WT/timer-vary" checkout -q --detach $REV
    python "$SP/memprobe.py" "~/Projects/microgoose/.claude/worktrees/timer-vary" >> "$OUT/progress" 2>&1
    git -C "$WT/timer-vary" diff > "$OUT/experiment-esp32-$REV.patch"
    local log="$OUT/suite-probe-esp32-$REV-worker-reserve-4k.log"
    echo "[probe] timer-vary $(git -C "$WT/timer-vary" log --oneline -1 | cut -c1-7) with memprobe.py --worker-reserve 4K" > "$log"
    (cd "$WT/timer-vary" && MG_PORT=COM3 PYTHONPATH=. timeout 1500 python -m microgoose run bench/goose/bench.goose --target esp32 --worker-reserve 4K --seconds 300 >> "$log" 2>&1; echo "exit $?" >> "$log")
    git -C "$WT/timer-vary" checkout -q -- components/microgoose/mg_compat.c components/microgoose/mg_main.c
    echo "esp32 done $(date +%T), $(git -C "$WT/timer-vary" status --short | grep -v '^??' | wc -l) tracked files changed" >> "$OUT/progress"
}
(s3) &
(wroom) &
wait
touch "$OUT/chainZ.done"
