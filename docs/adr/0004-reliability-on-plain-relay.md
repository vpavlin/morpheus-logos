# 0004: Reliability in the tunnel, on plain relay

2026-11-26 · accepted

## Context

Delivery relay is best-effort. SDS Reliable Channels add ordering and repair but cost extra messages (sync, bloom
filters ~25 KB per message on delivery v0.39) and are built for long-lived shared logs, not short TCP streams.

## Decision

Plain relay, with the tunnel repairing its own streams:
- Receivers buffer out-of-order frames and **NACK** gaps older than 1.5 s (at most once per 1.5 s, ≤ 64 seqs).
- After 2.5 s of quiet following a send, a sender announces its **high-water mark** once, so a lost tail is
  noticed (it becomes a gap and gets NACKed).
- A consumer **resends an unanswered open** after 3, 6, 12, 24 and 48 s: the provider can't NACK an open it never
  got, since it has no keys for it. The backoff keeps a slow P-node (first answer > 3 s on a loaded machine) from
  causing duplicate opens.
- Frames that arrive before their open are held (≤ 256, 10 s).
- Senders keep their last 512 frames per connection for retransmission; closed connections linger 30 s.
- A provider sends a NACK off-cadence (a stalled stream is worth a message); everything else waits for the batch.

## Consequences

- Loss costs messages only when it happens; a clean network costs nothing extra.
- No flow control: a reader that can't keep up isn't slowed down (fine for chat answers; not for bulk transfer).
- Frames beyond the 512 kept can't be repaired (a very long gap breaks the connection; the C-node retries).

## Evidence

Simulated network with 15% loss, 10% duplicates, 300 ms jitter: 10/10 requests and answers intact. Real
proxy-router at 10% loss: session open + two streamed answers intact, provider 10 retransmits.
