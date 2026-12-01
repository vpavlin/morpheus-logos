#!/usr/bin/env bash
# run-node.sh provider|consumer — a Morpheus proxy-router on the local testbed chain (deployment.json).
#   provider (P-node): MOR-RPC on 127.0.0.1:3334, API 127.0.0.1:8083, model → local Ollama
#   consumer (C-node): MOR-RPC on 127.0.0.1:3335, API 127.0.0.1:8082
set -euo pipefail
role=$1
here=$(cd "$(dirname "$0")" && pwd)
dep=$here/deployment.json
bin=$here/../bin/proxy-router
j() { python3 -c "import json,sys; d=json.load(open('$dep')); print(eval('d'+sys.argv[1]))" "$1"; }
data=$here/run/${NODE_DIR:-$role}; mkdir -p "$data/data" "$data/logs"
case $role in
  provider) key=$(j "['provider']['key']"); proxy=127.0.0.1:3334; web=127.0.0.1:8083 ;;
  consumer) key=$(j "['consumer']['key']"); proxy=127.0.0.1:3335; web=127.0.0.1:8082 ;;
  *) echo "usage: $0 provider|consumer"; exit 2 ;;
esac
model=$(j "['modelId']")
# overrides (testbed/rln: a second provider and consumer): NODE_KEY PROXY_ADDR WEB_ADDR MODEL_ID LLM_URL MODEL_NAME NODE_DIR
key=${NODE_KEY:-$key}; proxy=${PROXY_ADDR:-$proxy}; web=${WEB_ADDR:-$web}; model=${MODEL_ID:-$model}
export WALLET_PRIVATE_KEY=${key#0x}
export ETH_NODE_ADDRESS=http://127.0.0.1:8545 ETH_NODE_CHAIN_ID=31337 ETH_NODE_USE_SUBSCRIPTIONS=false ETH_NODE_POLLING_INTERVAL=2s
export ETH_NODE_MAX_GAS_PRICE_GWEI=-1 ETH_NODE_LEGACY_TX=false
export DIAMOND_CONTRACT_ADDRESS=$(j "['diamond']") MOR_TOKEN_ADDRESS=$(j "['mor']")
export BLOCKSCOUT_API_URL=http://127.0.0.1:9/unused   # wallet history only; not needed here
export ENVIRONMENT=development PROXY_ADDRESS=$proxy WEB_ADDRESS=$web WEB_PUBLIC_URL=http://$web
export PROXY_STORAGE_PATH=$data/data/ COOKIE_FILE_PATH=$data/.cookie COOKIE_CONTENT=admin:testbed AUTH_CONFIG_FILE_PATH=$data/proxy.conf
export MODELS_CONFIG_CONTENT="{\"models\":[{\"modelId\":\"$model\",\"modelName\":\"${MODEL_NAME:-qwen2.5:3b}\",\"apiType\":\"openai\",\"apiUrl\":\"${LLM_URL:-http://127.0.0.1:11434/v1/chat/completions}\"}]}"
export RATING_CONFIG_CONTENT=
export IPFS_DISABLED=true LOG_COLOR=false LOG_LEVEL_APP=${LOG_LEVEL:-info} LOG_LEVEL_TCP=${LOG_LEVEL:-info} LOG_LEVEL_ETH_RPC=warn LOG_LEVEL_STORAGE=warn
export MODEL_API_DETECT_ENABLED=false
# a loaded test machine makes the periodic model probe time out, and the P-node then refuses sessions
export MODEL_HEALTH_CHECK_DISABLED=true
cd "$data"
exec "$bin"
