#!/bin/sh
# Usage: cli_validate_test.sh <sutra binary> <fixtures dir>
set -u
sutra=$1 fx=$2
fail() { echo "FAIL: $*"; exit 1; }

out=$("$sutra" validate "$fx/cycle.json"); rc=$?
echo "$out"
[ "$rc" -eq 1 ] || fail "cycle.json exited $rc, want 1"
echo "$out" | grep -q 'cycle through nodes: A, B, C' || fail "cycle nodes not named"

"$sutra" validate "$fx/if-merge.json" >/dev/null || fail "if-merge.json should be valid"
"$sutra" validate "$fx/cycle.json" --json | grep -q '"valid": false' || fail "--json output"
"$sutra" validate >/dev/null 2>&1; rc=$?
[ "$rc" -eq 64 ] || fail "no file exited $rc, want 64"
for m in "$fx"/../../../nodes/*.json; do
  case "$m" in */schema.json) continue ;; esac
  "$sutra" validate --manifest "$m" >/dev/null || fail "$m should be a valid manifest"
done
out=$("$sutra" validate --manifest "$fx/if-merge.json"); rc=$?
[ "$rc" -eq 1 ] || fail "a workflow as a manifest exited $rc, want 1"
echo "$out" | grep -q 'unknown key' || fail "manifest error not reported: $out"
echo ok
