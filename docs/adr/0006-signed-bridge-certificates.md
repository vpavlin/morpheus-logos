# 0006: Signed bridge certificates and the provider directory

2026-11-26 · accepted

## Context

A consumer seals to the provider bridge's X25519 key. Configuring that key by hand doesn't scale, and an
unauthenticated announcement would let anyone publish their own key for a provider and read its traffic (prompts
in clear when the provider doesn't encrypt them itself).

## Decision

- **Certificate.** The provider's operator signs, once, with the provider's **on-chain key** (EIP-191
  `personal_sign`: any wallet, `cast wallet sign`, ethers):
  ```
  morpheus-logos bridge certificate v1
  provider: 0x…            (lowercase)
  bridge key: <64 lowercase hex>
  expires: <unix seconds>
  ```
  `{provider, bridgeKey, expires, sig}` is valid if the recovered signer is the provider, it hasn't expired, and
  it expires within 400 days. The bridge **never holds the provider's key**: the module gives the exact text
  (`certMessage(days)`) and stores the signed result (`setCert`), or takes it from config (`provider.cert`).
- **Directory** on `/morpheus/1/providers/json`:
  - `{"v":1,"t":"ann","cert":…,"shards":N,"at":ms}`: the provider bridge announces at start, every 5 minutes,
    and in answer to a query (at most once per 10 s);
  - `{"v":1,"t":"q","provider":"0x…"}`: a consumer asks right away and every 30 s until it knows a key.
- A consumer route may leave out `bridgeKey`; local connections wait (≤ 30 s) until a verified announcement
  brings it. A key configured by hand is never overridden by announcements.
- keccak256 is implemented in the module (no dependency on the OpenSSL version shipping KECCAK-256); secp256k1
  recovery uses OpenSSL EC primitives.

## Consequences

- Consumers need only the provider's address, which they already get from the chain.
- Forged announcements are rejected (counted in `directory.rejected`).
- RLN cost: ~2 messages per 10 minutes per provider, plus answers to queries.
- Key rotation = a new certificate; consumers switch for new connections when they see it.
- Revocation before expiry isn't possible: keep certificates short (the module offers 1-365 days, default 90).

## Evidence

Tests: keccak vectors, recovery of an ethers `signMessage` signature, own signatures, certificate checks (wrong
signer, swapped key, expired, too long, checksummed address), directory query → answer → learn, forged
announcement rejected. End to end: a consumer with no configured key learned it over Delivery (private and public)
and carried the session open and chats; a connection made before the key arrived waited and then went through.
