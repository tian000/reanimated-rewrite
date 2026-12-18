'use strict';

const path = require('path');

const REPO_ROOT = path.resolve(__dirname, '../..');
const APP_NODE_MODULES = path.join(REPO_ROOT, 'device/app/node_modules');
const impl = process.env.REANIMATED_IMPL || 'rewrite';

const workletsRoot =
  impl === 'baseline'
    ? path.join(APP_NODE_MODULES, 'react-native-worklets')
    : path.join(REPO_ROOT, 'packages/react-native-worklets');

const reanimatedRoot =
  impl === 'baseline'
    ? path.join(APP_NODE_MODULES, 'react-native-reanimated')
    : path.join(REPO_ROOT, 'packages/react-native-reanimated');

const workletsEntry =
  impl === 'baseline'
    ? workletsRoot
    : path.join(workletsRoot, 'src/index.ts');

const reanimatedEntry =
  impl === 'baseline'
    ? reanimatedRoot
    : path.join(reanimatedRoot, 'src/index.ts');

const activeRoot =
  process.env.UPSTREAM_JEST_LIB === 'worklets' ? workletsRoot : reanimatedRoot;
const activeEntry =
  process.env.UPSTREAM_JEST_LIB === 'worklets' ? workletsEntry : reanimatedEntry;

const shared = {
  rootDir: REPO_ROOT,
  preset: path.join(APP_NODE_MODULES, '@react-native/jest-preset'),
  setupFilesAfterEnv: [path.join(__dirname, 'setup.cjs')],
  moduleDirectories: ['node_modules', APP_NODE_MODULES],
  modulePathIgnorePatterns: [
    '<rootDir>/.cache/',
    '<rootDir>/third_party/reanimated/packages/react-native-worklets/package\\.json$',
    '<rootDir>/third_party/reanimated/packages/react-native-reanimated/package\\.json$',
    '<rootDir>/third_party/reanimated/apps/',
  ],
  transform: {
    '^.+\\.(js|ts|tsx)$': [
      require.resolve('babel-jest', { paths: [APP_NODE_MODULES] }),
      {
        configFile: path.join(REPO_ROOT, 'device/app/babel.config.js'),
        plugins: [require.resolve('babel-plugin-dynamic-import-node', { paths: [APP_NODE_MODULES] })],
      },
    ],
    '^.+\\.(jsx|mjs|cjs)$': [
      require.resolve('babel-jest', { paths: [APP_NODE_MODULES] }),
      {
        configFile: path.join(REPO_ROOT, 'device/app/babel.config.js'),
        plugins: [require.resolve('babel-plugin-dynamic-import-node', { paths: [APP_NODE_MODULES] })],
      },
    ],
  },
  moduleNameMapper: {
    '^react-native-worklets$': workletsEntry,
    '^react-native-worklets/(.*)$': [
      path.join(workletsRoot, 'src/$1'),
      path.join(workletsRoot, '$1'),
    ],
    '^react-native-reanimated$': reanimatedEntry,
    '^react-native-reanimated/(.*)$': [
      path.join(reanimatedRoot, 'src/$1'),
      path.join(reanimatedRoot, '$1'),
    ],
    '^\\.\\./src(/index)?$': activeEntry,
    '^\\.\\./src/(.*)$': path.join(activeRoot, 'src/$1'),
    '^\\.\\./mock$': path.join(activeRoot, 'mock.js'),
    '^\\.\\./bundleMode$': path.join(workletsRoot, 'bundleMode/index.js'),
    '^\\.\\./metro-config$': path.join(reanimatedRoot, 'metro-config/index.js'),
  },
  transformIgnorePatterns: [
    'node_modules/(?!(react-native|@react-native|react-native-worklets|react-native-reanimated|react-native-svg|react-native-gesture-handler|react-native-screens|react-freeze|@shopify/flash-list)/)',
  ],
};

module.exports = {
  projects: [
    {
      ...shared,
      displayName: 'native',
      testEnvironment: 'node',
      testPathIgnorePatterns: ['\\.web\\.test\\.'],
    },
    {
      ...shared,
      displayName: 'web',
      testEnvironment: require.resolve('jest-environment-jsdom', { paths: [APP_NODE_MODULES] }),
      testMatch: ['**/*.web.test.*'],
      moduleNameMapper: {
        ...shared.moduleNameMapper,
        '^react-native$': path.join(__dirname, 'rn-web-shim.cjs'),
      },
    },
  ],
};
