#!/usr/bin/env bash
# bridges.sh up|down|status|ctl SESSION ARGS…
# Two logosctl sessions on this machine, each with delivery_module + morpheus_bridge_core, on a PRIVATE Delivery
# network (cluster 77, no fleet, RLN off, loopback only) — nothing leaves the machine:
#   p: provider bridge, dials the P-node on 127.0.0.1:3334; its node listens on tcp 61001
#   c: consumer bridge, listens on 127.0.0.1:3989 (the provider's registered endpoint); its node dials p's
# NET=public: both nodes join the public logos.test fleet instead (RLN off), no static peering.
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
result() {   # the method's own answer out of logosctl's {"result": …} wrapper (JSON text answers decoded)
  python3 -c '
import json, sys
v = json.loads(sys.stdin.read().strip().splitlines()[-1]).get("result")
if isinstance(v, str):
    try: v = json.loads(v)
    except Exception: pass
print(v if isinstance(v, str) else json.dumps(v))'
}
field() { python3 -c "import json,sys; print(json.load(sys.stdin).get('$1',''))"; }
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
      for x in ${EXTRA_LGX:-}; do ctl $s install "$x" -y >/dev/null; done   # e.g. delivery 0.4's RLN chain
      ctl $s install "$DELIVERY_LGX" -y >/dev/null
      ctl $s install "$BRIDGE_LGX" -y >/dev/null
      ctl $s module load morpheus_bridge_core >/dev/null
    done
    sleep 2
    pcfg=$(python3 -c "
import json,sys
c={'role':'provider','provider':{'address':sys.argv[2],'pnode':'127.0.0.1:3334'}}
if sys.argv[3]!='public': c.update(network=json.loads(sys.argv[1]), peerlessSeconds=0)
print(json.dumps(c))" "$(net 61001)" "$provider" "${NET:-private}")
    ctl p call morpheus_bridge_core configure "str:$pcfg" | result
    # the operator's step: sign the certificate text with the provider key (a wallet; here ethers), store it
    msg=$(ctl p call morpheus_bridge_core certMessage str:30 | result)
    cert=$(PROVIDER_KEY=$(python3 -c "import json; print(json.load(open('$dep'))['provider']['key'])") node "$here"/../local/sign-cert.cjs "$msg")
    ctl p call morpheus_bridge_core setCert "str:$cert" | result
    "$0" consumer ;;
  consumer)   # (re)configure the consumer against the running provider
    provider=$(python3 -c "import json; print(json.load(open('$dep'))['provider']['address'].lower())")
    for i in $(seq 1 40); do pid=$(ctl p call morpheus_bridge_core nodeInfo 2>/dev/null | result | field peerId 2>/dev/null || true); [ -n "$pid" ] && break; sleep 1; done
    [ -n "${pid:-}" ] || { echo "provider node never came up"; ctl p call morpheus_bridge_core status | result; exit 1; }
    key=$(ctl p call morpheus_bridge_core bridgeKey | result)
    echo "provider node $pid, bridge key $key ($([ -n "${MANUAL_KEY:-}" ] && echo configured || echo "consumer learns it from the signed announcement"))"
    ccfg=$(python3 -c "
import json,sys
c={'role':'consumer','routes':[{'provider':sys.argv[2],'listen':3989}]}
if sys.argv[5]: c['routes'][0]['bridgeKey']=sys.argv[3]
if sys.argv[4]!='public': c.update(network=json.loads(sys.argv[1]), peerlessSeconds=0)
print(json.dumps(c))" "$(net 61002 "/ip4/127.0.0.1/tcp/61001/p2p/$pid")" "$provider" "$key" "${NET:-private}" "${MANUAL_KEY:-}")
    ctl c call morpheus_bridge_core configure "str:$ccfg" | result
    ;;
  down)
    for s in p c; do [ -d "$run/$s" ] && ctl $s daemon stop >/dev/null 2>&1 || true; done ;;
  status)
    for s in p c; do echo "== $s"; ctl $s call morpheus_bridge_core status | result | python3 -c "import json,sys; v=json.load(sys.stdin); t=v.get('tunnel',{}); print(json.dumps({k:v.get(k) for k in ('status','ready','node','error')}), json.dumps({k:t.get(k) for k in ('msgsOut','msgsIn','bytesOut','retransmits','nacksOut','badFrames','connsOpened','connsClosed')}))"; done ;;
  ctl) shift; ctl "$@" ;;
  *) echo "usage: $0 up|consumer|down|status|ctl SESSION ARGS…"; exit 2 ;;
esac
