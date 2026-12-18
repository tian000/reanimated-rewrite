import assert from 'node:assert/strict';
import { test } from 'node:test';

import {
  CubicBezierEasing,
  LinearEasing,
  StepsEasing,
  css,
  cubicBezier,
  linear,
  steps,
} from '../src/css.ts';
import { getStaticFeatureFlag, setDynamicFeatureFlag, getDynamicFeatureFlag } from '../src/featureFlags.ts';
import { getLoggerConfig, logger, ReanimatedLogLevel, resetLoggerOnceCache } from '../src/logger.ts';
import { configureReanimatedLogger } from '../src/configHelper.ts';
import { clamp, interpolate, Extrapolation } from '../src/interpolation.ts';

test('css easing objects render and normalise', () => {
  const bezier = cubicBezier(0.1, 0.2, 0.3, 0.4);
  assert.ok(bezier instanceof CubicBezierEasing);
  assert.equal(bezier.toString(), 'cubic-bezier(0.1, 0.2, 0.3, 0.4)');
  assert.deepEqual(bezier.normalize(), { name: 'cubicBezier', x1: 0.1, y1: 0.2, x2: 0.3, y2: 0.4 });

  const stepped = steps(4, 'jump-start');
  assert.ok(stepped instanceof StepsEasing);
  assert.equal(stepped.toString(), 'steps(4, jump-start)');
  const normalized = stepped.normalize();
  assert.notEqual(normalized, 'linear');
  if (normalized !== 'linear') {
    assert.equal(normalized.name, 'steps');
    assert.ok(normalized.points.length > 2);
  }
});

test('css linear() assigns explicit x positions', () => {
  const easing = linear(0, 0.5, 1);
  assert.ok(easing instanceof LinearEasing);
  assert.equal(easing.toString(), 'linear(0, 0.5, 1)');
  assert.deepEqual(easing.normalize().points, [
    { x: 0, y: 0 },
    { x: 0.5, y: 0.5 },
    { x: 1, y: 1 },
  ]);
  assert.throws(() => linear(0), /at least two control points/);
});

test('css.create returns the style object and css.keyframes builds a rule', () => {
  const styles = css.create({ box: { opacity: 1 } });
  assert.deepEqual(styles, { box: { opacity: 1 } });
  const rule = css.keyframes({ from: { opacity: 0 }, to: { opacity: 1 } });
  assert.equal(rule.length, 2);
  assert.ok(rule.cssText.startsWith('@keyframes'));
  assert.ok(rule.cssText.includes('opacity: 0'));
  assert.ok(typeof rule.name === 'string' && rule.name.length > 0);
});

test('interpolate maps ranges and honours extrapolation', () => {
  assert.equal(interpolate(0.5, [0, 1], [0, 100]), 50);
  assert.equal(interpolate(2, [0, 1], [0, 100]), 200);
  assert.equal(interpolate(2, [0, 1], [0, 100], Extrapolation.CLAMP), 100);
  assert.equal(interpolate(-1, [0, 1], [0, 100], Extrapolation.IDENTITY), -1);
  assert.equal(
    interpolate(2, [0, 1], [0, 100], { extrapolateLeft: 'clamp', extrapolateRight: 'clamp' }),
    100
  );
  assert.equal(interpolate(0.5, [0, 0.5, 1], [0, 100, 0]), 100);
  assert.equal(interpolate(0.75, [0, 0.5, 1], [0, 100, 0]), 50);
});

test('clamp keeps values inside the bounds', () => {
  assert.equal(clamp(5, 0, 10), 5);
  assert.equal(clamp(-5, 0, 10), 0);
  assert.equal(clamp(15, 0, 10), 10);
});

test('static feature flags default and can be overridden', () => {
  assert.equal(getStaticFeatureFlag('ENABLE_SHARED_ELEMENT_TRANSITIONS'), true);
  assert.equal(getStaticFeatureFlag('USE_ANIMATION_BACKEND'), false);
});

test('dynamic feature flags can be set and read', () => {
  assert.equal(getDynamicFeatureFlag('EXAMPLE_DYNAMIC_FLAG'), false);
  setDynamicFeatureFlag('EXAMPLE_DYNAMIC_FLAG', true);
  assert.equal(getDynamicFeatureFlag('EXAMPLE_DYNAMIC_FLAG'), true);
  setDynamicFeatureFlag('EXAMPLE_DYNAMIC_FLAG', false);
  assert.throws(() => setDynamicFeatureFlag('NOPE' as never, true));
});

test('logger filters by level and strictness, and can forward to a callback', () => {
  const received: string[] = [];
  const originalWarn = console.warn;
  const originalError = console.error;
  console.warn = (message: string) => received.push(`warn:${message}`);
  console.error = (message: string) => received.push(`error:${message}`);
  try {
    configureReanimatedLogger({ level: ReanimatedLogLevel.error, strict: false });
    getLoggerConfig().logFunction = (data) => received.push(`cfg:${data.message}`);
    logger.warn('warned away');
    logger.error('reported');
    logger.warn('strict only', { strict: true });
    configureReanimatedLogger({ level: ReanimatedLogLevel.warn, strict: true }, (data) =>
      received.push(`onLog:${data.message}`)
    );
    logger.warn('strict allowed', { strict: true });
  } finally {
    console.warn = originalWarn;
    console.error = originalError;
    configureReanimatedLogger({ level: ReanimatedLogLevel.warn, strict: false });
  }
  assert.deepEqual(received, ['cfg:reported', 'cfg:strict allowed', 'onLog:strict allowed']);
});

test('logger.warnOnce logs a message once', () => {
  resetLoggerOnceCache();
  const messages: string[] = [];
  getLoggerConfig().logFunction = (data) => messages.push(data.message);
  logger.warnOnce('only once', 1);
  logger.warnOnce('only once', 1);
  assert.deepEqual(messages, ['only once']);
});
