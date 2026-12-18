const path = require('path');
const { getDefaultConfig, mergeConfig } = require('@react-native/metro-config');

/**
 * Loads the upstream ReJest runner and suites straight from the pinned
 * submodule (no copies). Packages imported by those files resolve from this
 * app's node_modules, so the submodule never needs its own install.
 *
 * Switch implementations with device/scripts/use-impl.mjs (baseline | rewrite).
 * Enable Bundle Mode with WORKLETS_BUNDLE_MODE=1.
 */
const REPO_ROOT = path.resolve(__dirname, '../..');
const COMMON_APP = path.join(REPO_ROOT, 'third_party/reanimated/apps/common-app');
const FABRIC_EXAMPLE_TEST_HELPERS = path.join(REPO_ROOT, 'third_party/reanimated/apps/fabric-example/runtime-tests');
const REPO_SRC = path.join(REPO_ROOT, 'src');
const PACKAGES = path.join(REPO_ROOT, 'packages');
const APP_NODE_MODULES = path.join(__dirname, 'node_modules');

const config = {
  watchFolders: [COMMON_APP, FABRIC_EXAMPLE_TEST_HELPERS, REPO_SRC, PACKAGES],
  resolver: {
    nodeModulesPaths: [APP_NODE_MODULES],
    extraNodeModules: { 'common-app': COMMON_APP },
    resolveRequest(context, moduleName, platform) {
      if (moduleName === 'common-app' || moduleName.startsWith('common-app/')) {
        const target = path.join(COMMON_APP, moduleName.slice('common-app'.length));
        return context.resolveRequest(context, target, platform);
      }
      return context.resolveRequest(context, moduleName, platform);
    },
  },
  transformer: {
    getTransformOptions: async () => ({
      transform: { experimentalImportSupport: false, inlineRequires: true },
    }),
  },
};

let finalConfig = mergeConfig(getDefaultConfig(__dirname), config);
if (process.env.WORKLETS_BUNDLE_MODE === '1') {
  const { getBundleModeMetroConfig } = require('react-native-worklets/bundleMode');
  finalConfig = getBundleModeMetroConfig(finalConfig);
}

module.exports = finalConfig;
