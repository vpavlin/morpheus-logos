#!/usr/bin/env bash
# Waits for the local chain, deploys the Morpheus protocol + provider/model/bid (testbed/local/local-deploy.ts).
# A fresh Hardhat chain gives the same addresses every time; balances and sessions start over.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); loc=$here/../local; sc=$here/../morpheus/smart-contracts
cp "$loc"/hardhat.local.config.ts "$loc"/local-deploy.ts "$sc"/
mkdir -p "$sc"/contracts/testbed && cp "$loc"/Multicall3.sol "$sc"/contracts/testbed/
for i in $(seq 1 120); do curl -sf -X POST -H 'content-type: application/json' --data '{"jsonrpc":"2.0","id":1,"method":"eth_chainId","params":[]}' http://127.0.0.1:8545 >/dev/null && break; sleep 1; done
cd "$sc" && OUT="$loc"/deployment.json PROVIDER_ENDPOINT=127.0.0.1:3989 npx hardhat run --network localhost --config hardhat.local.config.ts local-deploy.ts
