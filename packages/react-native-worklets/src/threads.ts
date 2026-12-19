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
function scheduleOnUIFromRN<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  args: Args
): void {
  assertCanReachUIRuntime('scheduleOnUI');
  const stack = captureScheduleStack();
  WorkletsModule.scheduleOnUI(
    createSerializableArray([worklet]),
    createSerializableArray(args),
    stack === undefined ? undefined : [stack]
  );
}

function runOnUISyncFromRN<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  args: Args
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

(
  globalThis as unknown as {
    __workletsScheduleOnUIRN?: typeof scheduleOnUIFromRN;
    __workletsRunOnUISyncRN?: typeof runOnUISyncFromRN;
  }
).__workletsScheduleOnUIRN = scheduleOnUIFromRN;
(
  globalThis as unknown as {
    __workletsRunOnUISyncRN?: typeof runOnUISyncFromRN;
  }
).__workletsRunOnUISyncRN = runOnUISyncFromRN;

export function scheduleOnUI<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsModuleProxy?: {
      scheduleOnRuntimeWithId?: (id: number, fn: unknown, args?: unknown[]) => void;
    };
    __workletsScheduleOnUIRN?: (fn: (...a: Args) => ReturnValue, a: Args) => void;
  };
  if (g._WORKLET === true) {
    g.__workletsModuleProxy?.scheduleOnRuntimeWithId?.(2, worklet, args);
    return;
  }
  g.__workletsScheduleOnUIRN!(worklet, args);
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
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsModuleProxy?: {
      runOnRuntimeSyncWithId?: (id: number, fn: unknown, args?: unknown[]) => unknown;
    };
    __workletsRunOnUISyncRN?: (fn: (...a: Args) => ReturnValue, a: Args) => ReturnValue;
  };
  if (g._WORKLET === true) {
    return g.__workletsModuleProxy!.runOnRuntimeSyncWithId!(2, worklet, args) as ReturnValue;
  }
  return g.__workletsRunOnUISyncRN!(worklet, args);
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

let nextUiAsyncId = 1;
const pendingUiAsync = new Map<
  number,
  { resolve: (value: unknown) => void; reject: (error: unknown) => void }
>();

function settleUiAsync(id: number, ok: boolean, value: unknown): void {
  const entry = pendingUiAsync.get(id);
  if (entry === undefined) {
    return;
  }
  pendingUiAsync.delete(id);
  if (ok) {
    entry.resolve(value);
  } else {
    entry.reject(value);
  }
}

function uiAsyncRunner(
  fn: (...args: unknown[]) => unknown,
  args: unknown[],
  id: number,
  settle: (id: number, ok: boolean, value: unknown) => void
): void {
  'worklet';
  const proxy = (
    globalThis as unknown as {
      __workletsModuleProxy?: {
        scheduleOnRNDirect?: (
          fn: unknown,
          a0: unknown,
          a1: unknown,
          a2: unknown
        ) => void;
      };
    }
  ).__workletsModuleProxy;
  try {
    const res = fn(...args);
    if (proxy !== undefined && typeof proxy.scheduleOnRNDirect === 'function') {
      proxy.scheduleOnRNDirect(settle, id, true, res);
    } else {
      settle(id, true, res);
    }
  } catch (error) {
    if (proxy !== undefined && typeof proxy.scheduleOnRNDirect === 'function') {
      proxy.scheduleOnRNDirect(settle, id, false, error);
    } else {
      settle(id, false, error);
    }
  }
}

function runOnUIAsyncFromRN<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  args: Args
): Promise<ReturnValue> {
  return new Promise<ReturnValue>((resolve, reject) => {
    const id = nextUiAsyncId++;
    pendingUiAsync.set(id, {
      resolve: resolve as (v: unknown) => void,
      reject,
    });
    scheduleOnUI(
      uiAsyncRunner,
      worklet as (...args: unknown[]) => unknown,
      args,
      id,
      settleUiAsync
    );
  });
}

(
  globalThis as unknown as {
    __workletsRunOnUIAsyncRN?: typeof runOnUIAsyncFromRN;
  }
).__workletsRunOnUIAsyncRN = runOnUIAsyncFromRN;

function uiWorkletAsyncSettler(callId: number, ok: boolean, payload: unknown): void {
  'worklet';
  const g = globalThis as unknown as {
    __workletsPendingAsync?: Record<
      number,
      { resolve: (v: unknown) => void; reject: (e: unknown) => void }
    >;
  };
  const map = g.__workletsPendingAsync;
  if (map === undefined) {
    return;
  }
  const entry = map[callId];
  if (entry === undefined) {
    return;
  }
  delete map[callId];
  if (ok) {
    entry.resolve(payload);
  } else {
    entry.reject(payload);
  }
}

