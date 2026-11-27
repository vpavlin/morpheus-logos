# `morpheus_client`: reference

A Basecamp core module (universal, Basecamp 0.3.2, builder 0.3.3) that makes Basecamp a **Morpheus consumer**:

- It runs **Morpheus's own consumer node** (proxy-router v7.20.0, the official release binary for the platform,
  pinned by hash in `client_core/flake.nix` and shipped inside the package). The module copies it into its data
  directory and starts and stops it; nothing is installed outside Basecamp.
- It creates a **wallet** on this machine (`<data>/wallet.key`, 0600). The key never leaves it; the consumer
  node gets it through its environment.
- It reads a **network description** from a gateway (`GET /config`): chain id, RPC, contract addresses, the
  provider and its model. On a testbed, it asks the gateway's **faucet** (`POST /fund`) once for an empty wallet.
- It configures **`morpheus_bridge_core`** as the consumer bridge: a route to the provider on the provider's
  registered endpoint (`127.0.0.1:3989` on the testbed), which the consumer node dials. The bridge key is learned
  from the provider's signed announcement.
- It offers an **OpenAI-compatible API** on `http://127.0.0.1:8790/v1` (`GET /models`, `POST /chat/completions`,
  streaming or not). It opens a Morpheus session (on chain, 1 hour, direct payment) on the first chat, renews it
  before it ends, and retries once with a new session on a session error.

## Methods

| Method | Purpose |
|---|---|
| `about()` | name, version |
| `status()` | `phase`, `wallet`, `balances` (ETH, MOR), `network`, `node` (running, API, log file), `session` (id, seconds left), `openai` (the URL), `chats`, `error` |
| `setGateway(url)` | use another network gateway; restarts the consumer node |
| `fund()` | ask the faucet again (at most once per 10 minutes per wallet) |
| `closeSession()` | close the current session (a new one opens on the next chat) |
| `setRunning("true"/"false")` | start or stop the consumer node |

Environment (for headless runs): `MORPHEUS_GATEWAY`, `MORPHEUS_CLIENT_DATA`, `MORPHEUS_CLIENT_PORT`.

## The testbed gateway (atlas, office mesh)

`http://[fdb0:9afc:a5ef:1b53:ddb5:f076:5ba1:6aad]:8547` (the default). It runs `testbed/live/`: a local chain with
Morpheus's contracts (**not Base**; chain id 31337), the provider node with Ollama, the provider bridge on the
public logos.test network, and `gateway.cjs`:
- `/config`: the network description;
- `/rpc`: the chain's JSON-RPC, reads and signed transactions only;
- `/fund`: 1 ETH + 1000 test MOR.

Services: `systemctl --user status morpheus-chain morpheus-pnode morpheus-pbridge morpheus-gateway`. A chain restart
redeploys the same contract addresses, but balances and sessions start over: the client asks the faucet again.
