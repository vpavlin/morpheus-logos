#!/usr/bin/env bash
# run-provider.sh — our Morpheus provider node on the Morpheus testnet (Base Sepolia), for the Logos Delivery demo.
#   PROVIDER_KEY_FILE  file holding the provider wallet's private key (hex; chmod 600; never commit it)
#   LLM_URL            the model's OpenAI-compatible chat completions URL (e.g. http://127.0.0.1:11434/v1/chat/completions)
#   MODEL_NAME         the model name the LLM serves (e.g. qwen2.5:7b)
#   MODEL_ID           the on-chain model id (after register.sh; empty before)
#   NETWORK            ../../networks/base-sepolia.json
# MOR-RPC on 127.0.0.1:3334 (the provider bridge dials it), API on 127.0.0.1:8083 (admin:$COOKIE_PASS).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
net=${NETWORK:-$here/../../networks/base-sepolia.json}
n() { python3 -c "import json,sys; print(json.load(open('$net'))[sys.argv[1]])" "$1"; }
key=$(tr -d ' \n' < "${PROVIDER_KEY_FILE:?}"); key=${key#0x}
data=${DATA_DIR:-$HOME/morpheus-live/testnet-provider}; mkdir -p "$data/data"
export WALLET_PRIVATE_KEY=$key
export ETH_NODE_ADDRESS=${RPC:-$(n rpc)} ETH_NODE_CHAIN_ID=$(n chainId) ETH_NODE_USE_SUBSCRIPTIONS=false ETH_NODE_POLLING_INTERVAL=${POLL:-5s}
export ETH_NODE_MAX_GAS_PRICE_GWEI=${MAX_GAS_GWEI:-1} ETH_NODE_LEGACY_TX=false
export DIAMOND_CONTRACT_ADDRESS=$(n diamond) MOR_TOKEN_ADDRESS=$(n mor) BLOCKSCOUT_API_URL=$(n explorerApi)
export ENVIRONMENT=production PROXY_ADDRESS=127.0.0.1:3334 WEB_ADDRESS=127.0.0.1:8083 WEB_PUBLIC_URL=http://127.0.0.1:8083
export PROXY_STORAGE_PATH=$data/data/ COOKIE_FILE_PATH=$data/.cookie COOKIE_CONTENT=admin:${COOKIE_PASS:-testnet} AUTH_CONFIG_FILE_PATH=$data/proxy.conf
export MODELS_CONFIG_CONTENT="{\"models\":[{\"modelId\":\"${MODEL_ID:-0x0000000000000000000000000000000000000000000000000000000000000000}\",\"modelName\":\"${MODEL_NAME:?}\",\"apiType\":\"openai\",\"apiUrl\":\"${LLM_URL:?}\"}]}"
export IPFS_DISABLED=true LOG_COLOR=false LOG_LEVEL_APP=info LOG_LEVEL_TCP=warn LOG_LEVEL_ETH_RPC=warn LOG_LEVEL_STORAGE=warn
export MODEL_API_DETECT_ENABLED=false
cd "$data" && exec "$here/../bin/proxy-router"
