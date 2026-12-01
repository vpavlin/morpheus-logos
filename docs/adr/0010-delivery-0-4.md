# 0010: Move to delivery_module 0.4 (logos-delivery v0.41)

2026-12-01 · accepted

## Context

On 2026-11-27 the logos.test fleet rotated its keys (new peer IDs, a second port each), and its TCP 30303/30304
stopped answering from every network we and laptop/shrooms tried. delivery_module v0.3.2 (logos-delivery v0.39)
then sat at 0 peers: the stale entry nodes failed, and the current ones didn't help either. logos-delivery v0.41
finds peers by other means; delivery_module v0.4.0 (released 2026-12-01, also in the Logos Official catalog) is
built on it.

## Decision

- `morpheus_bridge_core` 0.2.0 depends on delivery_module v0.4.0.
- v0.4's `send` takes raw bytes: the bridge passes the transport's payload bytes unchanged (the inner base64
  text), so the wire format between bridges is the same as before.
- The vendored transport's logos.test entry nodes are the 12 post-rotation addresses (a faster bootstrap; v0.41
  doesn't need them).
- delivery_module v0.4 requires `rln_module` (which requires `rln_lez_module` and
  `membership_allocation_client_module`), and has `libp2p_module` as an optional dependency. Basecamp gets them
  from Logos Official; headless rigs install the official packages first (`EXTRA_LGX` in `bridges.sh`).

## Consequences

- On the public network both bridges reach 15-17 relay-mesh peers within 10 s (0 on v0.3.2 since 2026-11-27).
- `morpheus_client` 0.1.1 works unchanged with bridge 0.2.0 (the bridge's interface didn't change).
- A bridge on v0.3.2 and one on v0.4 still speak the same tunnel wire, but a v0.3.2 node can't reach the fleet any
  more: upgrade both ends.

## Evidence

logosctl, official delivery_module 0.4.0 + RLN chain + bridge 0.2.0 + client 0.1.1: cold start → faucet → bridge
ready → provider key learned from its signed announcement → on-chain session → chat reply. Provider and
consumer: 17 and 15 mesh peers.
