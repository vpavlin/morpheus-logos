// Bench consumers: Hardhat signers #5..#12, each funded with MOR and approving the diamond. Appends their keys
// (Hardhat's public dev mnemonic) to rln.json as "consumers". Run like register-bench.ts.
import { readFileSync, writeFileSync } from 'fs';
import { ethers } from 'hardhat';
async function main() {
  const dep = JSON.parse(readFileSync(process.env.DEP!, 'utf8'));
  const out = JSON.parse(readFileSync(process.env.OUT!, 'utf8'));
  const s = await ethers.getSigners();
  const mor = await ethers.getContractAt('MorpheusToken', dep.mor);
  const mn = 'test test test test test test test test test test test junk';
  const consumers = [];
  for (let i = 5; i <= 12; i++) {
    const w = ethers.HDNodeWallet.fromPhrase(mn, undefined, `m/44'/60'/0'/0/${i}`);
    if ((await mor.balanceOf(w.address)) < ethers.parseEther('1000')) await (await mor.connect(s[0]).transfer(w.address, ethers.parseEther('10000'))).wait();
    await (await mor.connect(s[i]).approve(dep.diamond, ethers.MaxUint256)).wait();
    consumers.push({ address: w.address, key: w.privateKey });
  }
  out.consumers = consumers;
  writeFileSync(process.env.OUT!, JSON.stringify(out, null, 2));
  console.log(consumers.map((c) => c.address).join(' '));
}
main().catch((e) => { console.error(e); process.exit(1); });
