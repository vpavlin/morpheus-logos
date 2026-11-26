// Deploys the Morpheus protocol (diamond + facets, as deploy/1_full_protocol.migration.ts does) on the local chain,
// with a local MOR token and delegate registry, then registers one provider, one model and one bid.
// Run: npx hardhat run --network localhost --config hardhat.local.config.ts local-deploy.ts
// Writes ../../local/deployment.json (addresses + the test accounts' keys: Hardhat's well-known dev keys).
import { Fragment } from 'ethers';
import { writeFileSync } from 'fs';
import { ethers } from 'hardhat';

import {
  IBidStorage__factory, IDelegation__factory, IMarketplace__factory, IModelRegistry__factory,
  IProviderRegistry__factory, ISessionRouter__factory, IStatsStorage__factory,
} from '@/generated-types/ethers';

const sel = (i: { fragments: readonly Fragment[] }) => i.fragments.filter(Fragment.isFunction).map((f) => f.selector);
// Hardhat's default mnemonic accounts (public test keys, never used anywhere real)
const KEYS = [
  '0xac0974bec39a17e36ba4a6b4d238ff944bacb478cbed5efcae784d7bf4f2ff80',
  '0x59c6995e998f97a5a0044966f0945389dc9e86dae88c7a8412f4603b6b78690d',
  '0x5de4111afa1a4b94908f83103eb1f1706367c2e68ca870fc3fb9a804cdab365a',
];

async function main() {
  const [owner, provider, consumer] = await ethers.getSigners();
  const providerEndpoint = process.env.PROVIDER_ENDPOINT || '127.0.0.1:3989';
  const E = (n: string) => ethers.parseEther(n);

  // Multicall3 at its canonical address (the proxy-router reads through it)
  const mc = await (await ethers.getContractFactory('Multicall3')).deploy();
  const mcCode = await ethers.provider.getCode(mc.target);
  await ethers.provider.send('hardhat_setCode', ['0xcA11bde05977b3631167028862bE2a173976CA11', mcCode]);

  const mor = await (await ethers.getContractFactory('MorpheusToken')).deploy();
  const registry = await (await ethers.getContractFactory('DelegateRegistry')).deploy();
  const diamond = await (await ethers.getContractFactory('LumerinDiamond')).deploy();
  await diamond.__LumerinDiamond_init();
  const ldid = await (await ethers.getContractFactory('LinearDistributionIntervalDecrease')).deploy();
  const pr = await (await ethers.getContractFactory('ProviderRegistry')).deploy();
  const mr = await (await ethers.getContractFactory('ModelRegistry')).deploy();
  const mp = await (await ethers.getContractFactory('Marketplace')).deploy();
  const sr = await (await ethers.getContractFactory('SessionRouter', { libraries: { LinearDistributionIntervalDecrease: ldid } })).deploy();
  const dg = await (await ethers.getContractFactory('Delegation')).deploy();

  await diamond['diamondCut((address,uint8,bytes4[])[])']([
    { facetAddress: pr, action: 0, functionSelectors: sel(IProviderRegistry__factory.createInterface()) },
    { facetAddress: mr, action: 0, functionSelectors: sel(IModelRegistry__factory.createInterface()) },
    { facetAddress: mp, action: 0, functionSelectors: sel(IMarketplace__factory.createInterface()) },
    { facetAddress: mp, action: 0, functionSelectors: sel(IBidStorage__factory.createInterface()) },
    { facetAddress: sr, action: 0, functionSelectors: sel(ISessionRouter__factory.createInterface()) },
    { facetAddress: sr, action: 0, functionSelectors: sel(IStatsStorage__factory.createInterface()) },
    { facetAddress: dg, action: 0, functionSelectors: sel(IDelegation__factory.createInterface()) },
  ]);
  const at = diamond.target as string;
  const P = await ethers.getContractAt('ProviderRegistry', at);
  const M = await ethers.getContractAt('ModelRegistry', at);
  const K = await ethers.getContractAt('Marketplace', at);
  const S = await ethers.getContractAt('SessionRouter', at);
  const D = await ethers.getContractAt('Delegation', at);

  const now = Math.floor(Date.now() / 1000);
  const pool = { payoutStart: now - 86400, decreaseInterval: 86400, initialReward: E('3456'), rewardDecrease: E('0.59') };
  await P.__ProviderRegistry_init();
  await M.__ModelRegistry_init();
  await K.__Marketplace_init(mor, E('0.000001'), E('20'));
  await S.__SessionRouter_init(owner.address, 7 * 86400, [pool, pool, pool, pool, pool]);
  await D.__Delegation_init(registry);
  await P.providerSetMinStake(E('0.2'));
  await M.modelSetMinStake(E('0.1'));
  await K.setMarketplaceBidFee(E('0.3'));

  // the funding account (owner) backs stake-for-compute sessions
  await mor.approve(at, ethers.MaxUint256);
  for (const s of [provider, consumer]) await mor.transfer(s.address, E('10000'));

  // provider: register, a model, a bid
  await mor.connect(provider).approve(at, ethers.MaxUint256);
  await P.connect(provider).providerRegister(provider.address, E('0.2'), providerEndpoint);
  const baseModelId = ethers.id('logos-testbed/model/1');
  await M.connect(provider).modelRegister(provider.address, baseModelId, ethers.ZeroHash, 0, E('0.1'), process.env.MODEL_NAME || 'qwen-local', ['llm', 'local']);
  const modelId = await M.getModelId(provider.address, baseModelId);   // the registry derives the real id
  await K.connect(provider).postModelBid(provider.address, modelId, E('0.000002'));
  await mor.connect(consumer).approve(at, ethers.MaxUint256);

  const out = {
    chainId: 31337, rpc: 'http://127.0.0.1:8545', diamond: at, mor: mor.target, delegateRegistry: registry.target,
    provider: { address: provider.address, key: KEYS[1], endpoint: providerEndpoint },
    consumer: { address: consumer.address, key: KEYS[2] },
    owner: { address: owner.address, key: KEYS[0] },
    modelId,
  };
  writeFileSync(process.env.OUT || '../../local/deployment.json', JSON.stringify(out, null, 2));
  console.log(JSON.stringify(out, null, 2));
}

main().catch((e) => { console.error(e); process.exit(1); });
