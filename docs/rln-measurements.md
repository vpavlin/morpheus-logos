# RLN and bandwidth: measurements (2026-12-01)

What it costs, in Logos Delivery messages and bytes, to serve Morpheus inference over the bridges. Measured on the
**public logos.test network** (delivery_module 0.4.0, RLN off) with `testbed/rln/` (raw logs: `results-2026-12-01.*`).

## Setup

- **Provider #2:** a Morpheus provider node behind a fake model streaming at **40 tokens/s per answer** (GPU-like,
  so the numbers reflect the transport, not atlas's CPU), 400 tokens per answer.
- **Consumers:** 8 wallets, each with its own consumer node. Morpheus allows one open session per user and bid, so N
  concurrent streams need N users.
- **Bridges:** one provider bridge, one consumer bridge, `batchMs` 1000.
- **Compression:** measured live in the tunnel as per-connection streaming zlib (level 6, sync flush per frame).
- Each level: N users doing back-to-back streamed answers for ~5 minutes; counters diffed and scaled to 10 minutes.

## Results

| Concurrent streams | Answers | Provider msgs / 10 min | Consumer msgs / 10 min (all users) | Provider wire KiB/s | Provider retransmits |
|---|---|---|---|---|---|
| 1 | 26 | **566** | 155 | 57 | 0 |
| 2 | 47 | **1,028** | 223 | 103 | 257 |
| 4 | 69 | **1,564** | 487 | 164 | 7,151 |
| 8 | 77 | 857 (collapsed: 6 chats timed out) | 158 | 90 | 8,724 |

**Bytes per streamed token** (1-2 streams):
- ~700-760 B of tunnel plaintext: Morpheus's own message per token, signed and ECIES-encrypted, hex in JSON.
- ~1.3-1.45 KB on the wire after our framing (JSON + base64, base64 again by the transport: 1.43×).
- zlib on the plaintext: **1.76×** (the encrypted part doesn't compress).

## What it means

1. **One continuous stream ≈ 570 messages per 10 minutes.** The provider sends one message per second, plus a fast
   first message per answer. A 600 / 10 min membership is just enough for **one provider serving one stream at a
   time, continuously**, with no headroom.
2. **Beyond one stream, bandwidth decides, not batching.** At 40 tokens/s a stream is ~57 KiB/s on the wire. A
   one-second batch for 2+ streams exceeds the 96 KiB message cap, so it splits into several messages: cost grows
   again with the number of streams.
3. **The public network starts losing messages above ~100 KiB/s from one node.**
   - At 2 streams: 257 retransmits. At 4: 7,151, throughput falls behind. At 8: collapse.
   - The tunnel's NACK/retransmit has **no congestion control**, so under loss it adds load. That needs fixing:
     back off retransmits, cap in-flight bytes.
   - The cause of the loss (relay rate limits, message size near the 150 KiB cap, gossip behaviour) isn't
     isolated yet.
4. **Consumers:** ~3 messages per answer (request, close, high-water mark). A continuously chatting user (an answer
   every ~11 s) costs ~155 per 10 minutes, over a 100 membership. A realistic user (an answer a minute) costs ~30.

## Levers, by expected effect

| Lever | Where | Expected effect |
|---|---|---|
| Batch tokens before Morpheus signs and encrypts them (e.g. every 250 ms instead of every token) | Morpheus (an ask), or a native client in our module | 5-10× fewer bytes: the per-token signature and ECIES overhead dominate |
| Binary frames instead of JSON + base64 inside base64 | our wire format (new version) | 1.43× fewer bytes |
| zlib in the tunnel | our tunnel | 1.76× fewer bytes (measured) |
| Congestion control in the tunnel | our tunnel | stops the collapse under loss; doesn't change the steady cost |
| Fewer consumer control messages (close and high-water mark folded into the next message) | our tunnel | ~3 → ~1-2 per answer |
| `batchMs` 2000 | config | ~halves provider messages while bandwidth fits one message per batch; choppier streaming |

With binary frames + zlib (≈2.5×), one stream would be ~23 KiB/s and ~2-3 streams would fit one message per second
(~600 / 10 min). Serving 5-10 concurrent users within a few hundred messages per 10 minutes needs the token
batching before encryption, which only Morpheus (or our own consumer implementation) can do.

## Answer for the RLN budget

- **Demo (one provider, a handful of testers, mostly one answer at a time):** 600 / 10 min is enough. Consumers at
  100 / 10 min are fine at a normal chat pace.
- **A real provider (5-10 concurrent users):** on today's encoding ~2,000-4,000 / 10 min, and the network's
  bandwidth limit hits first. With our levers (binary + zlib + congestion control), roughly 1,000-1,500. With token
  batching before encryption, within ~600.
