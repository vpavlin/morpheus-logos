# Try it: Morpheus in Basecamp over Logos Delivery

**Not open to outside testers yet.** The modules are in a private repository, and the test chain and provider are on
a private network. Public testing waits for test MOR on Base Sepolia (`../networks/base-sepolia.json`). To run
everything yourself on one machine, see [`testing.md`](testing.md).

**The path:** the "Morpheus over Logos" app → `morpheus_client` (Morpheus's own consumer node, your wallet) →
`morpheus_bridge_core` → the public logos.test Delivery network → the provider's bridge → the Morpheus provider node →
the model. Sessions are opened on a local test chain running Morpheus's contracts, paid with test MOR. It isn't Base.

With access to a testbed gateway:

1. **Install "Morpheus over Logos"** with its dependencies. `delivery_module` 0.4.0 and the RLN modules come from the
   Logos Official catalog.
2. **Point the client at the gateway** if it isn't the default: `morpheus_client` → `setGateway(url)`.
3. **Open the app.** Network, Wallet (funded by the faucet), Morpheus node and Logos Delivery get a check mark.
4. **Chat under "Try it".** The first message opens a session on chain.
5. **Optional, AI Gateway:** an OpenAI-compatible connector with base URL `http://127.0.0.1:8790/v1` and any API key. It
   gets labelled "local" because the URL is on your computer, but the prompts do go to the provider.

**If something stays unchecked:** the app's red line and `morpheus_client.status` → `error` say why.
`morpheus_bridge_core.status` shows `sending`, `meshPeers` and whether the provider's key is known. The consumer node's
log path is in the client's status.
