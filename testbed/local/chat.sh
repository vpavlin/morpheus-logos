#!/usr/bin/env bash
# chat.sh [new] "prompt": a streamed chat through the C-node (opens a new on-chain session with "new"); prints the
# answer, the time to first token and the total time
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
M=$(python3 -c "import json; print(json.load(open('$here/deployment.json'))['modelId'])")
if [ "${1:-}" = new ]; then
  shift
  t0=$(date +%s%3N)
  S=$(curl -s -m 180 -u admin:testbed -X POST -H 'content-type: application/json' http://127.0.0.1:8082/blockchain/models/$M/session -d '{"sessionDuration":600,"failover":false,"directPayment":true}')
  echo "session: $S ($(( $(date +%s%3N) - t0 )) ms)"
  echo "$S" | python3 -c "import json,sys; print(json.load(sys.stdin)['sessionID'])" > "$here"/run/session.txt
fi
SID=$(cat "$here"/run/session.txt)
body=$(python3 -c "import json,sys; print(json.dumps({'stream':True,'messages':[{'role':'user','content':sys.argv[1]}]}))" "${1:-Say hello in five words.}")
curl -s -m 180 -N -u admin:testbed -H "session_id: $SID" -H 'content-type: application/json' http://127.0.0.1:8082/v1/chat/completions -d "$body" \
 | python3 -c '
import json, sys, time
t0 = time.time(); first = None; out = ""; n = 0
for l in sys.stdin:
    l = l.strip()
    if not l.startswith("data:") or "[DONE]" in l: continue
    n += 1
    try: d = json.loads(l[5:])["choices"][0]["delta"].get("content", "") or ""
    except Exception: d = ""
    if d and first is None: first = time.time() - t0
    out += d
print(out)
print(f"-- chunks={n} first-token={first and round(first*1000)}ms total={round((time.time()-t0)*1000)}ms")'
