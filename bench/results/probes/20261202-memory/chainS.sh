#!/bin/bash
# The S3 at $1: worker_globals (as built, and with 4 KB worker stacks),
# spawn_costs, and the suite at the defaults and with 4 KB worker stacks.
REV=$1
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs6"
mkdir -p "$OUT" "$SP/sts"
cp "$WT/timer-work/tests/stress/worker_globals.goose" "$SP/sts/"
W=timer-main
B=s3
prog() { # dir program seconds tag [include] [extra flags]
  local log="$OUT/$2-$B-$4.log"
  echo "[run] $W $(git -C "$WT/$W" log --oneline -1 | cut -c1-7) $2 $6" > "$log"
  local inc=""
  [ -n "$5" ] && inc="--include $5"
  (cd "$1" && MG_PORT=COM5 PYTHONPATH="$WT/$W" timeout 900 python -m microgoose run $2.goose --target $B $inc $6 --seconds $3 >> "$log" 2>&1; echo "exit $?" >> "$log")
  sleep 8
}
suite() { # tag, then bench/run.py flags
  local tag=$1; shift
  (cd "$WT/$W" && MG_PORT=COM5 python bench/run.py --target $B --impl goose --boots 5 "$@" > "$OUT/suite-$B-$tag.log" 2>&1; echo "exit $?" >> "$OUT/suite-$B-$tag.log")
  sleep 8
}
git -C "$WT/$W" checkout -q --detach $REV
prog "$SP/sts" worker_globals 40 after
prog "$SP/sts" worker_globals 40 after-wr4k "" "--worker-reserve 4K"
prog "$WT/$W/tests/stress" spawn_costs 120 after spawn_costs.h
suite after-defaults --dir dev --label defaults
suite after-wr4k --worker-reserve 4K --dir dev --label wr4k
echo "s3 done $(date +%T) $(git -C "$WT/$W" status --short | grep -v '^??' | wc -l) changed" >> "$OUT/progress"
echo done > "$OUT/chainS.done"
