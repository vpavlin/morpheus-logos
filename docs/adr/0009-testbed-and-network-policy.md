# 0009: A local testbed with no tokens; private network first, public with consent

2026-11-26 · accepted

## Context

Testing against Base mainnet or Sepolia needs MOR, and public Delivery tests put our traffic on a shared test fleet.

## Decision

- **Chain:** Hardhat locally, with **Morpheus's own contracts** (diamond + facets), a local MOR token, a delegate
  registry and Multicall3 at its canonical address; one provider, model and bid registered. The real
  proxy-router runs as P-node (→ local Ollama) and C-node (`testbed/local`).
- **Delivery:** two `logosctl` sessions with `delivery_module` + `morpheus_bridge_core` on a **private** network
  (cluster 77, one shard, loopback, RLN off, static peering) by default; `NET=public` joins logos.test with RLN off,
  only with the owner's consent (given 2026-11-26).
- `tools/mlb_pair` runs both bridges in one process with a simulated network, for quick loops against the real
  proxy-router.

## Consequences

- Everything but the chain's economics runs on one machine, reproducibly (`up.sh`, `bench.sh`).
- The private network hides autosharding and young-mesh effects (ADRs 0005 and 0008 were found only on the public
  network): run public before calling a change done.
- Traps the testbed hit: Hardhat's 1970 `initialDate`, missing Multicall3, the C-node waiting for one confirmation
  block (interval mining), model ids derived from (owner, base id), `apiUrl` needing the full completions path, and
  the P-node posting its endpoint to portchecker.io at start.
