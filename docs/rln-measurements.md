# RLN and bandwidth: measurements (2026-12-01)

*Corrected 2026-12-02: bytes per token (the first version divided by the nominal 40 tokens/s instead of the tokens
that went through), the framing factor, why messages grow with streams, and two claims that weren't established.*

What it costs, in Logos Delivery messages and bytes, to serve Morpheus inference over the bridges. Measured on the
**public logos.test network** (delivery_module 0.4.0, RLN off) with `testbed/rln/` (raw logs: `results-2026-12-01.*`).

## Setup

- **Provider:** a Morpheus provider node behind a fake model streaming at up to **40 tokens/s per answer** (so the
  numbers reflect the transport, not the test machine's CPU), 400 tokens per answer.
- **Consumers:** one wallet and one consumer node per stream, 8 in all. A second session from the same wallet
  failed in this rig with `SessionDuplicateApproval`. The cause wasn't traced, and it isn't a general limit: the same
  wallet had opened several sessions on one bid in earlier tests.
- **Bridges:** one provider bridge, one consumer bridge, `batchMs` 1000. **Both ran on the same machine and
  connection**, and only one run was made per level.
- **Compression:** measured in the tunnel as per-connection streaming zlib (level 6, sync flush per frame); nothing
  compressed was sent.
- Each level: N users doing back-to-back answers for at least 5 minutes; counters diffed and scaled to 10 minutes.

## Results

| Streams | Tokens/s that got through | Provider msgs / 10 min | Average message (before transport base64) | Wire KiB/s | Provider retransmits | Consumer msgs / 10 min (all users) |
|---|---|---|---|---|---|---|
| 1 | 34 | **566** | 45 KiB | 57 | 0 | 155 |
| 2 | 61 | **1,028** | 45 KiB | 103 | 257 | 223 |
| 4 | 78 | **1,564** | 47 KiB | 164 | 7,151 | 487 |
| 8 | 40 | 857 | 47 KiB | 90 | 8,724 (6 chats timed out) | 158 |

**Bytes per streamed token** (1-2 streams, few or no retransmits):
- **~890 B** of Morpheus data: its own message per token, signed and ECIES-encrypted, as text in JSON;
- **~1.7 KB** on the wire: our framing costs **1.9x** (JSON + base64: 1.43x, then the transport's base64: 1.33x);
- zlib on the Morpheus data: **1.76x** smaller.

## What it means

1. **One continuous stream is ~570 messages per 10 minutes:** one per second.
2. **The cost is flat only until a batch reaches the 96 KiB message cap.** At these token sizes that is about two
   40-tokens/s streams. Beyond it, messages grow with bytes.
3. **A packing bug in our tunnel makes it worse than it has to be** (found 2026-12-02, not fixed yet): a full batch
   goes out as one ~95 KiB message plus a tiny leftover. Engine simulation, 40 tokens/s per stream, no loss:

   | Streams | Messages / 10 min today | With the fix |
   |---|---|---|
   | 1 | 600 | 600 |
   | 2 | 1,240 | 630 |
   | 3 | 1,870 | 950 |
   | 4 | 2,490 | 1,265 |

4. **Throughput stopped scaling past two streams.** Retransmits rose sharply from ~100 KiB/s on the wire, and at 8
   streams chats timed out. **The cause isn't isolated:** lost messages, late ones (the tunnel asks again after
   1.5 s), the shared machine and uplink, or relay limits. The tunnel's retransmits have no congestion control, so
   they add load when things are already slow.
5. **A consumer sends ~3 messages per answer** in single-stream use: ~155 per 10 minutes when chatting nonstop,
   ~30 at an answer a minute.

## Levers

| Lever | Where | Effect |
|---|---|---|
| Fix the batch packing | our tunnel | up to 2x fewer provider messages above one stream (simulated) |
| Binary frames instead of base64 in JSON in base64 | our wire format | up to 1.9x fewer bytes (the measured overhead) |
| zlib in the tunnel | our tunnel | 1.76x fewer Morpheus bytes (measured) |
| Congestion control | our tunnel | should stop the collapse; not tested |
| Batch tokens before Morpheus signs and encrypts them | Morpheus, or a native client | large, because the per-token signature and encryption dominate; **not measured** |

## RLN budget

- **Demo** (one answer at a time): 600 messages / 10 min is enough for the provider, with little headroom while it
  streams continuously. 100 is enough for a consumer at a normal chat pace.
- **Several concurrent fast streams:** today's encoding doesn't fit 600. With the packing fix, binary frames and zlib
  together, the bytes per token would drop about 3x, which would put roughly 5-6 such streams in one message per
  second. That is arithmetic from the numbers above, not a measurement.
