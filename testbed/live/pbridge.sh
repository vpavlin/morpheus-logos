#!/usr/bin/env bash
# pbridge.sh run|configure: the always-on provider bridge (logosctl session in ~/morpheus-live/pbridge), on the
# public logos.test network (RLN off), dialing the P-node on 127.0.0.1:3334, announcing a signed certificate.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
S=${MORPHEUS_LIVE:-$HOME/morpheus-live}/pbridge
LOGOSCTL=${LOGOSCTL:-$HOME/opt-0.3.1/logosctl-x86_64.AppImage}
mkdir -p "$S"/home "$S"/cfg "$S"/data
export HOME=$S/home LOGOSCTL_CONFIG_DIR=$S/cfg QT_QPA_PLATFORM=offscreen MORPHEUS_BRIDGE_DATA=$S/data
ctl() { timeout 120 "$LOGOSCTL" "$@"; }
res() { python3 -c 'import json,sys; v=json.loads(sys.stdin.read().strip().splitlines()[-1]).get("result"); print(v if isinstance(v,str) else json.dumps(v))'; }
case $1 in
  run) exec "$LOGOSCTL" daemon start ;;
  configure)
    for i in $(seq 1 60); do ctl status >/dev/null 2>&1 && break; sleep 2; done
    for x in ${EXTRA_LGX:-}; do ctl install "$x" -y >/dev/null; done   # delivery 0.4's RLN chain (+ libp2p)
    ctl install "${DELIVERY_LGX:?}" -y >/dev/null
    ctl install "${BRIDGE_LGX:?}" -y >/dev/null
    ctl module load morpheus_bridge_core >/dev/null
    dep=$here/../local/deployment.json
    provider=$(python3 -c "import json; print(json.load(open('$dep'))['provider']['address'].lower())")
    # logos.test RLN off with the fleet's current entry nodes (keys rotated 2026-11-27: older builds carry stale IDs)
    cfg=$(python3 -c "import json,sys; print(json.dumps({'role':'provider','provider':{'address':sys.argv[1],'pnode':'127.0.0.1:3334'},'network':{'preset':'logos.test','entryNodes':[l.strip() for l in open(sys.argv[2]) if l.strip()]}}))" "$provider" "$here/entry-nodes.txt")
    ctl call morpheus_bridge_core configure "str:$cfg" | res
    msg=$(ctl call morpheus_bridge_core certMessage str:30 | res)
    cert=$(PROVIDER_KEY=$(python3 -c "import json; print(json.load(open('$dep'))['provider']['key'])") node "$here"/../local/sign-cert.cjs "$msg")
    ctl call morpheus_bridge_core setCert "str:$cert" | res ;;
  status) ctl call morpheus_bridge_core status | res ;;
esac
