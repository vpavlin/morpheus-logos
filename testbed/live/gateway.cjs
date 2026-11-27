// The testbed's face on the mesh: one port for remote clients (a Basecamp with morpheus_client).
//   GET  /config  → chain id, RPC URL, contract addresses, provider, model: everything a client needs
//   POST /rpc     → JSON-RPC to the local Hardhat chain, read methods and signed transactions only (no
//                   eth_sendTransaction with Hardhat's unlocked accounts, no hardhat_*/evm_* state changes)
//   POST /fund    → {"address":"0x…"}: test ETH + MOR from the deployer (at most once per address per 10 min)
// Env: LISTEN_HOST (mesh address), LISTEN_PORT (8547), CHAIN (http://127.0.0.1:8545), DEPLOYMENT (deployment.json)
const http = require('http');
const fs = require('fs');
const path = require('path');
const { Wallet, JsonRpcProvider, Contract, parseEther, isAddress, getAddress } = require(path.join(__dirname, '../morpheus/smart-contracts/node_modules/ethers'));

const HOST = process.env.LISTEN_HOST || '::1';
const PORT = +(process.env.LISTEN_PORT || 8547);
const CHAIN = process.env.CHAIN || 'http://127.0.0.1:8545';
const DEP = process.env.DEPLOYMENT || path.join(__dirname, '../local/deployment.json');
const ALLOWED = new Set(['eth_chainId', 'net_version', 'web3_clientVersion', 'eth_syncing', 'eth_blockNumber', 'eth_getBalance',
  'eth_getCode', 'eth_getStorageAt', 'eth_call', 'eth_estimateGas', 'eth_gasPrice', 'eth_maxPriorityFeePerGas', 'eth_feeHistory',
  'eth_getTransactionCount', 'eth_getTransactionReceipt', 'eth_getTransactionByHash', 'eth_sendRawTransaction',
  'eth_getBlockByNumber', 'eth_getBlockByHash', 'eth_getLogs', 'eth_newFilter', 'eth_newBlockFilter', 'eth_getFilterChanges',
  'eth_getFilterLogs', 'eth_uninstallFilter', 'eth_accounts']);
const funded = new Map();
const log = (...a) => console.log(new Date().toISOString(), ...a);

function dep() { return JSON.parse(fs.readFileSync(DEP, 'utf8')); }
async function body(req, max = 1 << 20) {
  let b = '';
  for await (const c of req) { b += c; if (b.length > max) throw new Error('too large'); }
  return b;
}
function send(res, code, obj) { res.writeHead(code, { 'content-type': 'application/json' }); res.end(JSON.stringify(obj)); }

async function rpcOne(m) {
  if (!m || typeof m.method !== 'string') return { jsonrpc: '2.0', id: m && m.id, error: { code: -32600, message: 'invalid request' } };
  if (!ALLOWED.has(m.method)) return { jsonrpc: '2.0', id: m.id, error: { code: -32601, message: `method ${m.method} not allowed on the testbed gateway` } };
  if (m.method === 'eth_accounts') return { jsonrpc: '2.0', id: m.id, result: [] };
  const r = await fetch(CHAIN, { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(m) });
  return r.json();
}

async function fund(address) {
  const d = dep();
  const provider = new JsonRpcProvider(CHAIN);
  const owner = new Wallet(d.owner.key, provider);
  const mor = new Contract(d.mor, ['function transfer(address,uint256) returns (bool)', 'function balanceOf(address) view returns (uint256)'], owner);
  // explicit nonces: ethers' own tracking reuses one when two transactions follow each other quickly
  let nonce = await provider.getTransactionCount(owner.address, 'pending');
  const t1 = await owner.sendTransaction({ to: address, value: parseEther('1'), nonce: nonce++ });
  const t2 = await mor.transfer(address, parseEther('1000'), { nonce: nonce++ });
  await t1.wait(); await t2.wait();
  return { eth: '1', mor: '1000', txs: [t1.hash, t2.hash] };
}

http.createServer(async (req, res) => {
  try {
    const url = new URL(req.url, 'http://x');
    if (req.method === 'GET' && url.pathname === '/config') {
      const d = dep();
      return send(res, 200, {
        network: 'morpheus-logos testbed (local chain, NOT Base)', chainId: d.chainId,
        rpc: `http://[${HOST}]:${PORT}/rpc`, fund: `http://[${HOST}]:${PORT}/fund`,
        diamond: d.diamond, mor: d.mor, provider: { address: d.provider.address.toLowerCase(), endpoint: d.provider.endpoint },
        model: { id: d.modelId, name: 'qwen2.5:3b' }, delivery: { network: 'logos.test', rln: false },
      });
    }
    if (req.method === 'POST' && url.pathname === '/rpc') {
      const m = JSON.parse(await body(req));
      const out = Array.isArray(m) ? await Promise.all(m.map(rpcOne)) : await rpcOne(m);
      return send(res, 200, out);
    }
    if (req.method === 'POST' && url.pathname === '/fund') {
      const { address } = JSON.parse(await body(req, 4096));
      if (!isAddress(address)) return send(res, 400, { error: 'address must be a 0x address' });
      const a = getAddress(address);
      const last = funded.get(a) || 0;
      if (Date.now() - last < 600000) return send(res, 429, { error: 'funded less than 10 minutes ago' });
      funded.set(a, Date.now());
      let r;
      try { r = await fund(a); } catch (e) { funded.delete(a); throw e; }
      log('funded', a, r.txs.join(' '));
      return send(res, 200, { ok: true, address: a, ...r });
    }
    send(res, 404, { error: 'GET /config, POST /rpc, POST /fund' });
  } catch (e) {
    log('error', req.url, e.message);
    send(res, 500, { error: e.message });
  }
}).listen(PORT, HOST, () => log(`gateway on [${HOST}]:${PORT} → ${CHAIN}`));
