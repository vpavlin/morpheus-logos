// sign-cert.cjs: sign a bridge certificate message with a provider key, as a wallet's personal_sign would
// (EIP-191). Testbed only: real operators sign with their own wallet or `cast wallet sign`.
//   node sign-cert.cjs <certMessage JSON from the module>   (reads the key from PROVIDER_KEY)
const path = require('path');
const { Wallet } = require(path.join(__dirname, '../morpheus/smart-contracts/node_modules/ethers'));
const m = JSON.parse(process.argv[2]);
const w = new Wallet(process.env.PROVIDER_KEY);
if (w.address.toLowerCase() !== m.provider) { console.error(`key is ${w.address}, certificate is for ${m.provider}`); process.exit(1); }
w.signMessage(m.message).then((sig) => console.log(JSON.stringify({ provider: m.provider, bridgeKey: m.bridgeKey, expires: m.expires, sig })));
