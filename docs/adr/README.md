# Architecture decision records

| # | Decision | Status |
|---|---|---|
| [0001](0001-tunnel-bytes-not-mor-rpc.md) | The bridges tunnel Morpheus TCP bytes; they don't speak MOR-RPC | accepted |
| [0002](0002-sealing-and-wire-format.md) | Sealing (X25519 + HKDF + ChaCha20-Poly1305) and the `mlb/1` wire format | accepted |
| [0003](0003-multiplexed-batched-replies.md) | A provider's replies are batched across all its connections | accepted |
| [0004](0004-reliability-on-plain-relay.md) | Reliability in the tunnel (NACK, high-water mark, open resend) on plain relay, not SDS channels | accepted |
| [0005](0005-send-gate-on-relay-mesh.md) | Send only while the node has relay-mesh peers | accepted |
| [0006](0006-signed-bridge-certificates.md) | Signed bridge certificates and the provider directory | accepted |
| [0007](0007-replay-defenses.md) | Replay defenses: Store history dropped, timestamped opens, topic binding | accepted |
| [0008](0008-join-the-topics-you-publish-on.md) | Join the topics you publish on | accepted |
| [0009](0009-testbed-and-network-policy.md) | A local testbed with no tokens; private network first, public with consent | accepted |
| [0010](0010-delivery-0-4.md) | Move to delivery_module 0.4 (logos-delivery v0.41) | accepted |

Format: context, decision, consequences, evidence. Numbers in "evidence" come from `testbed/delivery/bench.sh` and
`bridge_core/test/run-tests.sh`.
