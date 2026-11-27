# Try it: Morpheus in Basecamp over Logos Delivery

What happens: AI Gateway → `morpheus_client` (Morpheus's consumer node on your machine, your wallet) →
`morpheus_bridge_core` → the public Logos Delivery network → the provider bridge on atlas → the Morpheus provider
node → Ollama. Payment is a real Morpheus session on a test chain (atlas, not Base) with test MOR.

You need: Basecamp 0.3.2 on the office mesh (the client reaches atlas at its mesh address).

1. **Install** from the LAN repository: `morpheus_client` (it pulls `morpheus_bridge_core`; `delivery_module`
   comes from the Logos Official catalog).
2. **Wait ~30 s.** In Basecamp's module methods, `morpheus_client` → `status`. You should see your `wallet`, ETH and
   MOR after the faucet (about 15 s), `node.running: true`, and `openai: http://127.0.0.1:8790/v1`.
3. **AI Gateway** → add a connector: OpenAI-compatible, base URL `http://127.0.0.1:8790/v1`, any API key. The model
   `qwen2.5:3b` appears.
   - AI Gateway labels loopback URLs "local". This one isn't: your prompt goes to the provider (sealed on the
     way). A proper preset with the right label is a follow-up.
4. **Chat.** The first message opens a session on chain (a second or two), then the answer streams back.

Where to look when something's off:
- `morpheus_client.status` → `error` (gateway unreachable, faucet, consumer node exited, session refused);
- `morpheus_bridge_core.status` → `sending`, `meshPeers`, `tunnel.directory.known` (has it learned the provider's
  key?), `retransmits`;
- the consumer node's log: `node.log` in the path `status` shows.

Known: the provider's Ollama shares atlas with other work and can be slow (seconds per token when atlas is busy).