function uiWorkletAsyncRunner(
  callerRuntimeId: number,
  callId: number,
  fn: (...args: unknown[]) => unknown,
  args: unknown[],
  settler: (id: number, ok: boolean, payload: unknown) => void
): void {
  'worklet';
  const g = globalThis as unknown as {
    __workletsModuleProxy?: {
      scheduleOnRuntimeWithId?: (id: number, fn: unknown, args?: unknown[]) => void;
    };
  };
  try {
    const res = fn(...args);
    g.__workletsModuleProxy?.scheduleOnRuntimeWithId?.(callerRuntimeId, settler, [
      callId,
      true,
      res,
    ]);
  } catch (error) {
    g.__workletsModuleProxy?.scheduleOnRuntimeWithId?.(callerRuntimeId, settler, [
      callId,
      false,
      error,
    ]);
  }
}

/** Runs a worklet on the UI Runtime and settles a promise with its result. */
export function runOnUIAsync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): Promise<ReturnValue> {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    _WORKLET_RUNTIME_ID?: number;
    __workletsNextAsyncId?: number;
    __workletsPendingAsync?: Record<
      number,
      { resolve: (v: unknown) => void; reject: (e: unknown) => void }
    >;
    __workletsModuleProxy?: {
      scheduleOnRuntimeWithId?: (id: number, fn: unknown, args?: unknown[]) => void;
    };
    __workletsRunOnUIAsyncRN?: (
      fn: (...a: Args) => ReturnValue,
      a: Args
    ) => Promise<ReturnValue>;
  };
  if (g._WORKLET === true) {
    const callerId = typeof g._WORKLET_RUNTIME_ID === 'number' ? g._WORKLET_RUNTIME_ID : 2;
    return new Promise<ReturnValue>((resolve, reject) => {
      const nextId = (g.__workletsNextAsyncId ?? 0) + 1;
      g.__workletsNextAsyncId = nextId;
      if (g.__workletsPendingAsync === undefined) {
        g.__workletsPendingAsync = {};
      }
      g.__workletsPendingAsync[nextId] = {
        resolve: resolve as (v: unknown) => void,
        reject,
      };
      try {
        g.__workletsModuleProxy?.scheduleOnRuntimeWithId?.(2, uiWorkletAsyncRunner, [
          callerId,
          nextId,
          worklet,
          args,
          uiWorkletAsyncSettler,
        ]);
      } catch (err) {
        delete g.__workletsPendingAsync[nextId];
        reject(err);
      }
    });
  }
  return g.__workletsRunOnUIAsyncRN!(worklet, args);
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
  'worklet';
  const kind =
    (globalThis as { __RUNTIME_KIND?: number; _RUNTIME_KIND?: number }).__RUNTIME_KIND ??
    (globalThis as { _RUNTIME_KIND?: number })._RUNTIME_KIND ??
    1;
  if (kind === 1) {
    const callable = fun as (...args: Args) => ReturnValue;
    queueMicrotask(() => {
      try {
        callable(...args);
      } catch (error) {
        console.error(error);
      }
    });
    return;
  }
  const proxy = (
    globalThis as {
      __workletsModuleProxy?: {
        scheduleOnRN(fn: unknown, args?: unknown, stack?: unknown): void;
        createSerializableArray(arr: unknown[]): unknown;
      };
    }
  ).__workletsModuleProxy;
  if (proxy !== undefined) {
    proxy.scheduleOnRN(fun, proxy.createSerializableArray(args));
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
  'worklet';
  return (...args: Args) => {
    'worklet';
    scheduleOnRN(fun, ...args);
  };
}

/** Runs a function on the React Native Runtime and returns its value. */
export function runOnRNSync<Args extends unknown[], ReturnValue>(
  fun: ((...args: Args) => ReturnValue) | RemoteFunction,
  ...args: Args
): ReturnValue {
  'worklet';
  const kind =
    (globalThis as { __RUNTIME_KIND?: number; _RUNTIME_KIND?: number }).__RUNTIME_KIND ??
    (globalThis as { _RUNTIME_KIND?: number })._RUNTIME_KIND ??
    1;
  if (kind === 1) {
    return (fun as (...args: Args) => ReturnValue)(...args);
  }
  const proxy = (
    globalThis as {
      __workletsModuleProxy?: {
        runOnRNSync(fn: unknown, args?: unknown, stack?: unknown): unknown;
        createSerializableArray(arr: unknown[]): unknown;
      };
    }
  ).__workletsModuleProxy;
  if (proxy !== undefined) {
    return proxy.runOnRNSync(fun, proxy.createSerializableArray(args)) as ReturnValue;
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
  'worklet';
  // Intentional no-op.
}

/**
 * The id of the thread that currently executes JavaScript on this runtime.
 *
 * Native runtimes report the thread they were created on; a host build reports
 * a stable synthetic id per runtime kind.
 */
export function getCurrentThreadId(): string {
  'worklet';
  const proxy = (
    globalThis as { __workletsModuleProxy?: { getCurrentThreadId(): string } }
  ).__workletsModuleProxy;
  if (proxy !== undefined) {
    return proxy.getCurrentThreadId();
  }
  return WorkletsModule.getCurrentThreadId();
}
