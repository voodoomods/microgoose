#!/bin/bash
# The WROOM's spawn probe read 202 us at the first step (ce78e82) and 276
# at the change's code (f1fc54f), where the suite's spawn_wait read 214 and
# 206 to 212. Which is it: the code, or where a build puts it? After the
# other chains let go of the WROOM: spawn_costs at each step's commit again,
# then at f1fc54f with step C's file put back to the step before, and with
# 12 nops added to mmap() and nothing else changed.
SP="~/AppData/Local/Temp/claude/d8b95095443356ee/1d12a783-6695-4d62-b402-7dc74f4a71f4/scratchpad/mem"
WT=~/Projects/microgoose/.claude/worktrees
export GOOSE=~/Projects/microgoose/tools/goose/goose-v2026.4-windows-x64/goose.exe
OUT="$SP/runs11"
mkdir -p "$OUT"
W=timer-vary
until [ -f "$SP/runs9/esp32.done" ]; do sleep 15; done
run1() {  # tag
    local log="$OUT/spawn_costs-esp32-$1.log"
    echo "[ab] $W $(git -C "$WT/$W" log --oneline -1 | cut -c1-7) $1, $(git -C "$WT/$W" status --short | grep -v '^??' | wc -l) tracked files changed" > "$log"
    git -C "$WT/$W" diff >> "$log"
    (cd "$WT/$W/tests/stress" && MG_PORT=COM3 PYTHONPATH="$WT/$W" timeout 1500 python -m microgoose run spawn_costs.goose --include spawn_costs.h --target esp32 >> "$log" 2>&1; echo "exit $?" >> "$log")
    sleep 10
    echo "$1 $(date +%T) $(grep -a '^@spawn' "$log" | tr '\n' ' ' | cut -c1-150)" >> "$OUT/progress"
}
# ce78e82's build tool keeps a runtime that a later commit patched: delete it.
rm -f ~/Projects/microgoose/.claude/worktrees/timer-vary/components/microgoose/goose_runtime.c
git -C "$WT/$W" checkout -q --detach ce78e82 && run1 ce78e82-again
git -C "$WT/$W" checkout -q --detach 784b4f1 && run1 784b4f1
git -C "$WT/$W" checkout -q --detach f1fc54f && run1 f1fc54f-again
# step C's file as it was the step before
git -C "$WT/$W" checkout -q 784b4f1 -- components/microgoose/mg_compat.c && run1 f1fc54f-without-floor
git -C "$WT/$W" checkout -q f1fc54f -- components/microgoose/mg_compat.c
# 12 nops in mmap(), nothing else
python "$SP/pad_mmap.py" "~/Projects/microgoose/.claude/worktrees/$W" 12 >> "$OUT/progress" 2>&1 && run1 f1fc54f-12-nops
git -C "$WT/$W" checkout -q f1fc54f -- components/microgoose/mg_compat.c
python "$SP/pad_mmap.py" "~/Projects/microgoose/.claude/worktrees/$W" 40 >> "$OUT/progress" 2>&1 && run1 f1fc54f-40-nops
git -C "$WT/$W" checkout -q f1fc54f -- components/microgoose/mg_compat.c
echo "done, $(git -C "$WT/$W" status --short | grep -v '^??' | wc -l) tracked files changed" >> "$OUT/progress"
touch "$OUT/chainW.done"
