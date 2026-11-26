# 0002: Sealing and the `mlb/1` wire format

2026-11-26 · accepted

## Context

Delivery relays see every message on a topic. Morpheus encrypts answers but prompts only when the provider
advertises `prompt-enc:ecies` (and the consumer looks it up), so a relay could read prompts. The tunnel must also
keep frames from being moved between connections or providers.

## Decision

- **Keys.** The provider bridge has a static X25519 key (persisted, `bridge_key.hex`, 0600). The consumer makes an
  **ephemeral** X25519 key per connection. `shared = X25519(eph, static)`; an all-zero shared secret (low-order
  point) is refused.
  `k_c2p = HKDF-SHA256(shared, salt = connId, info = "mlb/1 c2p")`, `k_p2c` likewise with `"mlb/1 p2c"`.
- **AEAD.** ChaCha20-Poly1305; nonce = 4 zero bytes ‖ 64-bit sequence (big-endian), unique per key and direction.
  Associated data = `"mlb/1" | provider | connId | kind | seq`.
- **Wire.** One Delivery message = `{"v":1,"f":[frame…]}`, frame = `{"c":connId,"k":kind,"s":seq,"b":base64(sealed)}`.
  - `o` open (seq 0, carries `"e"`: the ephemeral public key; plaintext = 8-byte send time, ADR 0007),
    `d` data (≤ 32 KiB plaintext), `x` close: one ordered sequence per direction.
  - `n` NACK (sealed JSON list of missing seqs) and `h` high-water mark: control frames, sealed in their own nonce
    spaces (bit 63 and bit 62 set), so they never collide with the sequence.
- **Topics.** `/morpheus/1/p-<provider>-req/json`; `/morpheus/1/p-<provider>-res<k>/json` (k < shards);
  `/morpheus/1/providers/json` (ADR 0006).
- One message stays under 96 KiB of frames: the transport base64-encodes the JSON again (×4/3) and Delivery caps
  messages at 150 KiB.

## Consequences

- Relays never see content, whatever the provider's own encryption.
- Forward secrecy per connection on the consumer side; a stolen bridge key exposes connections whose traffic was
  recorded. Rotating the bridge key (a new certificate, ADR 0006) bounds that.
- JSON + base64 costs ~1.8× over raw bytes. A binary framing is a later optimisation; it would also need a new
  wire version.

## Evidence

`bridge_core/test/run-tests.sh`: seal/open round trip, wrong seq / AD / tampered ciphertext refused, frames moved
to another provider's topic refused, plaintext never on the wire.
