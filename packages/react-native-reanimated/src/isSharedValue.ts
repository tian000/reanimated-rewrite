/**
 * `isSharedValue`.
 */
import type { SharedValue } from './commonTypes';

/** True when `value` is a shared value created by Reanimated. */
export function isSharedValue<T = unknown>(value: unknown): value is SharedValue<T> {
  return (
    value !== null &&
    typeof value === 'object' &&
    (value as { _isReanimatedSharedValue?: unknown })._isReanimatedSharedValue === true
  );
}
