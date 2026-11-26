// Morpheus contracts on a local Hardhat chain for the Logos Delivery testbed.
// The upstream config pins the in-process chain to 1970 (for their tests); sessions and the proxy-router need
// the real clock, so this config drops initialDate. Chain id 31337; a block every second (the C-node waits for one confirmation).
import baseConfig from './hardhat.config';

const config = { ...baseConfig };
config.networks = {
  ...baseConfig.networks,
  hardhat: { chainId: 31337, gas: 'auto', hardfork: 'cancun', mining: { auto: true, interval: 1000 } },
  localhost: { url: 'http://127.0.0.1:8545', chainId: 31337, gas: 'auto', timeout: 600000 },
};
export default config;
