#!/usr/bin/env bash
# Phase 3 exit gate (#42): 2000 webhook POSTs, 50 at a time, through
# Webhook -> Code -> Set fields -> Respond to Webhook. Passes when every reply is 2xx, the log has
# no SQLITE_BUSY and the database holds 2000 SUCCESS executions. Prints hey's latency summary.
# usage: benchmarks/gates/phase3.sh [path/to/sutra]   (default build/release/sutra)
# needs: hey (go install github.com/rakyll/hey@latest), curl, python3
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
sutra=$(realpath "${1:-$here/../../build/release/sutra}")
port=${PORT:-18790}
n=2000 c=50
command -v hey >/dev/null || { echo "phase3: hey not found (go install github.com/rakyll/hey@latest)"; exit 2; }

dir=$(mktemp -d)
"$sutra" serve --port "$port" --data "$dir/data" 2>"$dir/serve.log" &
pid=$!
trap 'kill -INT $pid 2>/dev/null; wait $pid 2>/dev/null; rm -rf "$dir"' EXIT
api=http://127.0.0.1:$port/api/v1
for _ in $(seq 50); do curl -sf "$api/node-types" >/dev/null && break; sleep 0.1; done

wf=$(python3 -c 'import json,sys; print(json.dumps({"definition": json.load(open(sys.argv[1]))}))' "$here/phase3-workflow.json")
id=$(curl -sf -XPOST "$api/workflows" -H 'content-type: application/json' -d "$wf" | python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])')
curl -sf -XPOST "$api/workflows/$id/activate" >/dev/null

hey -n $n -c $c -m POST -T application/json -D "$here/phase3-payload.json" \
  "http://127.0.0.1:$port/webhook/$id/gate" | tee "$dir/hey.txt"

# Replies can come before their execution's final write: wait for the queue to empty.
for _ in $(seq 100); do
  curl -sf "http://127.0.0.1:$port/readyz" | grep -q '"queueDepth":0,.*"running":0}' && break; sleep 0.1
done
sleep 0.5
success=$(python3 - "$api" "$id" <<'PY'
import json, sys, urllib.request
api, wid = sys.argv[1:]
n, cursor = 0, ""
while True:
    url = f"{api}/executions?workflowId={wid}&status=SUCCESS&limit=200" + (f"&cursor={cursor}" if cursor else "")
    page = json.load(urllib.request.urlopen(url))
    n += len(page["items"])
    cursor = page.get("nextCursor")
    if not cursor: break
print(n)
PY
)
ok2xx=$(awk '/\[2[0-9][0-9]\]/ {s += $2} END {print s + 0}' "$dir/hey.txt")
busy=$(grep -c SQLITE_BUSY "$dir/serve.log" || true)
echo "phase3: ${ok2xx}/$n 2xx, $busy SQLITE_BUSY, $success SUCCESS executions"
[[ $ok2xx == "$n" && $busy == 0 && $success == "$n" ]] && echo "phase3: PASS" || { echo "phase3: FAIL"; cat "$dir/serve.log"; exit 1; }
