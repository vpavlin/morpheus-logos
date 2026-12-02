# 0003: A provider's replies are batched across all its connections

2026-11-26 · accepted

## Context

RLN limits every Delivery membership to 100 messages per 10-minute epoch (shared by all apps on the node). A
streamed answer sent one message per chunk would cost hundreds of messages; even one message per stream every
second makes a provider's cost grow with its users.

## Decision

- **Consumer:** frames leave ~30 ms after they're queued (a request is one message).
- **Provider:** the first answer bytes of a connection leave after ~50 ms (time to first token); after that, one
  message per `batchMs` (default 1000) carries the pending frames of **all** connections. Control frames ride the
  same cadence.
- Optional reply **shards**: `shards` reply topics, a connection's by hash of its id, so a consumer doesn't
  receive every client's batch of a busy provider.

## Consequences

- A busy provider costs `600 000 / batchMs` messages per 10 minutes (600 at 1 s, 300 at 2 s) **as long as a batch
  fits one message (96 KiB)**. Beyond that the cost grows with the bytes: about two 40-tokens/s streams at `batchMs`
  1000 (measured 2026-12-01, see `../rln-measurements.md`, which also describes a packing bug). Providers need a
  higher RLN tier than 100.
- A consumer costs ~3 messages per chat turn: inside the cap.
- Consumers receive (and discard, encrypted) other clients' frames on their reply shard: bandwidth for an
  anonymity set. Shards bound it.
- Streaming granularity is `batchMs`: text arrives in one-second bursts after the first token.

## Evidence

Private Delivery network, real proxy-router + Ollama: a 30 s answer = provider 28 messages; 5 concurrent answers
over 47 s = provider 45. Public logos.test: a 87 s answer = 62; 3 concurrent = 34.
