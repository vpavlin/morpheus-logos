# morpheus-logos

**Morpheus decentralised inference over Logos Delivery.** Bridges that carry Morpheus proxy-router connections
(consumer node ⇄ provider node) over [Logos Delivery](https://github.com/logos-co/logos-delivery-module) instead of
direct TCP:

- **Private by construction:** every connection is sealed end to end (X25519 + ChaCha20-Poly1305) to the
  provider's bridge, so relays see nothing, whatever the provider's own prompt encryption.
- **No open port needed:** provider and consumer don't connect to each other directly; both only reach the Delivery
  network.
- **Batched for RLN:** a provider's replies go out in one message per second until a batch fills it, about two fast
  streams today; a consumer sends ~3 messages per chat turn ([measurements](docs/rln-measurements.md)).
- **No Morpheus changes:** the bridges tunnel bytes; MOR-RPC's signatures still authenticate the provider.
- **Discovery:** providers announce a bridge certificate signed with their on-chain key; consumers need only the
  provider's address.

Status: a working prototype. Proven with the real Morpheus proxy-router (on-chain session open, streamed chats) on
a private Delivery network and on the public logos.test network (RLN off). Not yet on Base Sepolia.

## Layout

| Path | What |
|---|---|
| `bridge_core/` | `morpheus_bridge_core`, the Logos core module (C++, Qt, OpenSSL), its engine and tests |
| `bridge_core/src/mlb_tunnel.hpp` | the tunnel engine: sealing, frames, batching, loss recovery (pure C++) |
| `bridge_core/src/mlb_announce.hpp`, `mlb_eth.hpp` | bridge certificates, the provider directory, Ethereum signatures |
| `bridge_core/src/mlb_bridge.hpp` | Qt TCP glue |
| `bridge_core/tools/mlb_pair.cpp` | both bridges in one process, for quick tests |
| `testbed/local/` | local chain + Morpheus contracts + provider and consumer proxy-routers |
| `testbed/delivery/` | two `logosctl` sessions with the bridges; `bench.sh` |
| `docs/design-v1.md` | the design, the RLN analysis and the measurements |
| `docs/adr/` | decisions |
| `docs/bridge-module.md` | module reference: methods, configuration, operating a provider |
| `docs/rln-measurements.md` | RLN and bandwidth cost, measured |
| `client_core/`, `view/` | `morpheus_client` (the consumer in Basecamp) and the "Morpheus over Logos" app |
| `docs/testing.md` | how to test, from unit tests to the public network |

## Build

```sh
nix build ./bridge_core#lgx-portable     # → logos-morpheus_bridge_core-module-lib.lgx (linux-amd64)
bridge_core/test/run-tests.sh            # engine tests
```

Background: the research and the proposal to Morpheus are in
[ai-gateway-basecamp](https://github.com/vpavlin/ai-gateway-basecamp) (`docs/research-morpheus-p2p.md`) and at
https://data.vpavlin.xyz/u/morpheus-logos/.
