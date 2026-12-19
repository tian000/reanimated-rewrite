'use strict';

const fs = require('fs');
const path = require('path');

const WORKLETS_PKG_DIR = path.resolve(__dirname, '..');
const WORKLETS_DIR = path.join(WORKLETS_PKG_DIR, '.worklets');
const POLYFILL_PATH = path.resolve(__dirname, 'polyfills', 'prepareBundleMode.js');
const WORKLET_MODULE_RE = /[\\/]\.worklets[\\/](\d+)\.js$/;
const WORKLET_IMPORT_PREFIX = 'react-native-worklets/.worklets/';

function bundleModeCreateModuleIdFactory() {
  const pathToId = new Map();
  let nextId = 0;

  return (modulePath) => {
    const existing = pathToId.get(modulePath);
    if (existing !== undefined) {
      return existing;
    }
    const match = WORKLET_MODULE_RE.exec(modulePath);
    if (match) {
      const hashId = Number(match[1]);
      pathToId.set(modulePath, hashId);
      return hashId;
    }
    const id = nextId++;
    pathToId.set(modulePath, id);
    return id;
  };
}

function makeResolveRequest(prevResolveRequest) {
  return function bundleModeResolveRequest(context, moduleName, platform) {
    if (moduleName.startsWith(WORKLET_IMPORT_PREFIX)) {
      const rel = moduleName.slice(WORKLET_IMPORT_PREFIX.length);
      return {
        type: 'sourceFile',
        filePath: path.join(WORKLETS_DIR, rel),
      };
    }
    if (typeof prevResolveRequest === 'function') {
      return prevResolveRequest(context, moduleName, platform);
    }
    return context.resolveRequest(context, moduleName, platform);
  };
}

const bundleModeMetroConfig = {
  serializer: {
    polyfillModuleNames: [POLYFILL_PATH],
    createModuleIdFactory: bundleModeCreateModuleIdFactory,
  },
  resolver: {
    resolveRequest: makeResolveRequest(null),
  },
};

function getBundleModeMetroConfig(config = {}) {
  fs.mkdirSync(WORKLETS_DIR, { recursive: true });
  const next = { ...config };
  const prevSerializer = next.serializer || {};
  const prevPolyfills = Array.isArray(prevSerializer.polyfillModuleNames)
    ? prevSerializer.polyfillModuleNames
    : [];
  const polyfills = prevPolyfills.includes(POLYFILL_PATH)
    ? prevPolyfills
    : [...prevPolyfills, POLYFILL_PATH];

  next.serializer = {
    ...prevSerializer,
    polyfillModuleNames: polyfills,
    createModuleIdFactory: bundleModeCreateModuleIdFactory,
  };

  const prevResolver = next.resolver || {};
  next.resolver = {
    ...prevResolver,
    resolveRequest: makeResolveRequest(prevResolver.resolveRequest),
  };

  const prevWatchFolders = Array.isArray(next.watchFolders) ? next.watchFolders : [];
  next.watchFolders = prevWatchFolders.includes(WORKLETS_DIR)
    ? prevWatchFolders
    : [...prevWatchFolders, WORKLETS_DIR];

  // Worklet modules under `.worklets/<hash>.js` are emitted on the fly during
  // Babel transform; lazy SHA-1 computation lets Metro hash them on demand.
  next.watcher = {
    ...(next.watcher || {}),
    unstable_lazySha1: true,
  };

  return next;
}

module.exports = {
  bundleModeMetroConfig,
  getBundleModeMetroConfig,
};
