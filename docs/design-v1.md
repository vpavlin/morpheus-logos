# Morpheus over Logos Delivery, V1: carry the traffic, not just the control plane

> **Corrected 2026-12-02:** the estimates below say a provider's message count is flat whatever its number of users.
> Measured, that holds only until a batch fills a message, about two fast streams. Current numbers:
> [`rln-measurements.md`](rln-measurements.md).

> The decisions made while building this are in [`docs/adr/`](adr/README.md); the module reference is
> [`bridge-module.md`](bridge-module.md), the test guide [`testing.md`](testing.md).

2026-11-26. Background research: `vpavlin/ai-gateway-basecamp` docs/research-morpheus-p2p.md. External pitch:
https://data.vpavlin.xyz/u/morpheus-logos/.

## Decision: V1 carries the prompts and the answers

Control-plane-only (discovery, ping, approvals over Delivery; answers over direct TCP) protects comparison
shopping and makes encryption the default. The two things that make Delivery *valuable* need the data plane:
- providers without a public IP;
- consumers whose IP the provider never sees.

So V1 tunnels the **whole** Morpheus connection over Delivery. Control-plane-only remains a mode, not the goal.

## What a client and a provider need to hold, in RLN terms

**Fixed numbers today** (liblogosdelivery source, `logos-rln-budget` skill):
- 100 messages per 10-minute epoch per membership, hard-capped (`MAX_MESSAGE_LIMIT=100`);
- shared by every app on that node;
- 150 KiB per message.

| Traffic | Messages |
|---|---|
| Open a session (capabilities, `session.request`, the approval) | ~3 out, ~3 back |
| One chat turn: the prompt | 1 (any prompt up to ~150 KiB) |
| One answer, **one message per stream** | streamed in batches: first batch at TTFT, then every ~2 s, at most ~8; a typical 10-second answer ≈ 5-6 |
| Close / report | ~1 out, ~1 back |
| Provider presence announcement | 1 every few minutes |

**A client is easy:**
- Even heavy use (2 turns a minute) is ~20-25 messages per 10 minutes, **inside today's 100**.
- It is shared with the user's other Logos apps, so AI would use a quarter of the budget.
- Receiving is free: RLN meters only publishing.

**A provider is the hard part,** and how it answers decides the number:
- **One message per stream:** ~5-6 messages per answer. A single-GPU provider answering 20-40 requests a
  minute needs ~1,000-2,500 per 10 minutes, **10-25× today's cap**.
- **Multiplexed (the design here):** every ~1-2 s the provider sends **one** sealed message carrying the
  pending chunks of **all** its active streams, addressed by connection id inside the encrypted payload.
  - The cost is flat: **300-600 messages per 10 minutes, whatever the number of users**, until 150 KiB/s is
    full (thousands of tokens per second).
  - That's **3-6× today's cap**, so a provider needs a higher-rate membership or a few memberships.
  - Price: clients receive the batch of everyone on that provider's reply topic and keep only their own
    (encrypted). Fine for desktops. Shard the topic (N reply topics by connection id) to bound it. A bonus: an
    anonymity set among a provider's clients.
- **Ask for Logos:** a membership tier above 100/epoch for service nodes (providers, hubs). The same question
  is already open for our sync hubs.

**Development** runs on a private Delivery network with RLN off (`preset:""`), measuring real counts.

## Architecture

```
Basecamp (later: morpheus_core, an ai-connector/1 module)
  └─ C-node (Morpheus proxy-router, consumer)  ──TCP──>  c-bridge  ══ Logos Delivery ══  p-bridge  ──TCP──>  P-node  ──>  LLM (Ollama…)
```

- **Bridges are byte tunnels for Morpheus TCP connections.** They don't parse MOR-RPC, so nothing on
  Morpheus's side changes and future MOR-RPC versions just work.
- **Frames:** `open` / `data` / `close`, with a connection id and sequence numbers.
  - The data in each Delivery message is **sealed**: X25519 + ChaCha20-Poly1305, with the consumer's
    ephemeral key and the p-bridge's published key.
  - So relays never see content, even for providers that don't encrypt prompts themselves.
- **Topics:**
  - `/morpheus/1/p-<provider>-req/json`: requests to a provider;
  - `/morpheus/1/p-<provider>-res<shard>/json`: the multiplexed answers;
  - `/morpheus/1/providers/json`: announcements of bridge certificates signed with the provider's on-chain key,
    and consumers' queries (ADR 0006).
