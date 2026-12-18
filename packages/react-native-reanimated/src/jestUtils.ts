/**
 * Jest utilities.
 *
 * They drive the JS frame loop deterministically: `withReanimatedTimer` switches
 * Jest to fake timers, and the `advance*` helpers step the animation engine by a
 * frame or by a wall-clock duration.
 */
import { runFrame } from './internal/frameLoop';
import { runFrameCallbacks } from './frameCallback';
import { runDirtyMappers } from './mappers';
import { monotonicNow } from './internal/runtime';
import type { WorkletFunction } from 'react-native-worklets';
import { resolvedStyleOf } from './createAnimatedComponent';

const FRAME_TIME = 16;
const MAX_STEPS = 10_000;

interface JestLike {
  useFakeTimers(): void;
  useRealTimers(): void;
  advanceTimersByTime(milliseconds: number): void;
  runOnlyPendingTimers(): void;
}

function jestRuntime(): JestLike | null {
  return (globalThis as { jest?: JestLike }).jest ?? null;
}

/** Switches this test to fake timers so animations can be advanced manually. */
export function withReanimatedTimer(): void {
  jestRuntime()?.useFakeTimers();
}

/** Advances every animation by `milliseconds` (defaults to a single frame). */
export function advanceAnimationByTime(milliseconds: number = FRAME_TIME): void {
  const steps = Math.max(1, Math.min(MAX_STEPS, Math.round(milliseconds / FRAME_TIME)));
  const jest = jestRuntime();
  const start = monotonicNow();
  for (let step = 0; step < steps; step += 1) {
    const timestamp = start + step * FRAME_TIME;
    runFrame(timestamp);
    runFrameCallbacks(timestamp);
    runDirtyMappers();
    jest?.advanceTimersByTime(FRAME_TIME);
  }
}

/** Advances every animation by exactly one frame. */
export function advanceAnimationByFrame(frames: number = 1): void {
  advanceAnimationByTime(FRAME_TIME * Math.max(1, frames));
}

/** Installs the matchers and fake timers Reanimated tests expect. */
export function setUpTests(): void {
  withReanimatedTimer();
}

/**
 * Returns the resolved animated style of a rendered component, i.e. the styles
 * the host view is currently using.
 */
export function getAnimatedStyle(component: { props?: Record<string, unknown> }): unknown {
  if (component === null || component === undefined) {
    return undefined;
  }
  return resolvedStyleOf(component);
}

/** Marks `callback` as a worklet (mirrors the Babel plugin at runtime). */
export const worklet = <Args extends unknown[] = [], ReturnValue = void>(
  callback?: (...args: Args) => ReturnValue
): WorkletFunction<Args, ReturnValue> => {
  const fn = (callback ?? ((): void => undefined)) as ((...args: Args) => ReturnValue) & {
    __workletHash?: number;
  };
  if (fn.__workletHash === undefined) {
    fn.__workletHash = 1;
  }
  return fn as unknown as WorkletFunction<Args, ReturnValue>;
};

/** Clones a worklet, keeping it callable. */
export const cloneWorklet = <Args extends unknown[] = [], ReturnValue = void>(
  original: WorkletFunction<Args, ReturnValue>
): WorkletFunction<Args, ReturnValue> => {
  const clone = ((...args: Args): ReturnValue =>
    (original as unknown as (...args: Args) => ReturnValue)(...args)) as unknown as WorkletFunction<
    Args,
    ReturnValue
  > & { __workletHash?: number };
  clone.__workletHash = 2;
  return clone as unknown as WorkletFunction<Args, ReturnValue>;
};
