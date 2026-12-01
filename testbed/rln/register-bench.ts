// Provider #2 (signer #3) + bench consumer (signer #4) on the local chain, via Hardhat (its signers handle nonces).
// Run: npx hardhat run --network localhost --config hardhat.local.config.ts register-bench.ts
import { writeFileSync, readFileSync } from 'fs';
import { ethers } from 'hardhat';
async function main() {
  const dep = JSON.parse(readFileSync(process.env.DEP!, 'utf8'));
  const s = await ethers.getSigners();
  const [owner, , , P, C] = s;
  const E = ethers.parseEther;
  const mor = await ethers.getContractAt('MorpheusToken', dep.mor);
  if ((await mor.balanceOf(P.address)) < E('1000')) for (const w of [P, C]) await (await mor.connect(owner).transfer(w.address, E('100000'))).wait();
  const at = dep.diamond;
  const Pr = await ethers.getContractAt('ProviderRegistry', at);
  const M = await ethers.getContractAt('ModelRegistry', at);
  const K = await ethers.getContractAt('Marketplace', at);
  await (await mor.connect(P).approve(at, ethers.MaxUint256)).wait();
  await (await mor.connect(C).approve(at, ethers.MaxUint256)).wait();
  await (await Pr.connect(P).providerRegister(P.address, E('0.2'), '127.0.0.1:3990')).wait();
  const base = ethers.id('rln-bench/model/1');
  await (await M.connect(P).modelRegister(P.address, base, ethers.ZeroHash, 0, E('0.1'), 'fake-40tps', ['bench'])).wait();
  const modelId = await M.getModelId(P.address, base);
  await (await K.connect(P).postModelBid(P.address, modelId, E('0.000002'))).wait();
  const keys: Record<string, string> = { [P.address]: '0x7c852118294e51e653712a81e05800f419141751be58f605c371e15141b007a6', [C.address]: '0x47e179ec197488593b187f80a00eb0da91f1b9d0b13f8733639f19c30a34926a' };
  const out = { provider: { address: P.address, key: keys[P.address], endpoint: '127.0.0.1:3990' }, consumer: { address: C.address, key: keys[C.address] }, modelId };
  writeFileSync(process.env.OUT!, JSON.stringify(out, null, 2));
  console.log(JSON.stringify(out));
}
main().catch((e) => { console.error(e); process.exit(1); });
