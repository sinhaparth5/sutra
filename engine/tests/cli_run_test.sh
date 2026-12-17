#!/bin/sh
# Usage: cli_run_test.sh <sutra binary> <fixtures dir> <examples dir>
set -u
sutra=$1 fx=$2 ex=$3
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: $*"; exit 1; }
ms() { echo $(($(date +%s%N) / 1000000)); }

out=$("$sutra" run "$ex/hello.json" --no-persist --output json) || fail "hello exited $?"
[ "$out" = '[{"message":"hello from sutra"}]' ] || fail "hello printed $out"

echo '[{"a":1},{"a":2}]' >"$tmp/in.json"
out=$("$sutra" run "$ex/hello.json" --no-persist --output json --input "$tmp/in.json" 2>/dev/null)
[ "$out" = '[{"a":1,"message":"hello from sutra"},{"a":2,"message":"hello from sutra"}]' ] ||
  fail "--input printed $out"
out=$("$sutra" run "$ex/hello.json" --no-persist --output json --node Start 2>/dev/null)
[ "$out" = '[{}]' ] || fail "--node printed $out"

# executeWorkflow loads loop-batch.json next to loop.json; persisted, so its sub-runs are
# recorded without a workflow id.
out=$("$sutra" run "$ex/loop.json" --data "$tmp/loop" --output json 2>/dev/null) || fail "loop exited $?"
[ "$out" = '[{"batch":[1,2,3],"sum":6},{"batch":[4,5,6],"sum":15},{"batch":[7],"sum":7}]' ] ||
  fail "loop printed $out"

"$sutra" run "$fx/cycle.json" --no-persist 2>/dev/null; rc=$?
[ "$rc" -eq 2 ] || fail "cycle.json exited $rc, want 2"
"$sutra" run "$ex/hello.json" --output yaml 2>/dev/null; rc=$?
[ "$rc" -eq 64 ] || fail "bad --output exited $rc, want 64"
SUTRA_DISABLE_EXECUTE_COMMAND=1 "$sutra" run "$fx/sleep.json" --no-persist 2>/dev/null; rc=$?
[ "$rc" -eq 1 ] || fail "failed node exited $rc, want 1"
"$sutra" run "$fx/sleep.json" --no-persist --timeout 1 2>/dev/null; rc=$?
[ "$rc" -eq 1 ] || fail "--timeout exited $rc, want 1"

# Ctrl-C mid-command: exits 130 within 2 s, execution row CANCELED, sleep gone.
"$sutra" run "$fx/sleep.json" --data "$tmp/data" 2>"$tmp/err" &
pid=$!
sleep 1
pgrep -f 'sleep 29.75' >/dev/null || fail "sleep not running: $(cat "$tmp/err")"
t0=$(ms)
kill -INT "$pid"
wait "$pid"; rc=$?
took=$(($(ms) - t0))
[ "$rc" -eq 130 ] || fail "SIGINT exited $rc, want 130"
[ "$took" -lt 2000 ] || fail "SIGINT took ${took} ms"
pgrep -f 'sleep 29.75' >/dev/null && fail "orphaned sleep"
status=$(python3 -c 'import sqlite3, sys
print(sqlite3.connect(sys.argv[1]).execute("select status from executions").fetchone()[0])' \
  "$tmp/data/sutra.db")
[ "$status" = CANCELED ] || fail "execution status $status, want CANCELED"

"$sutra" run "$fx/sleep.json" --no-persist 2>/dev/null &
pid=$!
sleep 1
kill -TERM "$pid"
wait "$pid"; rc=$?
[ "$rc" -eq 143 ] || fail "SIGTERM exited $rc, want 143"
echo ok
