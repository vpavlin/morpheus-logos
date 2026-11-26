# 0008: Join the topics you publish on

2026-11-26 · accepted

## Context

On logos.test, content topics are autosharded over 8 shards: a provider's request and reply topics can land on
different shards. The provider only subscribed to its request topic, so it published replies on a shard whose
relay mesh it wasn't part of: replies trickled through or got lost (42 retransmits, consumer NACKs, and a session
open that timed out after 30 s). The private network has one shard, so it never showed there.

## Decision

- The tunnel exposes `sendTopics()` (provider: its reply shards; consumer: the request topics of its routes) and
  the bridge joins them with the listen topics and the directory topic.
- Frames on a topic we only publish on are ignored (Delivery hands a node its own messages:
  `otherTopicDropped`), never fed to the tunnel.

## Consequences

- Each side relays (and receives) the other direction's traffic for its topics: more bandwidth, the price of being
  in the mesh.
- Our own messages come back and are dropped by topic.

## Evidence

Public logos.test, before → after: session open failed (provider retransmits 42) → session open + short chat with
1 consumer retransmit, long and concurrent answers with none.
