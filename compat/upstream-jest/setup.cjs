'use strict';

const path = require('path');

if (typeof globalThis.MessageChannel === 'undefined') {
  try {
    const { MessageChannel } = require('node:worker_threads');
    globalThis.MessageChannel = MessageChannel;
  } catch {}
}
if (typeof globalThis.TextEncoder === 'undefined') {
  try {
    const { TextEncoder, TextDecoder } = require('node:util');
    globalThis.TextEncoder = TextEncoder;
    globalThis.TextDecoder = TextDecoder;
  } catch {}
}

if (process.env.UPSTREAM_JEST_LIB === 'reanimated' && typeof expect !== 'undefined' && typeof expect.extend === 'function') {
  const impl = process.env.REANIMATED_IMPL || 'rewrite';
  const loadJestUtils = () =>
    require(
      impl === 'baseline'
        ? 'react-native-reanimated'
        : path.resolve(__dirname, '../../packages/react-native-reanimated/src/jestUtils.ts')
    );

  const flattenStyle = (style) => {
    const out = {};
    const visit = (entry) => {
      if (entry === null || entry === undefined || entry === false) return;
      if (Array.isArray(entry)) {
        for (const item of entry) visit(item);
        return;
      }
      if (typeof entry === 'object') Object.assign(out, entry);
    };
    visit(style);
    return out;
  };

  const deepEqual = (a, b) => {
    if (Object.is(a, b)) return true;
    if (typeof a !== typeof b || a === null || b === null || typeof a !== 'object') return false;
    if (Array.isArray(a) || Array.isArray(b)) {
      if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) return false;
      return a.every((v, i) => deepEqual(v, b[i]));
    }
    const ka = Object.keys(a);
    const kb = Object.keys(b);
    if (ka.length !== kb.length) return false;
    return ka.every((k) => deepEqual(a[k], b[k]));
  };

  expect.extend({
    toHaveAnimatedStyle(received, expectedStyle, config) {
      const { getAnimatedStyle } = loadJestUtils();
      const actual = getAnimatedStyle(received) || {};
      const expected = flattenStyle(expectedStyle);
      const exact = Boolean(config && (config.exact === true || config.shouldMatchAllProps === true));
      const expectedKeys = Object.keys(expected);
      const actualKeys = Object.keys(actual);
      let pass = expectedKeys.every((k) => deepEqual(actual[k], expected[k]));
      if (pass && exact) {
        pass = actualKeys.length === expectedKeys.length;
      }
      return {
        pass,
        message: () =>
          `Expected animated style ${JSON.stringify(actual)} ${pass ? 'not ' : ''}to match ${JSON.stringify(expected)} (exact=${String(exact)})`,
      };
    },
    toHaveAnimatedProps(received, expectedProps) {
      const rawProps = (received && received.props) || {};
      const jestAnimProps = rawProps.jestAnimatedProps && rawProps.jestAnimatedProps.value;
      const props = {
        ...rawProps,
        ...(jestAnimProps && typeof jestAnimProps === 'object' ? jestAnimProps : {}),
      };
      const expected = flattenStyle(expectedProps);
      const pass = Object.keys(expected).every((k) => deepEqual(props[k], expected[k]));
      return {
        pass,
        message: () =>
          `Expected animated props ${JSON.stringify(props)} ${pass ? 'not ' : ''}to match ${JSON.stringify(expected)}`,
      };
    },
  });
}
