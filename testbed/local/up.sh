#!/usr/bin/env bash
# Local Morpheus testbed: Hardhat chain + Morpheus protocol + P-node (→ Ollama) + C-node.
# The provider's registered endpoint is 127.0.0.1:3989: whatever listens there carries C-node → P-node traffic
#   FORWARD=direct (default): tcp-forward.py, the plain-TCP baseline
#   FORWARD=none: nothing; start the Delivery bridges yourself (c-bridge listens on 3989, p-bridge dials 3334)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
sc=$here/../morpheus/smart-contracts
cp "$here"/hardhat.local.config.ts "$here"/local-deploy.ts "$sc"/
mkdir -p "$sc"/contracts/testbed && cp "$here"/Multicall3.sol "$sc"/contracts/testbed/
"$here"/down.sh >/dev/null; sleep 1
rm -rf "$here"/run; mkdir -p "$here"/run
cap() { setsid systemd-run --user --scope -q -p MemoryMax=$1 "${@:2}"; }
(cd "$sc" && cap 4G npx hardhat node --config hardhat.local.config.ts --hostname 127.0.0.1 --port 8545 > "$here"/run/chain.log 2>&1 < /dev/null &)
for i in $(seq 1 90); do curl -sf -X POST -H 'content-type: application/json' --data '{"jsonrpc":"2.0","id":1,"method":"eth_chainId","params":[]}' http://127.0.0.1:8545 >/dev/null 2>&1 && break; sleep 1; done
(cd "$sc" && OUT="$here"/deployment.json PROVIDER_ENDPOINT=127.0.0.1:3989 npx hardhat run --network localhost --config hardhat.local.config.ts local-deploy.ts > "$here"/run/deploy.log 2>&1) || { tail -20 "$here"/run/deploy.log; exit 1; }
echo "deployed: $(python3 -c "import json; d=json.load(open('$here/deployment.json')); print('diamond', d['diamond'], 'model', d['modelId'])")"
cap 2G "$here"/run-node.sh provider > "$here"/run/pnode.log 2>&1 < /dev/null &
cap 2G "$here"/run-node.sh consumer > "$here"/run/cnode.log 2>&1 < /dev/null &
if [ "${FORWARD:-direct}" = direct ]; then setsid "$here"/tcp-forward.py 3989 127.0.0.1:3334 > "$here"/run/forward.log 2>&1 < /dev/null & fi
for i in $(seq 1 30); do curl -sf -o /dev/null http://127.0.0.1:8082/healthcheck && curl -sf -o /dev/null http://127.0.0.1:8083/healthcheck && break; sleep 1; done
echo "up: chain :8545, P-node :3334/:8083, C-node :3335/:8082, endpoint :3989 (${FORWARD:-direct})"
