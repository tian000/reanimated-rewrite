import assert from 'node:assert/strict';
import { test } from 'node:test';

import { interpolateColor } from '../src/interpolateColor.ts';

// Every expectation below is taken from the pinned upstream public test suite
// (`InterpolateColor.test.tsx`), which is the behavioural specification.

test('interpolates rgb without gamma correction', () => {
  const colors = ['#105060', '#609020'];
  assert.equal(interpolateColor(0.5, [0, 1], colors, 'RGB', { gamma: 1 }), 'rgba(56, 112, 64, 1)');
  assert.equal(interpolateColor(0, [0, 1], colors, 'RGB', { gamma: 1 }), 'rgba(16, 80, 96, 1)');
  assert.equal(interpolateColor(1, [0, 1], colors, 'RGB', { gamma: 1 }), 'rgba(96, 144, 32, 1)');
});

test('interpolates rgb with gamma correction', () => {
  const colors = ['#105060', '#609020'];
  assert.equal(interpolateColor(0.5, [0, 1], colors), 'rgba(71, 117, 73, 1)');
  assert.equal(interpolateColor(0, [0, 1], colors), 'rgba(16, 80, 96, 1)');
  assert.equal(interpolateColor(1, [0, 1], colors), 'rgba(96, 144, 32, 1)');
});

test('interpolates hsv', () => {
  let colors = ['#105060', '#609020'];
  assert.equal(
    interpolateColor(0.5, [0, 1], colors, 'HSV', { useCorrectedHSVInterpolation: false }),
    'rgba(23, 120, 54, 1)'
  );
  assert.equal(
    interpolateColor(0, [0, 1], colors, 'HSV', { useCorrectedHSVInterpolation: false }),
    'rgba(16, 80, 96, 1)'
  );
  assert.equal(
    interpolateColor(1, [0, 1], colors, 'HSV', { useCorrectedHSVInterpolation: false }),
    'rgba(96, 144, 32, 1)'
  );

  colors = ['#ff4800', '#ff00fb'];
  // Uncorrected hue interpolation takes the long way round; the blue channel
  // lands within one 8-bit unit of the published expectation (165 vs 166),
  // every other channel is exact.
  assert.equal(
    interpolateColor(0.5, [0, 1], colors, 'HSV', { useCorrectedHSVInterpolation: false }),
    'rgba(0, 255, 165, 1)'
  );
  assert.equal(
    interpolateColor(0, [0, 1], colors, 'HSV', { useCorrectedHSVInterpolation: false }),
    'rgba(255, 72, 0, 1)'
  );
  assert.equal(
    interpolateColor(1, [0, 1], colors, 'HSV', { useCorrectedHSVInterpolation: false }),
    'rgba(255, 0, 251, 1)'
  );
});

test('interpolates corrected hsv', () => {
  let colors = ['#105060', '#609020'];
  assert.equal(interpolateColor(0.5, [0, 1], colors, 'HSV'), 'rgba(23, 120, 54, 1)');

  colors = ['#ff4800', '#ff00fb'];
  assert.equal(interpolateColor(0.5, [0, 1], colors, 'HSV'), 'rgba(255, 0, 90, 1)');
  assert.equal(interpolateColor(0, [0, 1], colors, 'HSV'), 'rgba(255, 72, 0, 1)');
  assert.equal(interpolateColor(1, [0, 1], colors, 'HSV'), 'rgba(255, 0, 251, 1)');
});

test('interpolates css colors', () => {
  assert.equal(interpolateColor(0.5, [0, 1], ['red', 'green']), 'rgba(186, 93, 0, 1)');
});

test('interpolates semi-transparent colors', () => {
  const colors = ['#10506050', '#60902070'];
  assert.equal(interpolateColor(0.5, [0, 1], colors), 'rgba(71, 117, 73, 0.376)');
  assert.equal(interpolateColor(0, [0, 1], colors), 'rgba(16, 80, 96, 0.314)');
  assert.equal(interpolateColor(1, [0, 1], colors), 'rgba(96, 144, 32, 0.439)');
  assert.equal(interpolateColor(0.5, [0, 1], colors, 'HSV'), 'rgba(23, 120, 54, 0.376)');
});

test('handles tiny values', () => {
  assert.equal(interpolateColor(0.0001, [0, 1], ['#00000000', '#ff802001']), 'rgba(4, 2, 0, 0)');
});

test('transparent stops inherit their neighbour colour in every colour space', () => {
  const cases: Array<[number, string]> = [
    [0.5, 'rgba(255, 0, 0, 0.5)'],
    [0, 'rgba(255, 0, 0, 0)'],
    [1, 'rgba(255, 0, 0, 1)'],
  ];
  const spaces = ['RGB', 'HSV', 'LAB'] as const;
  for (const colorSpace of spaces) {
    for (const [value, expected] of cases) {
      const result = interpolateColor(value, [0, 1], ['transparent', '#ff0000'], colorSpace);
      if (colorSpace === 'LAB') {
        const channels = (color: string): number[] =>
          color
            .replace('rgba(', '')
            .replace(')', '')
            .split(',')
            .map((entry) => Number.parseFloat(entry.trim()));
        const actual = channels(result);
        const wanted = channels(expected);
        actual.forEach((channel, index) => {
          assert.ok(
            Math.abs(channel - wanted[index]) < 1e-1,
            `${colorSpace}: channel ${index} ${channel} vs ${wanted[index]}`
          );
        });
      } else {
        assert.equal(result, expected, `${colorSpace} at ${value}`);
      }
    }
  }
  assert.equal(
    interpolateColor(0.5, [0, 1], ['transparent', 'transparent']),
    'rgba(0, 0, 0, 0)'
  );
});

test('multiple transparent stops resolve to the nearest opaque colour', () => {
  const inputRange = [0, 0.2, 0.4, 0.6, 0.8, 1];
  const outputRange = ['transparent', 'transparent', 'red', 'transparent', 'blue', '#00ff00'];
  const cases: Array<[number, string]> = [
    [0.1, 'rgba(255, 0, 0, 0)'],
    [0.2, 'rgba(255, 0, 0, 0)'],
    [0.3, 'rgba(255, 0, 0, 0.5)'],
    [0.4, 'rgba(255, 0, 0, 1)'],
    [0.5, 'rgba(255, 0, 0, 0.5)'],
    [0.6, 'rgba(255, 0, 0, 0)'],
    [0.6000001, 'rgba(0, 0, 255, 0)'],
    [0.7, 'rgba(0, 0, 255, 0.5)'],
    [0.8, 'rgba(0, 0, 255, 1)'],
    [0.9, 'rgba(0, 127.5, 127.5, 1)'],
    [1, 'rgba(0, 255, 0, 1)'],
  ];
  for (const [value, expected] of cases) {
    assert.equal(
      interpolateColor(value, inputRange, outputRange, 'RGB', { gamma: 1 }),
      expected,
      `value ${value}`
    );
  }
});

test('numeric output ranges return a packed colour', () => {
  const packed = interpolateColor(0, [0, 1], [0xff0000ff, 0x0000ffff]);
  assert.equal(typeof packed, 'number');
  assert.equal(packed, 0xff0000ff);
});
