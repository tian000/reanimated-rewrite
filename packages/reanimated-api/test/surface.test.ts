import assert from 'node:assert/strict';
import path from 'node:path';
import { test } from 'node:test';
import { checkSurface } from '../scripts/check-surface.ts';

const here = import.meta.dirname;

test('the upstream react-native-reanimated declarations satisfy their own surface', () => {
  assert.deepEqual(checkSurface(path.join(here, '../types/index.d.ts')), []);
});
