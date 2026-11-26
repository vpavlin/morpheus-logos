# 0007: Replay defenses

2026-11-26 · accepted

## Context

Delivery v0.3 nodes catch up from a **Store** when they subscribe: on the public network the provider received
~225 old messages from earlier runs on its request topic. With a persistent bridge key, a replayed `open` would
decrypt, and the provider would dial the P-node and replay an old request. Relays can also re-send any message
they saw.

## Decision

Several layers:
- **Store history is dropped for the tunnel** (the `messageReceived` source `history`); a connection is live by
  nature. History is still used for the directory: a recent announcement from the Store teaches a consumer the
  key at once.
- **Opens carry their send time**, sealed (8 bytes, ms). A provider refuses opens more than 2 minutes old (or
  ahead): `staleOpens`.
- **Seen connection ids**: a second open for a known id is a duplicate, within the process's life.
- **Topic and position binding** (ADR 0002): a frame can't be moved to another provider, connection or sequence.
- Duplicate deliveries (the transport subscribes twice; relays repeat) are dropped by message hash and by sequence.

## Consequences

- Replays can still cost bandwidth and a decryption attempt each; never a P-node request.
- Clocks of consumer and provider must agree within 2 minutes.
- **The backfill download itself can't be turned off yet** (2026-11-26). Delivery's `backfillEnabled` lives only in
  the layered config's `messagingOverrides` (`backfill-enabled`). On delivery_module v0.3.2 the flat config (which
  RLN-off logos.test needs) rejects the key, and the layered shape needs a preset (logos.test = RLN on); the
  `kernelConf` shape the plugin documents isn't parsed by the library it ships. Backfill covers the time a node
  was down, so an always-on provider pays little; a fresh node paid ~350 messages on our heavily tested topic.
  Revisit with a delivery release whose layered config can run RLN off, or with RLN memberships (then the
  logos.test preset plus `backfill-enabled: false` works).

## Evidence

Tests: a replayed open 3 minutes later is refused by a restarted provider, the same open within the window is
accepted (control); replaying every captured message opens nothing new and delivers nothing twice. Public run:
`historyDropped` ≈ 225 per side, `staleOpens` 0, `badFrames` ≤ 1.