- **Trust:**
  - A fake bridge can't impersonate a provider: the provider's own MOR-RPC messages are signed with its
    on-chain key, and the C-node checks them.
  - A fake bridge can only drop traffic (a DoS).
  - The bridge certificate is signed by the provider's on-chain key, so nobody else can announce a bridge key for
    a provider (ADR 0006).
- **Implementation:** the bridges are **Logos core modules** (C++, universal), using `delivery_module`.
  - Headless on a provider box via `logosctl`, or inside Basecamp for the consumer.
  - TCP via `QTcpServer` / `QTcpSocket`.
- **Dialing:** the C-node dials the provider `endpoint` from the registry.
  - In our local testbed we register the c-bridge's local address as the endpoint.
  - For real use: an endpoint-override map in the C-node (a small patch), or a registry convention
    `logos://<provider>`. One of the asks to Morpheus.

## Testbed: no test MOR needed

- **Chain:** Hardhat's local node, with Morpheus's own contracts deployed by their migration
  (`smart-contracts/deploy/1_full_protocol.migration.ts`) and MOR minted locally.
- **Nodes:** proxy-router as P-node (model: local Ollama) and as C-node, both pointed at the local chain.
- **Delivery:** two logosctl sessions with the bridges, on a private RLN-off network.
- **Proof:** a streamed chat completion C-node → bridges → P-node → Ollama and back, with real message
  counts.

## Status and measurements (2026-11-26)

**Built:**
- `bridge_core/src/mlb_tunnel.hpp`: the tunnel engine. Pure C++, OpenSSL; 30/30 tests over a simulated network
  with loss, reordering, duplicates, tampering and replays (`bridge_core/test/run-tests.sh`).
  - Sealing: X25519 (consumer ephemeral × bridge static) → HKDF-SHA256 → ChaCha20-Poly1305. Associated data
    binds every frame to provider | connection | kind | sequence.
  - Reliability: NACK on gaps, a high-water mark after a quiet spell (tail loss), resending an unanswered open,
    buffering frames that arrive before their open, refusing replayed opens.
  - Batching: consumer ~30 ms; provider first answer bytes at ~50 ms (time to first token), then one message per
    `batchMs` (1 s) for **all** connections; optional reply shards.
- `bridge_core/src/mlb_bridge.hpp`: the Qt TCP glue (consumer listens; provider dials the P-node).
- `bridge_core` as a Logos core module (`morpheus_bridge_core`, delivery_module v0.3.2, builder 0.3.3).
- `testbed/local`: Morpheus's own contracts on a local Hardhat chain, provider/model/bid registered, proxy-router
  as P-node (→ Ollama qwen2.5:3b) and C-node. `up.sh`, `chat.sh`.

**Proven with the real proxy-router** (`tools/mlb_pair`: both bridges in one process, in-process network):

| Run | What went through the tunnel | Consumer msgs | Provider msgs |
|---|---|---|---|
| 80 ms latency | on-chain session open (ping, capabilities, session.request) + one 19 s streamed answer | 6 | 17 |
| 150 ms latency, **10% loss** | session open + a 27 s and a 7 s streamed answer | 13 | 35 (10 retransmits) |

**Findings:**
- **Bytes:** Morpheus encrypts every streamed chunk separately (ECIES, hex), about 1.5 KB per token chunk. A
  700-character answer was ~228 KB. At one message per second that's far below Delivery's 150 KiB/message, but it
  is the bandwidth that Delivery relays carry. Asking Morpheus for batched or binary encryption would cut it 3-5×.
