#!/bin/bash
# The H7: worker_globals and spawn_costs before ($1) and after ($2), then
# the suite after, and what an access at MG_GL_NONE does.
BEFORE=$1
REV=$2
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs5"
mkdir -p "$OUT" "$SP/sth"
cp "$WT/timer-work/tests/stress/worker_globals.goose" "$SP/sth/"
W=clock-main
B=h7
prog() { # dir program seconds tag [include] [extra flags]
  local log="$OUT/$2-$B-$4.log"
  echo "[run] $W $(git -C "$WT/$W" log --oneline -1 | cut -c1-7) $2 $6" > "$log"
  local inc=""
  [ -n "$5" ] && inc="--include $5"
  (cd "$1" && PYTHONPATH="$WT/$W" timeout 900 python -m microgoose run $2.goose --target $B $inc $6 --seconds $3 >> "$log" 2>&1; echo "exit $?" >> "$log")
  sleep 10
}
git -C "$WT/$W" checkout -q --detach $BEFORE
prog "$SP/sth" worker_globals 40 before
prog "$WT/$W/tests/stress" spawn_costs 120 before spawn_costs.h
echo "h7 before done $(date +%T)" >> "$OUT/progress"
git -C "$WT/$W" checkout -q --detach $REV
prog "$SP/sth" worker_globals 40 after
prog "$SP/sth" worker_globals 40 after-wr1k "" "--worker-reserve 1024"
prog "$WT/$W/tests/stress" spawn_costs 120 after spawn_costs.h
prog "$SP/gn" gl_none 20 after gl_none.h
(cd "$WT/$W" && python bench/run.py --target $B --impl goose --boots 5 > "$OUT/suite-$B-after.log" 2>&1; echo "exit $?" >> "$OUT/suite-$B-after.log")
echo "h7 after done $(date +%T) $(git -C "$WT/$W" status --short | grep -v '^??' | wc -l) changed" >> "$OUT/progress"
echo done > "$OUT/chainH.done"
