#!/bin/bash
# The H7's ST-Link stopped answering during the full matrix (VID:PID
# 0000:0000; it needs replugging). What doesn't need the chip's own clock
# runs in Renode instead, at the change's code: the new test and the
# stress programs the board didn't get to. Renode has no cycle counter, so
# the ones that time something (pingpong_costs, clock_costs, delay_early,
# spawn_costs) can't run there.
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
export MG_RENODE='~\AppData\Local\Temp\claude\d8b95095443356ee\1d12a783-6695-4d62-b402-7dc74f4a71f4\scratchpad\renode.bat'
OUT="$SP/runs10"
W=clock-main
run1() {  # dir program tag [flags]
    local dir=$1 p=$2 tag=$3; shift 3
    local log="$OUT/$p-h7-renode-$tag.log"
    echo "[renode] $W $(git -C "$WT/$W" log --oneline -1 | cut -c1-7) $p $*" > "$log"
    (cd "$dir" && PYTHONPATH="$WT/$W" timeout 900 python -m microgoose run $p.goose --target h7 --emulate "$@" >> "$log" 2>&1; echo "exit $?" >> "$log")
    sleep 5
    echo "$p $tag $(date +%T) $(grep -a '^@done\|^@pass\|^@FAIL\|runtime error' "$log" | tail -1 | cut -c1-80)" >> "$OUT/progress"
}
run1 "$SP/st2" worker_globals after --seconds 120
run1 "$SP/st2" worker_globals after-worker-reserve-1k --seconds 120 --worker-reserve 1024
run1 "$WT/$W/tests/stress" abort_records after --seconds 300
run1 "$WT/$W/tests/stress" spawn_reclaim after --seconds 120
run1 "$WT/$W/tests/stress" region_shrink after --seconds 60
touch "$OUT/chainE.done"