- **The P-node posts its registered endpoint to portchecker.io at every start** (a third party learns every
  provider's address). Irrelevant with the bridge (the endpoint is a local address), but a privacy point for the pitch.
- **Testbed traps:** Hardhat's 1970 `initialDate`, missing Multicall3 on a fresh chain, the C-node waits for one
  confirmation block (needs interval mining), and model ids are derived from (owner, base id).

### Over real Logos Delivery (2026-11-26)

`morpheus_bridge_core` in two `logosctl` sessions (delivery_module v0.3.2), on a **private** Delivery network
(cluster 77, RLN off, loopback; nothing on the public fleet), with the real proxy-router C-node and P-node and
Ollama (qwen2.5:3b). `testbed/delivery/bench.sh`:

| Phase | Consumer msgs | Provider msgs | Notes |
|---|---|---|---|
| On-chain session open + a short chat | 6 | 5 | ping, capabilities, session.request, the chat |
| One long streamed answer (30 s, 179 chunks, 213 KiB) | 3 | 28 | ~1 per second of streaming (`batchMs` 1000) |
| 5 concurrent streamed answers (47 s) | 11 | 45 | ~1 per second of activity, not per stream |

- No retransmits on the private network.
- The local Ollama answered the 5 concurrent requests one after another (first tokens at 0.8-39 s), so these
  streams barely overlapped. With a GPU serving them in parallel, the provider count stays ~1 per second while
  the per-stream cost would have been 5×.
- **What this means for RLN:**
  - a provider busy all the time sends **600 messages per 10 minutes at `batchMs` 1000, 300 at 2000**, whatever
    its number of users;
  - a consumer sends ~3 messages per chat turn.
- **Delivery delivers every message twice to the module** (the vendored transport subscribes `messageReceived`
  again after the node is ready, for an old SDK bug). The module now drops repeats by message hash. WhisperBox
  carries the same transport and absorbs this by event id.

### Over the public logos.test network (2026-11-26, RLN off)

Same rig with `NET=public`: both bridge nodes join the public logos.test fleet (cluster 2, autosharded, no
static peering), and the bytes cross the fleet's relays. With Václav's OK. Both nodes were ready ~14 s after
start. `NET=public N=3 bench.sh`:

| Phase | Consumer msgs | Provider msgs | Retransmits |
|---|---|---|---|
| On-chain session open + a short chat | 38 | 14 | consumer 20, provider 6 |
| One long streamed answer (146 chunks, 176 KiB) | 5 | 53 | 0 |
| 3 concurrent streamed answers | 7 | 50 | 0 |

- **It works on the public fleet:** the session open and every answer arrived complete.
- **The first phase paid for a young mesh:** the bridges were "ready" (node started) before the gossip mesh
  for the shard had formed, so the first opens and requests were lost and resent (open retry, high-water
  mark, NACK).
  - Fix to do: report ready only once the node has relay peers on our shard, or send a probe and wait for its
    echo.
  - After that, zero retransmits.
- **The answers were slower than on the private run:** the long one took 62 s.
  - The cause was the machine, not Delivery: the test machine was at load 8, and a direct Ollama request for the same prompt
    timed out at 120 s.
  - The provider still sent ~1 message per second of streaming.

### After the fixes (2026-11-26, ADRs 0005-0008)

Signed certificates (the consumer learns the bridge key; nothing configured by hand), the relay-mesh send gate,
joined send topics, Store history dropped, timestamped opens, open-retry backoff.

| Network | Phase | Consumer msgs | Provider msgs | Retransmits |
|---|---|---|---|---|
| private | session open + short chat | 6 | 5 | 0 / 0 |
| private | one long answer (172 chunks, 205 KiB) | 3 | 61 | 0 / 0 |
| private | 3 concurrent answers | 7 | 30 | 0 / 0 |
| public logos.test | session open + short chat | 8 | 6 | 1 / 0 (was 20 / 6) |
| public logos.test | one long answer (204 chunks, 244 KiB, 105 s) | 3 | 89 | 0 / 0 |
| public logos.test | 2 concurrent answers | 7 | 58 | 0 / 0 |

The answers were slow because the local Ollama shared a loaded machine: ~1 provider message per second of
streaming holds. Tests: 58 engine checks + 10 Qt integration checks (`bridge_core/test/run-tests.sh`).

### First real user (2026-12-01)

Václav's own Basecamp, installed from the LAN repo: the "Morpheus over Logos" app pulled `morpheus_client` and
`morpheus_bridge_core` 0.2.0 (`delivery_module` 0.4.0 and the RLN chain came from Logos Official). His wallet was
funded by the testbed faucet; AI Gateway, pointed at the client's local OpenAI-compatible API, got a session
opened on the test chain and a **streamed** answer from the test provider, over the public logos.test
network.

Found on the way:
- Basecamp sandboxes `ui_qml` views: no network access. The view's chat goes through the core
  (`chatStart` / `chatJob`).
- The test machine's firewall blocked the testbed gateway's port for other machines until it was opened to the
  private network's range.
