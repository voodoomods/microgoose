#!/bin/bash
# Section 9, the full matrix. Each board builds in its own worktree, with
# paths of one length: the S3 (COM5) in timer-main, the WROOM (COM3) in
# timer-vary, the H7 (ST-Link) in clock-main. Stress programs run before
# (BEFORE, main as the branch found it) and after (REV, the change's code);
# the new tests come from timer-work's tests/stress as committed at TESTS.
# Then the suite and the conformance samples at REV. One job per worktree;
# a board is never shared; nothing here drives a pin of two boards at once.
BEFORE=$1
REV=$2
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs8"
NEW="$SP/st2"
mkdir -p "$OUT" "$NEW"
for f in worker_globals.goose low_heap.goose low_heap.h heap_needs.goose; do
  cp "$WT/timer-work/tests/stress/$f" "$NEW/"
done
cp "$SP/gn/gl_none.goose" "$SP/gn/gl_none_write.goose" "$SP/gn/gl_none.h" "$NEW/"
TESTS=$(git -C "$WT/timer-work" log --oneline -1 -- tests/stress | cut -c1-7)

port() { case $1 in s3) echo COM5;; esp32) echo COM3;; *) echo "";; esac; }
mgrun() {  # worktree board log dir program args...
    local wt=$1 b=$2 log=$3 dir=$4; shift 4
    local p=$(port $b)
    if [ -n "$p" ]; then
        (cd "$dir" && MG_PORT=$p PYTHONPATH="$WT/$wt" timeout 1500 python -m microgoose run "$@" --target $b >> "$log" 2>&1; echo "exit $?" >> "$log")
    else
        (cd "$dir" && PYTHONPATH="$WT/$wt" timeout 1500 python -m microgoose run "$@" --target $b >> "$log" 2>&1; echo "exit $?" >> "$log")
    fi
    sleep 10
}
head1() { echo "[$1] $2 $(git -C "$WT/$2" log --oneline -1 | cut -c1-7)$3" > "$4"; }
STRESS="sync_stress:sync_stress.h qnode_stress:qnode_stress.h spawn_costs:spawn_costs.h pingpong_costs:pingpong_costs.h abort_records: spawn_reclaim: region_shrink: clock_costs:clock_costs.h delay_early:delay_early.h"
stress() {  # worktree board tag
    for item in $STRESS; do
        local p=${item%%:*} h=${item#*:} inc=""
        [ -n "$h" ] && inc="--include $h"
        case $p in pingpong_costs|clock_costs|delay_early) inc="$inc --seconds 60";; esac
        local log="$OUT/$p-$2-$3.log"
        head1 stress $1 "" "$log"
        mgrun $1 $2 "$log" "$WT/$1/tests/stress" "$p.goose" $inc
    done
}
new1() {  # worktree board tag program [args...]
    local wt=$1 b=$2 tag=$3 p=$4; shift 4
    local log="$OUT/$p-$b-$tag.log"
    head1 new $wt ", the test as of $TESTS $*" "$log"
    mgrun $wt $b "$log" "$NEW" "$p.goose" "$@"
}
newtests() {  # worktree board
    new1 $1 $2 after worker_globals --seconds 40
    if [ $2 = h7 ]; then
        new1 $1 $2 after-worker-reserve-1k worker_globals --seconds 40 --worker-reserve 1024
    else
        new1 $1 $2 after-worker-reserve-4k worker_globals --seconds 40 --worker-reserve 4K
    fi
    new1 $1 $2 after gl_none --seconds 20 --include gl_none.h
    new1 $1 $2 after gl_none_write --seconds 20 --include gl_none.h
    if [ $2 = esp32 ]; then
        new1 $1 $2 after low_heap --seconds 60 --include low_heap.h
        new1 $1 $2 after-worker-reserve-4k low_heap --seconds 60 --include low_heap.h --worker-reserve 4K
        new1 $1 $2 after heap_needs --seconds 60
    fi
}
bench1() {  # worktree board tag, then bench/run.py flags
    local wt=$1 b=$2 tag=$3; shift 3
    local p=$(port $b) log="$OUT/suite-$b-$tag.log"
    if [ -n "$p" ]; then
        (cd "$WT/$wt" && MG_PORT=$p timeout 3600 python bench/run.py --target $b --impl goose --boots 5 "$@" > "$log" 2>&1; echo "exit $?" >> "$log")
    else
        (cd "$WT/$wt" && timeout 3600 python bench/run.py --target $b --impl goose --boots 5 "$@" > "$log" 2>&1; echo "exit $?" >> "$log")
    fi
    sleep 10
}
conf() {  # worktree board
    local p=$(port $2) log="$OUT/conformance-$2-after.log"
    if [ -n "$p" ]; then
        (cd "$WT/$1" && MG_PORT=$p timeout 3000 python tests/conformance.py --target $2 > "$log" 2>&1; echo "exit $?" >> "$log")
    else
        (cd "$WT/$1" && timeout 3000 python tests/conformance.py --target $2 > "$log" 2>&1; echo "exit $?" >> "$log")
    fi
    sleep 10
}
one() {  # worktree board
    git -C "$WT/$1" checkout -q --detach $BEFORE || { echo "$2 checkout failed" >> "$OUT/progress"; return; }
    stress $1 $2 before; echo "$2 stress before $(date +%T)" >> "$OUT/progress"
    git -C "$WT/$1" checkout -q --detach $REV || { echo "$2 checkout failed" >> "$OUT/progress"; return; }
    stress $1 $2 after; echo "$2 stress after $(date +%T)" >> "$OUT/progress"
    newtests $1 $2; echo "$2 new tests $(date +%T)" >> "$OUT/progress"
    case $2 in
      s3) bench1 $1 $2 after;;
      esp32)
        bench1 $1 $2 after
        bench1 $1 $2 after-timers --only timers
        bench1 $1 $2 after-faults --only faults
        bench1 $1 $2 after-worker-reserve-4k --worker-reserve 4K --label worker-reserve-4k;;
      h7) ;;   # its suite at REV is already in the worktree
    esac
    echo "$2 suite $(date +%T)" >> "$OUT/progress"
    conf $1 $2; echo "$2 conformance $(date +%T)" >> "$OUT/progress"
    echo "$2 done, $(git -C "$WT/$1" status --short | grep -v '^??' | wc -l) tracked files changed" >> "$OUT/progress"
    touch "$OUT/$2.done"
}
(one timer-main s3) &
(one timer-vary esp32) &
(one clock-main h7) &
wait
echo done > "$OUT/chainF.done"
