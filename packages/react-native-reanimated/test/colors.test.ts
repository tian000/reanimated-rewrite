import assert from 'node:assert/strict';
import { test } from 'node:test';

import {
  contrastColor,
  convertToRGBA,
  isColor,
  normalizeColor,
  rgbaArrayToRGBAColor,
  rgbaColor,
} from '../src/colors.ts';

test('normalizeColor parses hex notations', () => {
  assert.equal(normalizeColor('#ff0000'), 0xff0000ff);
  assert.equal(normalizeColor('#f00'), 0xff0000ff);
  assert.equal(normalizeColor('#f00f'), 0xff0000ff);
  assert.equal(normalizeColor('#10506050'), 0x10506050);
  assert.equal(normalizeColor('not-a-color'), null);
});

test('normalizeColor parses functional notations', () => {
  assert.deepEqual(convertToRGBA('rgb(16, 80, 96)'), [16, 80, 96, 1]);
  assert.deepEqual(convertToRGBA('rgba(16, 80, 96, 0.5)').slice(0, 3), [16, 80, 96]);
  assert.ok(Math.abs(convertToRGBA('rgba(16, 80, 96, 0.5)')[3] - 0.5) < 1 / 255);
  assert.deepEqual(convertToRGBA('rgb(16 80 96 / 0.5)').slice(0, 3), [16, 80, 96]);
  assert.deepEqual(convertToRGBA('hsl(0, 100%, 50%)'), [255, 0, 0, 1]);
  assert.deepEqual(convertToRGBA('hwb(0 0% 0%)'), [255, 0, 0, 1]);
  assert.deepEqual(convertToRGBA('transparent'), [0, 0, 0, 0]);
});

test('isColor recognises strings only', () => {
  assert.equal(isColor('red'), true);
  assert.equal(isColor('#123'), true);
  assert.equal(isColor('12px'), false);
  assert.equal(isColor(12 as unknown), false);
});

test('rgbaArrayToRGBAColor formats channels and alpha', () => {
  assert.equal(rgbaArrayToRGBAColor([255, 0, 0, 1]), 'rgba(255, 0, 0, 1)');
  assert.equal(rgbaArrayToRGBAColor([0, 127.5, 127.5, 1]), 'rgba(0, 127.5, 127.5, 1)');
  assert.equal(rgbaArrayToRGBAColor([16, 80, 96, 0.3137254901960784]), 'rgba(16, 80, 96, 0.314)');
  assert.equal(rgbaArrayToRGBAColor([4, 2, 0, 3.921568627450981e-7]), 'rgba(4, 2, 0, 0)');
});

test('rgbaColor packs channel order as 0xRRGGBBAA', () => {
  assert.equal(rgbaColor(16, 80, 96, 1), 0x105060ff);
  assert.equal(rgbaColor(16, 80, 96, 0.5), 0x10506080);
});

// The contrast table from the pinned upstream public test suite.
test('contrastColor picks the readable foreground', () => {
  const cases: Array<[string | number, 'white' | 'black']> = [
    ['black', 'white'],
    ['white', 'black'],
    ['#000000', 'white'],
    ['#757575', 'white'],
    ['#767676', 'black'],
    ['#ffffff', 'black'],
    ['#ff0000', 'black'],
    ['#00ff00', 'black'],
    ['#0000ff', 'white'],
    ['yellow', 'black'],
    ['cyan', 'black'],
    ['magenta', 'black'],
    ['rgb(255, 0, 0)', 'black'],
    ['rgba(255, 0, 0, 1)', 'black'],
    ['rgba(255, 0, 0, 0)', 'black'],
    ['rgba(0, 0, 0, 0.5)', 'white'],
    ['rgba(255 0 0 / 0.5)', 'black'],
    ['#f00', 'black'],
    ['#00f8', 'white'],
    ['#ff000080', 'black'],
    ['hwb(0 0% 0%)', 'black'],
    ['hsl(0, 100%, 50%)', 'black'],
    [0x000000ff, 'white'],
    ['not-a-color', 'white'],
  ];
  for (const [input, expected] of cases) {
    assert.equal(contrastColor(input), expected, `contrastColor(${String(input)})`);
  }
});
