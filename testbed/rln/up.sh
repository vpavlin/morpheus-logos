#!/usr/bin/env bash
# up.sh start|stop|status-json SESSION — the RLN bench rig: fake model, provider #2 node (:3336, API :8084),
# 8 bench consumer nodes (APIs :8090-8097, one wallet each), and two logosctl bridge sessions (~/morpheus-live/rln/{p,c}) on
# the public logos.test network (delivery 0.4 + RLN chain from Logos Official), compression measurement on.
#   BATCH_MS (1000) sets the provider's batch cadence.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); loc=$here/../local
O=$HOME/morpheus-live/official-lgx; R=$HOME/morpheus-live/rln
BRIDGE_LGX=${BRIDGE_LGX:-$(ls $HOME/morpheus-live/bridge-bench-lgx/*.lgx)}
LOGOSCTL=${LOGOSCTL:-$HOME/opt-0.3.1/logosctl-x86_64.AppImage}
ctl() { local s=$1; shift; HOME=$R/$s/home LOGOSCTL_CONFIG_DIR=$R/$s/cfg QT_QPA_PLATFORM=offscreen MORPHEUS_BRIDGE_DATA=$R/$s/data timeout 120 "$LOGOSCTL" "$@"; }
res() { python3 -c 'import json,sys; v=json.loads(sys.stdin.read().strip().splitlines()[-1]).get("result"); print(v if isinstance(v,str) else json.dumps(v))'; }
j() { python3 -c "import json,sys; d=json.load(open('$here/rln.json')); print(eval('d'+sys.argv[1]))" "$1"; }
pidof_port() { ss -ltnpH "sport = :$1" 2>/dev/null | grep -o 'pid=[0-9]*' | cut -d= -f2 | head -1; }
case ${1:-} in
  start)
    [ -n "$(pidof_port 11500)" ] || (setsid "$here"/fake-llm.py > /tmp/fake-llm.log 2>&1 < /dev/null &)
    [ -n "$(pidof_port 3336)" ] || (NODE_KEY=$(j "['provider']['key']") PROXY_ADDR=127.0.0.1:3336 WEB_ADDR=127.0.0.1:8084 MODEL_ID=$(j "['modelId']") \
      LLM_URL=http://127.0.0.1:11500/v1/chat/completions MODEL_NAME=fake-40tps NODE_DIR=provider2 LOG_LEVEL=warn \
      setsid "$loc"/run-node.sh provider > /tmp/rln-pnode.log 2>&1 < /dev/null &)
    # one consumer node per bench user (a second session from one wallet failed here with SessionDuplicateApproval; cause not traced): APIs on :8090..8097
    for i in $(seq 0 7); do
      [ -n "$(pidof_port $((8090+i)))" ] || (NODE_KEY=$(j "['consumers'][$i]['key']") PROXY_ADDR=127.0.0.1:$((3340+i)) WEB_ADDR=127.0.0.1:$((8090+i)) NODE_DIR=consumer-b$i LOG_LEVEL=warn \
        setsid "$loc"/run-node.sh consumer > /tmp/rln-cnode-$i.log 2>&1 < /dev/null &)
    done
    for s in p c; do
      [ -d $R/$s/cfg ] && ctl $s daemon stop >/dev/null 2>&1 || true
      rm -rf $R/$s; mkdir -p $R/$s/home $R/$s/cfg $R/$s/data
      ctl $s daemon start --detach >/dev/null
      for x in $O/rln_lez_module-6.3.0.lgx $O/membership_allocation_client_module-0.3.3.lgx $O/rln_module-0.20.0.lgx $O/libp2p_module-1.1.1.lgx $O/delivery_module-0.4.0.lgx "$BRIDGE_LGX"; do ctl $s install "$x" -y >/dev/null; done
      ctl $s module load morpheus_bridge_core >/dev/null
    done
    sleep 2
    prov=$(j "['provider']['address']" | tr A-Z a-z)
    ctl p call morpheus_bridge_core configure "str:{\"role\":\"provider\",\"batchMs\":${BATCH_MS:-1000},\"measureCompression\":true,\"provider\":{\"address\":\"$prov\",\"pnode\":\"127.0.0.1:3336\"}}" | res
    msg=$(ctl p call morpheus_bridge_core certMessage str:30 | res)
    cert=$(PROVIDER_KEY=$(j "['provider']['key']") node "$loc"/sign-cert.cjs "$msg")
    ctl p call morpheus_bridge_core setCert "str:$cert" | res
    ctl c call morpheus_bridge_core configure "str:{\"role\":\"consumer\",\"measureCompression\":true,\"routes\":[{\"provider\":\"$prov\",\"listen\":3990}]}" | res
    for i in $(seq 1 60); do
      ok=$(ctl c call morpheus_bridge_core status 2>/dev/null | res | python3 -c "import json,sys; v=json.load(sys.stdin); print('yes' if v.get('sending') and v.get('tunnel',{}).get('directory',{}).get('known') else 'no')" 2>/dev/null || true)
      [ "$ok" = yes ] && { echo "bridges ready after $((i*3)) s"; exit 0; }; sleep 3
    done
    echo "bridges not ready"; exit 1 ;;
  stop)
    for s in p c; do [ -d $R/$s/cfg ] && ctl $s daemon stop >/dev/null 2>&1 || true; done
    for port in 3336 11500 8090 8091 8092 8093 8094 8095 8096 8097; do p=$(pidof_port $port); [ -n "$p" ] && kill "$p"; done; true ;;
  status-json) ctl "$2" call morpheus_bridge_core status | res ;;
  *) echo "usage: $0 start|stop|status-json p|c"; exit 2 ;;
esac
