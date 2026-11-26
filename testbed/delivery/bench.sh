#!/usr/bin/env bash
# bench.sh: Morpheus over Logos Delivery, measured. Needs testbed/local up (FORWARD=none or the forwarder stopped)
# and DELIVERY_LGX / BRIDGE_LGX. Fresh bridges → session open → 1 chat → N concurrent chats; message counts per phase.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
N=${N:-5}
"$here"/bridges.sh up > "$here"/run-up.log 2>&1 || { cat "$here"/run-up.log; exit 1; }
ready() { "$here"/bridges.sh ctl $1 call morpheus_bridge_core status 2>/dev/null | tail -1 | python3 -c "import json,sys; v=json.loads(json.load(sys.stdin)['result']); print('yes' if v.get('ready') and 'tunnel' in v and v.get('sending') else 'no')" 2>/dev/null; }
t0=$(date +%s)
until [ "$(ready p)" = yes ] && [ "$(ready c)" = yes ]; do
  [ $(( $(date +%s) - t0 )) -gt 180 ] && { echo "bridges not ready after 180 s"; "$here"/bridges.sh status; exit 1; }
  sleep 3
done
echo "bridges ready after $(( $(date +%s) - t0 )) s"
sleep "${SETTLE:-5}"
snap() {
  for s in p c; do
    "$here"/bridges.sh ctl $s call morpheus_bridge_core status | tail -1 | python3 -c "
import json,sys; v=json.loads(json.load(sys.stdin)['result']); t=v['tunnel']
print('$s', t['msgsOut'], t['bytesOut'], t['retransmits'], t['dupFrames'], v.get('dupMsgsDropped',0))"
  done
}
report() {   # report LABEL BEFORE AFTER
  python3 - "$1" "$2" "$3" <<'PY'
import sys
lab, a, b = sys.argv[1], sys.argv[2].split('\n'), sys.argv[3].split('\n')
def parse(lines): return {l.split()[0]: list(map(int, l.split()[1:])) for l in lines if l.strip()}
A, B = parse(a), parse(b)
d = {k: [B[k][i] - A[k][i] for i in range(5)] for k in B}
print(f"{lab:<34} consumer msgs {d['c'][0]:>3} ({d['c'][1]/1024:6.1f} KiB) | provider msgs {d['p'][0]:>3} ({d['p'][1]/1024:6.1f} KiB) | retransmits c{d['c'][2]}/p{d['p'][2]}")
PY
}
cd "$here"/../local
s0=$(snap)
./chat.sh new "Say hi in three words." > "$here"/run/chat0.txt 2>&1; s1=$(snap)
report "session open + 1 short chat" "$s0" "$s1"
./chat.sh "Explain in five sentences how a river delta forms." > "$here"/run/chat1.txt 2>&1; s2=$(snap)
report "1 long streamed answer" "$s1" "$s2"
tail -1 "$here"/run/chat1.txt
for i in $(seq 1 "$N"); do ./chat.sh "In five sentences: fact number $i about European rivers." > "$here"/run/chatp$i.txt 2>&1 & done; wait
s3=$(snap)
report "$N concurrent streamed answers" "$s2" "$s3"
for i in $(seq 1 "$N"); do tail -1 "$here"/run/chatp$i.txt; done
