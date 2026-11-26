# 0005: Send only while the node has relay-mesh peers

2026-11-26 · accepted

## Context

On the public network a node reports "started" ~15 s before gossipsub has formed a mesh. Publishes before that go
nowhere. The first public run lost the first opens and requests: 20 consumer and 6 provider retransmits for one
session open, and a session open that took 13 s.

## Decision

- The module reads `libp2p_gossipsub_peers_per_topic_mesh` (summed) from the delivery metrics the transport polls
  every 3 s.
- The tunnel has a **send gate**: closed until metrics were read once, then open while mesh peers > 0. A node that
  doesn't report the metric isn't gated.
- While closed, frames queue and the recovery timers (NACK, high-water mark, open resend) pause; opening the gate
  sends what queued and restarts the timers' clocks.
- `status()` reports `meshPeers` and `sending`.

## Consequences

- No retransmit storm while the node joins, or when the mesh collapses later.
- The metric is per node, not per topic (topics are bucketed as `other`). Together with ADR 0008 (joining our own
  topics) it's a good proxy, not a proof that our shard has peers.
- The queue isn't bounded while the gate is closed (local TCP keeps writing). Acceptable for chat; to revisit.

## Evidence

Public logos.test, same bench before → after: session-open retransmits 20/6 → 1/0 (with ADR 0008).
