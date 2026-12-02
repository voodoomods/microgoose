#!/bin/bash
# Step A (a worker's globals): worker_globals and spawn_costs before
# (1a8cf86) and after ($1), then the suite, 5 boots, on both boards.
REV=$1
BEFORE=1a8cf86
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs2"
mkdir -p "$OUT" "$SP/wg"
cp "$WT/timer-work/tests/stress/worker_globals.goose" "$SP/wg/"
port() { case $1 in s3) echo COM5;; esp32) echo COM3;; esac; }
prog() { # worktree board dir program seconds tag [include]
  local log="$OUT/$4-$2-$6.log"
  echo "[run] $1 $(git -C "$WT/$1" log --oneline -1 | cut -c1-7) $4" > "$log"
  local inc=""
  [ -n "$7" ] && inc="--include $7"
  (cd "$3" && MG_PORT=$(port $2) PYTHONPATH="$WT/$1" timeout 1200 python -m microgoose run $4.goose --target $2 $inc --seconds $5 >> "$log" 2>&1; echo "exit $?" >> "$log")
  sleep 8
}
one() { # worktree board
  git -C "$WT/$1" checkout -q -- components/microgoose/mg_compat.c components/microgoose/mg_main.c
  git -C "$WT/$1" checkout -q --detach $BEFORE
  prog $1 $2 "$SP/wg" worker_globals 40 before
  prog $1 $2 "$WT/$1/tests/stress" spawn_costs 120 before spawn_costs.h
  echo "$2 before done $(date +%T)" >> "$OUT/progress"
  git -C "$WT/$1" checkout -q --detach $REV
  prog $1 $2 "$SP/wg" worker_globals 40 after
  prog $1 $2 "$WT/$1/tests/stress" spawn_costs 120 after spawn_costs.h
  echo "$2 after done $(date +%T)" >> "$OUT/progress"
  (cd "$WT/$1" && MG_PORT=$(port $2) python bench/run.py --target $2 --impl goose --boots 5 > "$OUT/suite-$2.log" 2>&1; echo "exit $?" >> "$OUT/suite-$2.log")
  echo "$2 suite done $(date +%T) $(git -C "$WT/$1" status --short | grep -v '^??' | wc -l) changed" >> "$OUT/progress"
}
(one timer-main s3) &
(one timer-vary esp32) &
wait
echo done > "$OUT/chainA.done"
