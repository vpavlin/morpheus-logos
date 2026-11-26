#!/usr/bin/env bash
# bridges.sh up|down|status|ctl SESSION ARGS…
# Two logosctl sessions on this machine, each with delivery_module + morpheus_bridge_core, on a PRIVATE Delivery
# network (cluster 77, no fleet, RLN off, loopback only) — nothing leaves the machine:
#   p: provider bridge, dials the P-node on 127.0.0.1:3334; its node listens on tcp 61001
#   c: consumer bridge, listens on 127.0.0.1:3989 (the provider's registered endpoint); its node dials p's
# Needs: DELIVERY_LGX (upstream delivery_module v0.3.2), BRIDGE_LGX (morpheus_bridge_core), LOGOSCTL.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
run=$here/run
LOGOSCTL=${LOGOSCTL:-$HOME/opt-0.3.1/logosctl-x86_64.AppImage}
dep=$here/../local/deployment.json

ctl() {
  local s=$1; shift
  HOME=$run/$s/home LOGOSCTL_CONFIG_DIR=$run/$s/cfg QT_QPA_PLATFORM=offscreen MORPHEUS_BRIDGE_DATA=$run/$s/data \
    timeout "${CTL_TIMEOUT:-60}" "$LOGOSCTL" "$@"
}
net() {   # net PORT [STATIC_ADDR]
  python3 - "$@" <<'PY'
import json, sys
n = {"preset": "", "clusterId": 77, "numShardsInNetwork": 1, "entryNodes": [], "tcpPort": int(sys.argv[1]),
     "discv5Discovery": False, "enableKadDiscovery": False, "listenAddress": "127.0.0.1", "maxMessageSize": "150KiB",
     "relay": True, "mode": "Core"}
if len(sys.argv) > 2: n["staticnodes"] = [sys.argv[2]]
print(json.dumps(n))
PY
}

case ${1:-} in
  up)
    : "${DELIVERY_LGX:?set DELIVERY_LGX}" "${BRIDGE_LGX:?set BRIDGE_LGX}"
    "$0" down >/dev/null 2>&1 || true
    rm -rf "$run"; mkdir -p "$run"/{p,c}/{home,cfg,data}
    provider=$(python3 -c "import json; print(json.load(open('$dep'))['provider']['address'].lower())")
    for s in p c; do
      ctl $s daemon start --detach >/dev/null
      ctl $s install "$DELIVERY_LGX" -y >/dev/null
      ctl $s install "$BRIDGE_LGX" -y >/dev/null
      ctl $s module load morpheus_bridge_core >/dev/null
    done
    sleep 2
    pcfg=$(python3 -c "import json,sys; print(json.dumps({'role':'provider','network':json.loads(sys.argv[1]),'peerlessSeconds':0,'provider':{'address':sys.argv[2],'pnode':'127.0.0.1:3334'}}))" "$(net 61001)" "$provider")
    ctl p call morpheus_bridge_core configure "str:$pcfg"
    for i in $(seq 1 40); do pid=$(ctl p call morpheus_bridge_core nodeInfo 2>/dev/null | tail -1 | python3 -c "import json,sys; v=json.load(sys.stdin); v=json.loads(v) if isinstance(v,str) else v; print(v.get('peerId',''))" 2>/dev/null || true); [ -n "$pid" ] && break; sleep 1; done
    [ -n "${pid:-}" ] || { echo "provider node never came up"; ctl p call morpheus_bridge_core status | tail -1; exit 1; }
    key=$(ctl p call morpheus_bridge_core bridgeKey | tail -1 | tr -d '"')
    echo "provider node $pid, bridge key $key"
    ccfg=$(python3 -c "import json,sys; print(json.dumps({'role':'consumer','network':json.loads(sys.argv[1]),'peerlessSeconds':0,'routes':[{'provider':sys.argv[2],'bridgeKey':sys.argv[3],'listen':3989}]}))" "$(net 61002 "/ip4/127.0.0.1/tcp/61001/p2p/$pid")" "$provider" "$key")
    ctl c call morpheus_bridge_core configure "str:$ccfg"
    ;;
  down)
    for s in p c; do [ -d "$run/$s" ] && ctl $s daemon stop >/dev/null 2>&1 || true; done ;;
  status)
    for s in p c; do echo "== $s"; ctl $s call morpheus_bridge_core status | tail -1 | python3 -c "import json,sys; v=json.load(sys.stdin); v=json.loads(v) if isinstance(v,str) else v; t=v.get('tunnel',{}); print(json.dumps({k:v.get(k) for k in ('status','ready','node','error')}), json.dumps({k:t.get(k) for k in ('msgsOut','msgsIn','bytesOut','retransmits','nacksOut','badFrames','connsOpened','connsClosed')}))"; done ;;
  ctl) shift; ctl "$@" ;;
  *) echo "usage: $0 up|down|status|ctl SESSION ARGS…"; exit 2 ;;
esac
