# Testing

## Unit: the tunnel engine (no network, no Qt)

`bridge_core/test/run-tests.sh` (needs a C++17 compiler, OpenSSL 3, nlohmann/json): a simulated network in
virtual time with latency, loss, reordering, duplicates, tampering and replays. Covers crypto, streaming,
multiplexing, loss recovery, large messages, security, shards, the send gate, Ethereum signatures, certificates
and the directory. 58 checks.

## Quick loop: both bridges in one process

`bridge_core/build/mlb_pair` (build: see the last section) joins a consumer and a
provider bridge through an in-process network:

```sh
mlb_pair --listen 3989 --pnode 127.0.0.1:3334 [--latency 80] [--loss 0.1] [--batch 1000] [--shards 1] \
         [--provider-key HEX]   # sign a test certificate: the consumer learns the key from the announcement
```

## The local Morpheus testbed

```sh
testbed/local/up.sh           # Hardhat chain + Morpheus contracts + MOR + provider/model/bid + P-node + C-node
                              # FORWARD=direct (default) puts a plain TCP forwarder on :3989 (the baseline)
testbed/local/chat.sh new "…" # opens an on-chain session and streams a chat through :3989
testbed/local/down.sh
```

Needs: Node 22 (Hardhat), Go (to build the proxy-router: `go build -o testbed/bin/proxy-router ./cmd` in
`testbed/morpheus/proxy-router`, a checkout of MorpheusAIs/Morpheus-Lumerin-Node), Ollama with `qwen2.5:3b`.

## Over Logos Delivery

```sh
nix build github:logos-co/logos-delivery-module/v0.3.2#lgx-portable --out-link /tmp/delivery-lgx
nix build ./bridge_core#lgx-portable --out-link /tmp/mlb-lgx
export DELIVERY_LGX=/tmp/delivery-lgx/logos-delivery_module-module-lib.lgx BRIDGE_LGX=/tmp/mlb-lgx/logos-morpheus_bridge_core-module-lib.lgx
testbed/delivery/bench.sh            # private network (two logosctl sessions, loopback, RLN off)
NET=public testbed/delivery/bench.sh # the public logos.test fleet, RLN off: only with the owner's consent
testbed/delivery/bridges.sh status | down
```

Stop the testbed's forwarder first (`up.sh` with `FORWARD=none`, or kill the :3989 listener by pid). The bench
starts both bridges fresh, signs a certificate for the provider (consumers learn the key), waits until both are
sending, then measures: session open + short chat, one long answer, N concurrent answers (`N=5`).

Always run the public bench before calling a transport change done: the private network has one shard and an
instant mesh, and hid ADRs 0005 and 0008.

## Build `mlb_pair`

```sh
c++ -std=c++17 -O2 -fPIC -Wno-deprecated-declarations -o bridge_core/build/mlb_pair bridge_core/tools/mlb_pair.cpp \
    $(pkg-config --cflags --libs Qt6Core Qt6Network) -lcrypto
```
