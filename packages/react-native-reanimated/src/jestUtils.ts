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

interface ExpectLike {
  extend(matchers: Record<string, (...args: unknown[]) => { pass: boolean; message: () => string }>): void;
}

function jestRuntime(): JestLike | null {
  return (globalThis as { jest?: JestLike }).jest ?? null;
}

function expectRuntime(): ExpectLike | null {
  const candidate = (globalThis as { expect?: ExpectLike }).expect;
  return candidate && typeof candidate.extend === 'function' ? candidate : null;
}

function flattenExpectedStyle(style: unknown): Record<string, unknown> {
  const out: Record<string, unknown> = {};
  const visit = (entry: unknown): void => {
    if (entry === null || entry === undefined || entry === false) {
      return;
    }
    if (Array.isArray(entry)) {
      for (const item of entry) {
        visit(item);
      }
      return;
    }
    if (typeof entry === 'object') {
      Object.assign(out, entry as Record<string, unknown>);
    }
  };
  visit(style);
  return out;
}

function deepEqual(a: unknown, b: unknown): boolean {
  if (Object.is(a, b)) {
    return true;
  }
  if (typeof a !== typeof b || a === null || b === null || typeof a !== 'object') {
    return false;
  }
  if (Array.isArray(a) || Array.isArray(b)) {
    if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) {
      return false;
    }
    return a.every((v, idx) => deepEqual(v, b[idx]));
  }
  const keysA = Object.keys(a as Record<string, unknown>);
  const keysB = Object.keys(b as Record<string, unknown>);
  if (keysA.length !== keysB.length) {
    return false;
  }
  return keysA.every((key) =>
    deepEqual((a as Record<string, unknown>)[key], (b as Record<string, unknown>)[key])
  );
}

/** Switches this test to fake timers so animations can be advanced manually. */
export function withReanimatedTimer(animationTest?: () => void): void {
  const jest = jestRuntime();
  jest?.useFakeTimers();
  if (typeof animationTest === 'function') {
    try {
      animationTest();
    } finally {
      jest?.useRealTimers();
    }
  }
}

/** Advances every animation by `milliseconds` (defaults to a single frame). */
export function advanceAnimationByTime(milliseconds: number = FRAME_TIME): void {
  const steps = Math.max(1, Math.min(MAX_STEPS, Math.round(milliseconds / FRAME_TIME)));
  const jest = jestRuntime();
  const start = monotonicNow();
  for (let step = 0; step < steps; step += 1) {
    const timestamp = start + (step + 1) * FRAME_TIME;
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

/**
 * Returns the resolved animated style of a rendered component, i.e. the styles
 * the host view is currently using.
 */
export function getAnimatedStyle(component: { props?: Record<string, unknown> }): Record<string, unknown> {
  if (component === null || component === undefined) {
    return {};
  }
  return resolvedStyleOf(component) as Record<string, unknown>;
}

/** Installs the matchers and fake timers Reanimated tests expect. */
export function setUpTests(): void {
  const exp = expectRuntime();
  if (exp !== null) {
    exp.extend({
      toHaveAnimatedStyle(
        received: unknown,
        expectedStyle: unknown,
        config?: unknown
      ): { pass: boolean; message: () => string } {
        const actual = getAnimatedStyle(received as { props?: Record<string, unknown> });
        const expected = flattenExpectedStyle(expectedStyle);
        const exact =
          typeof config === 'object' &&
          config !== null &&
          ((config as { exact?: boolean }).exact === true ||
            (config as { shouldMatchAllProps?: boolean }).shouldMatchAllProps === true);

        const expectedKeys = Object.keys(expected);
        const actualKeys = Object.keys(actual);
        let pass = expectedKeys.every((key) => deepEqual(actual[key], expected[key]));
        if (pass && exact) {
          pass = actualKeys.length === expectedKeys.length;
        }
        return {
          pass,
          message: () =>
            `Expected animated style ${JSON.stringify(actual)} ${pass ? 'not ' : ''}to match ${JSON.stringify(expected)} (exact=${String(exact)})`,
        };
      },
      toHaveAnimatedProps(
        received: unknown,
        expectedProps: unknown
      ): { pass: boolean; message: () => string } {
        const rawProps = ((received as { props?: Record<string, unknown> })?.props ?? {}) as Record<
          string,
          unknown
        >;
        const jestAnimProps = (rawProps.jestAnimatedProps as { value?: Record<string, unknown> } | undefined)?.value;
        const props = {
          ...rawProps,
          ...(jestAnimProps && typeof jestAnimProps === 'object' ? jestAnimProps : {}),
        };
        const expected = flattenExpectedStyle(expectedProps);
        const pass = Object.keys(expected).every((key) => deepEqual(props[key], expected[key]));
        return {
          pass,
          message: () =>
            `Expected animated props ${JSON.stringify(props)} ${pass ? 'not ' : ''}to match ${JSON.stringify(expected)}`,
        };
      },
    });
  }
  withReanimatedTimer();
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
