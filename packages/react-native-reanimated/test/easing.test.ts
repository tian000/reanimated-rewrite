import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Easing, cubicBezierEasing } from '../src/easing.ts';

test('linear and polynomial easings match their definitions', () => {
  assert.equal(Easing.linear(0), 0);
  assert.equal(Easing.linear(0.25), 0.25);
  assert.equal(Easing.linear(1), 1);
  assert.equal(Easing.quad(0.5), 0.25);
  assert.equal(Easing.cubic(0.5), 0.125);
  assert.equal(Easing.poly(4)(0.5), 0.0625);
});

test('standard easing endpoints are exact', () => {
  for (const easing of [
    Easing.ease,
    Easing.sin,
    Easing.circle,
    Easing.bounce,
    Easing.elastic(1),
    Easing.back(1.70158),
  ]) {
    assert.ok(Math.abs(easing(0)) < 1e-9, 'starts at 0');
    assert.ok(Math.abs(easing(1) - 1) < 1e-9, 'ends at 1');
  }
});

test('exponential easing starts just above zero and ends at one', () => {
  assert.ok(Easing.exp(0) > 0 && Easing.exp(0) < 1e-2);
  assert.ok(Math.abs(Easing.exp(1) - 1) < 1e-9);
});

test('cubic bezier is monotonic and bracketed by its endpoints', () => {
  const easing = cubicBezierEasing(0.42, 0, 0.58, 1);
  let previous = -Infinity;
  for (let step = 0; step <= 100; step += 1) {
    const value = easing(step / 100);
    assert.ok(value >= previous - 1e-9, `not monotonic at ${step}`);
    previous = value;
  }
  assert.equal(easing(0), 0);
  assert.equal(easing(1), 1);
});

test('Easing.bezier returns a factory with its control points', () => {
  const factory = Easing.bezier(0.42, 0, 0.58, 1);
  assert.deepEqual(factory.bezier, [0.42, 0, 0.58, 1]);
  const easing = factory.factory();
  assert.equal(easing(0), 0);
  assert.equal(easing(1), 1);
  assert.ok(Math.abs(easing(0.5) - 0.5) < 1e-2);
});

test('in/out/inOut compose existing easings', () => {
  const quad = Easing.quad;
  assert.equal(Easing.in(quad)(0.5), quad(0.5));
  assert.equal(Easing.out(quad)(0.25), 1 - quad(0.75));
  assert.equal(Easing.inOut(quad)(0.25), quad(0.5) / 2);
  assert.equal(Easing.inOut(quad)(0.75), 1 - quad(0.5) / 2);
});

test('steps quantises progress', () => {
  const next = Easing.steps(4, true);
  assert.equal(next(0), 0);
  assert.equal(next(0.1), 0.25);
  assert.equal(next(0.25), 0.25);
  assert.equal(next(1), 1);
  const previous = Easing.steps(4, false);
  assert.equal(previous(0.1), 0);
  assert.equal(previous(0.26), 0.25);
  assert.equal(previous(1), 1);
});

test('elastic overshoots then settles on the endpoint', () => {
  const easing = Easing.elastic(2);
  const samples = Array.from({ length: 50 }, (_, index) => easing(index / 49));
  assert.ok(samples.some((value) => value > 1), 'elastic should overshoot');
  assert.equal(easing(1), 1);
});
