# `morpheus_bridge_core`: reference

A Logos core module (universal interface, Basecamp 0.3.2 / `logosctl`, builder 0.3.3) that tunnels Morpheus
proxy-router connections over Logos Delivery. It depends on `delivery_module` (v0.3.2).

## Roles

| Role | Runs next to | Does |
|---|---|---|
| `provider` | a P-node (Morpheus provider proxy-router) | listens on the provider's Delivery topics, dials the P-node for each tunnelled connection, announces its signed certificate |
| `consumer` | a C-node (Morpheus consumer proxy-router), e.g. inside Basecamp | listens on a local port per route; the C-node dials it as the provider's endpoint |

## Methods

All return JSON text.

| Method | Purpose |
|---|---|
| `about()` | name, version, wire version |
| `status()` | `status`, `ready` (node), `sending` (relay mesh up, ADR 0005), `meshPeers`, `role`, `bridgeKey`, `node`, `topics`, `tunnel` (counters, connections, `directory`), `dupMsgsDropped`, `error` |
| `configure(configJson)` | validate, save (`<data>/config.json`) and apply. Changing only bridge settings keeps the node; changing `network` restarts it |
| `bridgeKey()` | this bridge's X25519 public key (hex) |
| `nodeInfo()` | the Delivery node's `peerId` and listen addresses (for static peering on a private network) |
| `certMessage(days)` | provider: the exact text to sign for a certificate valid that many days (1-365, default 90) |
| `setCert(certJson)` | provider: verify, store (`<data>/cert.json`) and announce `{provider, bridgeKey, expires, sig}` |

## Configuration

```jsonc
{
  "role": "provider",                 // or "consumer"
  "network": { … },                   // delivery node options; default: logos.test without RLN
  "rln": false,                       // true: the logos.test preset with RLN (needs a membership)
  "batchMs": 1000,                    // provider: one reply message per batch (50..10000), ADR 0003
  "shards": 1,                        // provider: reply topics (1..16)
  "peerlessSeconds": 30,              // restart a node stuck at 0 peers; 0 = off (private networks)
  "provider": {                       // role provider
    "address": "0x…",                 // the provider's on-chain address
    "pnode": "127.0.0.1:3334",        // the P-node's MOR-RPC (PROXY_ADDRESS)
    "cert": { … }                     // optional: the signed certificate (or setCert)
  },
  "routes": [                         // role consumer
    { "provider": "0x…", "listen": 3989, "bridgeKey": "<hex>", "shards": 1 }
                                      // bridgeKey optional: learned from the signed announcement (ADR 0006)
  ]
}
```

Environment: `MORPHEUS_BRIDGE_DATA` (data directory; default the instance persistence path, else
`~/.morpheus_bridge`), `MORPHEUS_BRIDGE_CONFIG` (JSON text or `@file`, read at start).

Data directory (0700): `bridge_key.hex` (the X25519 private key, 0600), `config.json`, `cert.json`.

## Operating a provider bridge

1. Install `delivery_module` and `morpheus_bridge_core`, load the bridge, and configure:
   `configure({"role":"provider","provider":{"address":"0xYOU","pnode":"127.0.0.1:3334"}})`.
2. Get the text to sign: `certMessage("90")` → `{message, provider, bridgeKey, expires}`.
3. Sign `message` with the provider's key, EIP-191 `personal_sign`, for example:
   `cast wallet sign --private-key $KEY "$MESSAGE"` or a hardware wallet. The key never touches the bridge.
4. `setCert({"provider":…, "bridgeKey":…, "expires":…, "sig":"0x…"})`. The bridge announces it at once and every
   5 minutes.
5. Renew before `expires` (a new `certMessage` and `setCert`). Rotating the bridge key (delete `bridge_key.hex`)
   needs a new certificate.

## Using a provider from a consumer

`configure({"role":"consumer","routes":[{"provider":"0xPROVIDER","listen":3989}]})`, then point the C-node at
`127.0.0.1:3989` for that provider. The first connection waits until the bridge has the provider's key (a Store
replay of a recent announcement, or the answer to its query: usually a few seconds).

## RLN budget

Consumer: ~3 messages per chat turn + 1 query until a key is known. Provider: `600000 / batchMs` messages per
10 minutes while busy (until a batch fills a message: about two fast streams, see `rln-measurements.md`), ~2 for announcements. See ADR 0003.
