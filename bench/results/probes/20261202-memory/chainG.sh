#!/bin/bash
# Section 9, the "after" runs at the change's last code commit (REV, with a
# spawn's native stack waiting for finished workers): the stress programs,
# the new tests, the suite and the conformance samples, on the S3
# (timer-main, COM5) and the WROOM (timer-vary, COM3). The "before" runs
# are chainF.sh's. On the WROOM, low_heap's new rounds run first at PREV,
# the commit before the wait, to show what they do without it; and the
# suite with 4 KB worker stacks runs 10 more boots, since 1 boot in 5
# failed at PREV. The H7 isn't here: REV changes only the ESP32 port and
# test programs, and its ST-Link stopped answering.
PREV=$1
REV=$2
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs12"
NEW="$SP/st3"
mkdir -p "$OUT" "$NEW"
for f in worker_globals.goose low_heap.goose low_heap.h heap_needs.goose; do
  cp "$WT/timer-work/tests/stress/$f" "$NEW/"
done
cp "$SP/gn/gl_none.goose" "$SP/gn/gl_none_write.goose" "$SP/gn/gl_none.h" "$NEW/"
TESTS=$(git -C "$WT/timer-work" log --oneline -1 -- tests/stress | cut -c1-7)

port() { case $1 in s3) echo COM5;; esp32) echo COM3;; esac; }
mgrun() {  # worktree board log dir program args...
    local wt=$1 b=$2 log=$3 dir=$4; shift 4
    (cd "$dir" && MG_PORT=$(port $b) PYTHONPATH="$WT/$wt" timeout 1500 python -m microgoose run "$@" --target $b >> "$log" 2>&1; echo "exit $?" >> "$log")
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
bench1() {  # worktree board tag, then bench/run.py flags
    local wt=$1 b=$2 tag=$3; shift 3
    local log="$OUT/suite-$b-$tag.log"
    (cd "$WT/$wt" && MG_PORT=$(port $b) timeout 3600 python bench/run.py --target $b --impl goose "$@" > "$log" 2>&1; echo "exit $?" >> "$log")
    sleep 10
}
conf() {  # worktree board
    local log="$OUT/conformance-$2-after.log"
    (cd "$WT/$1" && MG_PORT=$(port $2) timeout 3000 python tests/conformance.py --target $2 > "$log" 2>&1; echo "exit $?" >> "$log")
    sleep 10
}
one() {  # worktree board
    if [ $2 = esp32 ]; then
        until [ -f "$SP/runs11/chainW.done" ]; do sleep 15; done
        git -C "$WT/$1" checkout -q --detach $PREV || { echo "$2 checkout failed" >> "$OUT/progress"; return; }
        new1 $1 $2 before-the-wait low_heap --seconds 90 --include low_heap.h
        new1 $1 $2 before-the-wait-worker-reserve-4k low_heap --seconds 90 --include low_heap.h --worker-reserve 4K
        echo "$2 low_heap at $PREV $(date +%T)" >> "$OUT/progress"
    fi
    git -C "$WT/$1" checkout -q --detach $REV || { echo "$2 checkout failed" >> "$OUT/progress"; return; }
    if [ $2 = esp32 ]; then
        new1 $1 $2 after low_heap --seconds 90 --include low_heap.h
        new1 $1 $2 after-worker-reserve-4k low_heap --seconds 90 --include low_heap.h --worker-reserve 4K
        new1 $1 $2 after heap_needs --seconds 60
        echo "$2 low_heap at $REV $(date +%T)" >> "$OUT/progress"
    fi
    new1 $1 $2 after worker_globals --seconds 40
    new1 $1 $2 after-worker-reserve-4k worker_globals --seconds 40 --worker-reserve 4K
    echo "$2 new tests $(date +%T)" >> "$OUT/progress"
    case $2 in
      s3) bench1 $1 $2 after --boots 5;;
      esp32)
        bench1 $1 $2 after --boots 5
        bench1 $1 $2 after-timers --boots 5 --only timers
        bench1 $1 $2 after-faults --boots 5 --only faults
        bench1 $1 $2 after-worker-reserve-4k --boots 5 --worker-reserve 4K --label worker-reserve-4k
        bench1 $1 $2 after-worker-reserve-4k-10-boots --boots 10 --worker-reserve 4K --dir dev --label worker-reserve-4k-10-boots;;
    esac
    echo "$2 suite $(date +%T)" >> "$OUT/progress"
    stress $1 $2 after; echo "$2 stress after $(date +%T)" >> "$OUT/progress"
    new1 $1 $2 after gl_none --seconds 20 --include gl_none.h
    new1 $1 $2 after gl_none_write --seconds 20 --include gl_none.h
    conf $1 $2; echo "$2 conformance $(date +%T)" >> "$OUT/progress"
    echo "$2 done, $(git -C "$WT/$1" status --short | grep -v '^??' | wc -l) tracked files changed" >> "$OUT/progress"
    touch "$OUT/$2.done"
}
(one timer-main s3) &
(one timer-vary esp32) &
wait
echo done > "$OUT/chainG.done"
