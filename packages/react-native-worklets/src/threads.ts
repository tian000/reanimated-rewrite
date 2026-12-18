/**
 * Scheduling functions: how a worklet gets from one runtime to another.
 *
 * Every function here has the same shape: serialize what has to cross, hand it
 * to the Worklets module, and let the native side do the actual transfer. The
 * module seam also lets the pure-JS host build run the very same code paths.
 */
import type { RemoteFunction } from '@bench/worklets-api/types/memory/types.d.ts';

import { isBundleModeEnabled } from './debug/bundleMode';
import { captureScheduleStack } from './debug/scheduleStack';
import {
  createSerializable,
  createSerializableArray,
} from './memory/serializable';
import { isRNRuntime, isWorkletRuntime } from './runtimeKind';
import { WorkletsModule } from './WorkletsModule';

/**
 * Scheduling work onto the UI runtime from another runtime needs the Bundle
 * Mode, where the whole bundle - and not only the worklet - is available there.
 */
function assertCanReachUIRuntime(apiName: string): void {
  if (!isWorkletRuntime() || isBundleModeEnabled()) {
    return;
  }
  throw new Error(
    `[Worklets] \`${apiName}\` cannot be called from a Worklet Runtime. Enable the Bundle Mode to call it from there.`
  );
}

function reportScheduledFailure(error: unknown): void {
  console.error(error);
}

/**
 * Schedules a function on the UI Runtime.
 *
 * The callback runs asynchronously and never returns a value; a callback that
 * throws is reported and does not stop the rest of its batch.
 */
export function scheduleOnUI<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  assertCanReachUIRuntime('scheduleOnUI');
  const stack = captureScheduleStack();
  WorkletsModule.scheduleOnUI(
    createSerializableArray([worklet]),
    createSerializableArray(args),
    stack === undefined ? undefined : [stack]
  );
}

/**
 * @deprecated Use `scheduleOnUI` instead.
 *
 *   Returns a function that schedules its arguments on the UI Runtime.
 */
export function runOnUI<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => void {
  return (...args: Args) => {
    scheduleOnUI(worklet, ...args);
  };
}

/** Runs a worklet on the UI Runtime and returns its value synchronously. */
export function runOnUISync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): ReturnValue {
  assertCanReachUIRuntime('runOnUISync');
  const onUI = (): ReturnValue => {
    'worklet';
    return worklet(...args);
  };
  return WorkletsModule.runOnUISync(
    createSerializable(onUI),
    captureScheduleStack()
  ) as ReturnValue;
}

/**
 * Returns a function that runs its arguments synchronously on the UI runtime.
 *
 * The returned function must be called on the UI runtime; it is meant for code
 * that already lives there.
 */
export function executeOnUIRuntimeSync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => ReturnValue {
  return (...args: Args) => runOnUISync(worklet, ...args);
}

/** Runs a worklet on the UI Runtime and settles a promise with its result. */
export function runOnUIAsync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): Promise<ReturnValue> {
  return new Promise<ReturnValue>((resolve, reject) => {
    const onUI = (): void => {
      'worklet';
      try {
        resolve(worklet(...args));
      } catch (error) {
        reject(error);
      }
    };
    scheduleOnUI(onUI);
  });
}

/**
 * Schedules a function on the React Native Runtime.
 *
 * Already being on that runtime, the call is a plain microtask; from a Worklet
 * Runtime it is handed to the JavaScript scheduler of the React Native side.
 */
export function scheduleOnRN<Args extends unknown[], ReturnValue>(
  fun: ((...args: Args) => ReturnValue) | RemoteFunction,
  ...args: Args
): void {
  if (isRNRuntime()) {
    const callable = fun as (...args: Args) => ReturnValue;
    queueMicrotask(() => {
      try {
        callable(...args);
      } catch (error) {
        reportScheduledFailure(error);
      }
    });
    return;
  }
  WorkletsModule.scheduleOnRN(
    fun as RemoteFunction,
    createSerializableArray(args),
    captureScheduleStack()
  );
}

/**
 * @deprecated Use `scheduleOnRN` instead.
 *
 *   Returns a function that schedules its arguments on the React Native
 *   Runtime.
 */
export function runOnJS<Args extends unknown[], ReturnValue>(
  fun: ((...args: Args) => ReturnValue) | RemoteFunction
): (...args: Args) => void {
  return (...args: Args) => {
    scheduleOnRN(fun, ...args);
  };
}

/** Runs a function on the React Native Runtime and returns its value. */
export function runOnRNSync<Args extends unknown[], ReturnValue>(
  fun: ((...args: Args) => ReturnValue) | RemoteFunction,
  ...args: Args
): ReturnValue {
  if (isRNRuntime()) {
    return (fun as (...args: Args) => ReturnValue)(...args);
  }
  return WorkletsModule.runOnRNSync(
    fun as RemoteFunction,
    createSerializableArray(args),
    captureScheduleStack()
  ) as ReturnValue;
}

/**
 * @deprecated NOOP, don't use.
 *
 *   Microtasks are drained by the runtime that schedules them, so there is
 *   nothing left for the JavaScript side to flush.
 */
export function callMicrotasks(): void {
  // Intentional no-op.
}

/**
 * The id of the thread that currently executes JavaScript on this runtime.
 *
 * Native runtimes report the thread they were created on; a host build reports
 * a stable synthetic id per runtime kind.
 */
export function getCurrentThreadId(): string {
  return WorkletsModule.getCurrentThreadId();
}
