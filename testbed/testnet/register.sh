#!/usr/bin/env bash
# register.sh — register our provider, its model and a bid on the Morpheus testnet, through the running provider
# node's own API (it signs with the provider key; nothing else holds it). Run once, after run-provider.sh is up and
# the provider wallet holds test MOR (≥ 0.3 + gas ETH). Prints the model id: put it in networks/base-sepolia.json and
# restart run-provider.sh with MODEL_ID set.
#   MODEL_NAME (required), PRICE_PER_SECOND (wei of MOR; default 2000000000000 = 0.000002 MOR/s)
#   ENDPOINT (default 127.0.0.1:3989: reached through the consumer's Logos Delivery bridge)
set -euo pipefail
API=http://127.0.0.1:8083; AUTH="admin:${COOKIE_PASS:-testnet}"
post() { curl -sf -u "$AUTH" -H 'content-type: application/json' -X POST "$API$1" -d "$2"; }
echo "provider:"; post /blockchain/providers "{\"stake\":\"200000000000000000\",\"endpoint\":\"${ENDPOINT:-127.0.0.1:3989}\"}"; echo
echo "model:"; m=$(post /blockchain/models "{\"ipfsID\":\"0x0000000000000000000000000000000000000000000000000000000000000000\",\"fee\":\"0\",\"stake\":\"100000000000000000\",\"name\":\"${MODEL_NAME:?}\",\"tags\":[\"llm\",\"logos-delivery\"]}"); echo "$m"
id=$(echo "$m" | python3 -c "import json,sys; d=json.load(sys.stdin); print(d.get('model',d).get('Id') or d.get('model',d).get('id') or d.get('modelId',''))")
echo "bid:"; post /blockchain/bids "{\"modelID\":\"$id\",\"pricePerSecond\":\"${PRICE_PER_SECOND:-2000000000000}\"}"; echo
echo "MODEL_ID=$id"
