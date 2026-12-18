'use strict';

const path = require('path');

const REPO_ROOT = path.resolve(__dirname, '../..');
const APP_NODE_MODULES = path.join(REPO_ROOT, 'device/app/node_modules');
const impl = process.env.REANIMATED_IMPL || 'rewrite';

const workletsEntry =
  impl === 'baseline'
    ? path.join(APP_NODE_MODULES, 'react-native-worklets')
    : path.join(REPO_ROOT, 'packages/react-native-worklets/src/index.ts');

const reanimatedEntry =
  impl === 'baseline'
    ? path.join(APP_NODE_MODULES, 'react-native-reanimated')
    : path.join(REPO_ROOT, 'packages/react-native-reanimated/src/index.ts');

module.exports = {
  rootDir: REPO_ROOT,
  preset: path.join(APP_NODE_MODULES, 'react-native/jest-preset.js'),
  testEnvironment: 'node',
  moduleDirectories: ['node_modules', APP_NODE_MODULES],
  moduleNameMapper: {
    '^react-native-worklets$': workletsEntry,
    '^react-native-reanimated$': reanimatedEntry,
    '^\\.\\./src(/index)?$':
      process.env.UPSTREAM_JEST_LIB === 'worklets' ? workletsEntry : reanimatedEntry,
  },
  transformIgnorePatterns: [
    'node_modules/(?!(react-native|@react-native|react-native-svg|react-native-gesture-handler|react-native-screens|react-freeze|@shopify/flash-list)/)',
  ],
};
