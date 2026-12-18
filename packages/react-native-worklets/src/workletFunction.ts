/**
 * Worklet detection.
 *
 * The Worklets Babel plugin compiles every `'worklet'` function into a factory
 * call whose result carries `__workletHash`, so a hash is the only reliable
 * marker of a worklet at run time.
 */
import type { WorkletFunction } from '@bench/worklets-api';

import { isWorkletRuntime } from './runtimeKind';

/**
 * Whether a function was compiled by the Worklets Babel plugin.
 *
 * Internal users call this directly: the public helper below deliberately
 * answers `false` on Worklet Runtimes, where every function of the bundle was
 * compiled and the answer carries no information.
 */
export function hasWorkletHash(
  value: unknown
): value is WorkletFunction<unknown[], unknown> {
  return (
    typeof value === 'function' &&
    typeof (value as WorkletFunction<unknown[], unknown>).__workletHash ===
      'number'
  );
}

/**
 * Whether a value is a worklet.
 *
 * Always `false` on Worklet Runtimes: there, the whole bundle is workletized
 * and every function of it would answer `true`.
 */
export function isWorkletFunction<
  Args extends unknown[] = unknown[],
  ReturnValue = unknown,
>(value: unknown): value is WorkletFunction<Args, ReturnValue> {
  if (isWorkletRuntime()) {
    return false;
  }
  return hasWorkletHash(value);
}
