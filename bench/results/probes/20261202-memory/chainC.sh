#!/bin/bash
# Step C on the WROOM: low_heap and the suite with 4 KB worker stacks before
# the floor ($1) and after ($2); after, the other probes and the suite at
# the defaults too.
BEFORE=$1
REV=$2
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs4"
mkdir -p "$OUT" "$SP/st"
cp "$WT/timer-work/tests/stress/low_heap.goose" "$WT/timer-work/tests/stress/low_heap.h" \
   "$WT/timer-work/tests/stress/heap_needs.goose" "$WT/timer-work/tests/stress/worker_globals.goose" "$SP/st/"
W=timer-vary
B=esp32
prog() { # program seconds tag [include] [extra flags]
  local log="$OUT/$1-$B-$3.log"
  echo "[run] $W $(git -C "$WT/$W" log --oneline -1 | cut -c1-7) $1 $5" > "$log"
  local inc=""
  [ -n "$4" ] && inc="--include $4"
  (cd "$SP/st" && MG_PORT=COM3 PYTHONPATH="$WT/$W" timeout 1200 python -m microgoose run $1.goose --target $B $inc $5 --seconds $2 >> "$log" 2>&1; echo "exit $?" >> "$log")
  sleep 8
}
suite() { # tag, then bench/run.py flags
  local tag=$1; shift
  (cd "$WT/$W" && MG_PORT=COM3 python bench/run.py --target $B --impl goose --boots 5 "$@" > "$OUT/suite-$B-$tag.log" 2>&1; echo "exit $?" >> "$OUT/suite-$B-$tag.log")
  sleep 8
}
git -C "$WT/$W" checkout -q --detach $BEFORE
prog low_heap 60 before low_heap.h
suite before-wr4k --worker-reserve 4K --dir dev --label before-floor-wr4k
echo "before done $(date +%T)" >> "$OUT/progress"
git -C "$WT/$W" checkout -q --detach $REV
prog low_heap 60 after low_heap.h
prog low_heap 60 after-wr4k low_heap.h "--worker-reserve 4K"
prog heap_needs 60 after
prog worker_globals 40 after
suite after-defaults --dir dev --label defaults
suite after-wr4k --worker-reserve 4K --dir dev --label wr4k
echo "after done $(date +%T) $(git -C "$WT/$W" status --short | grep -v '^??' | wc -l) changed" >> "$OUT/progress"
echo done > "$OUT/chainC.done"
