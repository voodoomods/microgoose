#!/bin/bash
# After the full matrix (chainF.sh) lets go of a board: the suite on main as
# the branch found it (BEFORE), for the section's "before" on the ESP32s,
# and the suite's program once with the memory probe (memprobe.py) on the
# change's code (REV).
BEFORE=$1
REV=$2
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
WTW="~/Projects/microgoose/.claude/worktrees"
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs9"
mkdir -p "$OUT"
port() { case $1 in s3) echo COM5;; esp32) echo COM3;; esac; }
bench1() {  # worktree board tag, then bench/run.py flags
    local wt=$1 b=$2 tag=$3; shift 3
    local log="$OUT/suite-$b-$tag.log"
    (cd "$WT/$wt" && MG_PORT=$(port $b) timeout 3600 python bench/run.py --target $b --impl goose --boots 5 "$@" > "$log" 2>&1; echo "exit $?" >> "$log")
    sleep 10
}
probe1() {  # worktree board tag [flags]
    local wt=$1 b=$2 tag=$3; shift 3
    local log="$OUT/suite-probe-$b-$tag.log"
    echo "[probe] $wt $(git -C "$WT/$wt" log --oneline -1 | cut -c1-7) with memprobe.py $*" > "$log"
    (cd "$WT/$wt" && MG_PORT=$(port $b) PYTHONPATH=. timeout 1500 python -m microgoose run bench/goose/bench.goose --target $b "$@" --seconds 300 >> "$log" 2>&1; echo "exit $?" >> "$log")
    sleep 10
}
one() {  # worktree board
    until [ -f "$SP/runs8/$2.done" ]; do sleep 15; done
    git -C "$WT/$1" checkout -q --detach $BEFORE || { echo "$2 checkout failed" >> "$OUT/progress"; return; }
    bench1 $1 $2 before --dir before --label main
    if [ $2 = esp32 ]; then
        bench1 $1 $2 before-timers --only timers --dir before --label main-timers
        bench1 $1 $2 before-faults --only faults --dir before --label main-faults
    fi
    echo "$2 before suite $(date +%T)" >> "$OUT/progress"
    git -C "$WT/$1" checkout -q --detach $REV || { echo "$2 checkout failed" >> "$OUT/progress"; return; }
    python "$SP/memprobe.py" "$WTW/$1" >> "$OUT/progress" 2>&1
    git -C "$WT/$1" diff > "$OUT/experiment-$2-$REV.patch"
    probe1 $1 $2 after
    if [ $2 = esp32 ]; then
        probe1 $1 $2 after-worker-reserve-4k --worker-reserve 4K
    fi
    git -C "$WT/$1" checkout -q -- components/microgoose/mg_compat.c components/microgoose/mg_main.c
    echo "$2 probe $(date +%T), $(git -C "$WT/$1" status --short | grep -v '^??' | wc -l) tracked files changed" >> "$OUT/progress"
    touch "$OUT/$2.done"
}
(one timer-main s3) &
(one timer-vary esp32) &
wait
echo done > "$OUT/chainB.done"
