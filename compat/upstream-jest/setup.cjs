'use strict';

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

if (process.env.UPSTREAM_JEST_LIB === 'reanimated') {
  const reanimated = require('react-native-reanimated');
  if (typeof reanimated.setUpTests === 'function') {
    reanimated.setUpTests();
  }
}
