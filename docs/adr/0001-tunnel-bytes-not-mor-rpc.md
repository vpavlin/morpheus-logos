# 0001: The bridges tunnel Morpheus TCP bytes; they don't speak MOR-RPC

2026-11-26 · accepted

## Context

A Morpheus consumer node (C-node) talks to a provider node (P-node) over plain TCP: JSON MOR-RPC messages
(`network.ping`, `network.capabilities`, `session.request`, prompts, streamed answers), signed with on-chain keys,
answers ECIES-encrypted to the consumer. To move that onto Logos Delivery we could either reimplement MOR-RPC
over Delivery messages, or carry the TCP connection as it is.

## Decision

The bridges are **byte tunnels**. The consumer bridge listens on a local port that the C-node dials as the
provider's endpoint; the provider bridge dials the P-node locally. Neither parses MOR-RPC.

## Consequences

- Morpheus needs **no code change** to run over Delivery, and future MOR-RPC versions keep working.
- MOR-RPC's own signatures still authenticate the provider end to end: a fake bridge can only drop traffic.
- We can't optimise per message type (for example, coalescing streamed chunks): Morpheus's per-chunk ECIES costs
  ~1.5 KB per token chunk, and we carry it as is. That's an ask to Morpheus, not something to hack around.
- The C-node must dial the bridge. In the testbed the provider's registered endpoint is the bridge's address; in
  production that needs an endpoint convention or override in the C-node (an ask to Morpheus).

## Evidence

Real proxy-router C-node and P-node: on-chain session open and streamed chats through the tunnel, unchanged
binaries (`docs/design-v1.md`, "Status and measurements").
