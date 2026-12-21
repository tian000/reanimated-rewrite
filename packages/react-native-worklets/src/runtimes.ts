/**
 * Worklet Runtimes: creation, scheduling onto them, and their lifetime.
 *
 * A Worklet Runtime is a JavaScript runtime of its own, identified by a numeric
 * `runtimeId`. The UI Runtime has the reserved id `UIRuntimeId`; every other
 * runtime is created on demand and can be aborted.
 */
import type { WorkletFunction, WorkletRuntime } from '@bench/worklets-api';
import type { WorkletRuntimeConfig } from '@bench/worklets-api/types/types.d.ts';

import { captureScheduleStack } from './debug/scheduleStack';
import { createSerializable } from './memory/serializable';
import { RuntimeKind } from './runtimeKind';
import { scheduleOnRN } from './threads';
import { WorkletsModule } from './WorkletsModule';

const kRuntimeAbortedError =
  '[Worklets] The Worklet Runtime was aborted or destroyed before the worklet finished.';

let nextAsyncCallId = 1;
const pendingAsyncCalls = new Map<
  number,
  {
    runtimeId: number;
    started: boolean;
    resolve: (value: unknown) => void;
    reject: (error: unknown) => void;
  }
>();

function markAsyncCallStarted(id: number): void {
  const entry = pendingAsyncCalls.get(id);
  if (entry !== undefined) {
    entry.started = true;
  }
}

function settleAsyncCall(id: number, ok: boolean, value: unknown): void {
  const entry = pendingAsyncCalls.get(id);
  if (entry === undefined) {
    return;
  }
  pendingAsyncCalls.delete(id);
  if (ok) {
    entry.resolve(value);
  } else {
    entry.reject(value);
  }
}

/** The id of the UI Worklet Runtime. */
export const UIRuntimeId: typeof RuntimeKind.UI = RuntimeKind.UI;

/** The name a runtime gets when the caller does not pick one. */
const kDefaultRuntimeName = 'worklet-runtime';

/** A worklet that does nothing, used when no initializer is given. */
const kNoopInitializer = (): void => {
  'worklet';
};

/**
 * How a runtime is wired, with the defaults of the published configuration
 * applied.
 */
interface NormalizedRuntimeConfig {
  readonly name: string;
  readonly initializer: (() => void) | undefined;
  readonly enableEventLoop: boolean;
  readonly enableLocking: boolean;
  readonly enableNetworking: boolean;
  readonly abortable: boolean;
  readonly useDefaultQueue: boolean;
  readonly customQueue: object | undefined;
}

/**
 * Creates a Worklet Runtime.
 *
 * The new runtime runs on its own thread and receives only what is passed to it
 * through `scheduleOnRuntime`, so every value it needs must be serializable.
 */
export function createWorkletRuntime(
  config?: WorkletRuntimeConfig
): WorkletRuntime;
/**
 * @deprecated Use `createWorkletRuntime({ name, initializer })` instead.
 */
export function createWorkletRuntime(
  name?: string,
  initializer?: () => void
): WorkletRuntime;
export function createWorkletRuntime(
  configOrName?: WorkletRuntimeConfig | string,
  initializer?: () => void
): WorkletRuntime {
  const config = normalizeRuntimeConfig(configOrName, initializer);
  return WorkletsModule.createWorkletRuntime(
    config.name,
    createSerializable(config.initializer ?? kNoopInitializer, false),
    config.useDefaultQueue,
    config.customQueue,
    config.enableEventLoop,
    config.enableLocking,
    config.enableNetworking,
    config.abortable
  );
}

/**
 * @deprecated Use `scheduleOnRuntime` instead.
 *
 *   Returns a function that schedules its arguments on the given runtime.
 */
export function runOnRuntime<Args extends unknown[], ReturnValue>(
  workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue
): WorkletFunction<Args, ReturnValue> {
  const schedule = (...args: Args): void => {
    scheduleOnRuntime(workletRuntime, worklet, ...args);
  };
  return schedule as unknown as WorkletFunction<Args, ReturnValue>;
}

function scheduleOnRuntimeFromRN<Args extends unknown[], ReturnValue>(
  workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  args: Args
): void {
  const onRuntime = (): ReturnValue => {
    'worklet';
    return worklet(...args);
  };
  WorkletsModule.scheduleOnRuntime(
    workletRuntime,
    createSerializable(onRuntime, false),
    captureScheduleStack()
  );
}

function scheduleOnRuntimeWithIdFromRN<Args extends unknown[], ReturnValue>(
  runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  args: Args
): void {
  const onRuntime = (): ReturnValue => {
    'worklet';
    return worklet(...args);
  };
  WorkletsModule.scheduleOnRuntimeWithId(
    runtimeId,
    createSerializable(onRuntime, false),
    captureScheduleStack()
  );
}

(
  globalThis as unknown as {
    __workletsScheduleOnRuntimeRN?: typeof scheduleOnRuntimeFromRN;
    __workletsScheduleOnRuntimeWithIdRN?: typeof scheduleOnRuntimeWithIdFromRN;
  }
).__workletsScheduleOnRuntimeRN = scheduleOnRuntimeFromRN;
(
  globalThis as unknown as {
    __workletsScheduleOnRuntimeWithIdRN?: typeof scheduleOnRuntimeWithIdFromRN;
  }
).__workletsScheduleOnRuntimeWithIdRN = scheduleOnRuntimeWithIdFromRN;

/** Schedules a worklet on the given Worklet Runtime. */
export function scheduleOnRuntime<Args extends unknown[], ReturnValue>(
  workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsModuleProxy?: {
      scheduleOnRuntimeWithId?: (id: number, fn: unknown, args?: unknown[]) => void;
    };
    __workletsScheduleOnRuntimeRN?: (
      rt: WorkletRuntime,
      fn: (...a: Args) => ReturnValue,
      a: Args
    ) => void;
  };
  if (g._WORKLET === true) {
    const runtimeId = (workletRuntime as { runtimeId?: number })?.runtimeId;
    if (
      typeof runtimeId === 'number' &&
      g.__workletsModuleProxy !== undefined &&
      typeof g.__workletsModuleProxy.scheduleOnRuntimeWithId === 'function'
    ) {
      g.__workletsModuleProxy.scheduleOnRuntimeWithId(runtimeId, worklet, args);
    }
    return;
  }
  if (typeof g.__workletsScheduleOnRuntimeRN === 'function') {
    g.__workletsScheduleOnRuntimeRN(workletRuntime, worklet, args);
  }
}

/** Schedules a worklet on the Worklet Runtime with the given id. */
export function scheduleOnRuntimeWithId<Args extends unknown[], ReturnValue>(
  runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsModuleProxy?: {
      scheduleOnRuntimeWithId?: (id: number, fn: unknown, args?: unknown[]) => void;
    };
    __workletsScheduleOnRuntimeWithIdRN?: (
      id: number,
      fn: (...a: Args) => ReturnValue,
      a: Args
    ) => void;
  };
  if (g._WORKLET === true) {
    if (
      g.__workletsModuleProxy !== undefined &&
      typeof g.__workletsModuleProxy.scheduleOnRuntimeWithId === 'function'
    ) {
      g.__workletsModuleProxy.scheduleOnRuntimeWithId(runtimeId, worklet, args);
    }
    return;
  }
  if (typeof g.__workletsScheduleOnRuntimeWithIdRN === 'function') {
    g.__workletsScheduleOnRuntimeWithIdRN(runtimeId, worklet, args);
  }
}

function runOnRuntimeSyncFromRN<Args extends unknown[], ReturnValue>(
  workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  args: Args
): ReturnValue {
  const onRuntime = (): ReturnValue => {
    'worklet';
    return worklet(...args);
  };
  return WorkletsModule.runOnRuntimeSync(
    workletRuntime,
    createSerializable(onRuntime, false),
    captureScheduleStack()
  ) as ReturnValue;
}

function runOnRuntimeSyncWithIdFromRN<Args extends unknown[], ReturnValue>(
  runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  args: Args
): ReturnValue {
  const onRuntime = (): ReturnValue => {
    'worklet';
    return worklet(...args);
  };
  return WorkletsModule.runOnRuntimeSyncWithId(
    runtimeId,
    createSerializable(onRuntime, false),
    captureScheduleStack()
  ) as ReturnValue;
}

(
  globalThis as unknown as {
    __workletsRunOnRuntimeSyncRN?: typeof runOnRuntimeSyncFromRN;
    __workletsRunOnRuntimeSyncWithIdRN?: typeof runOnRuntimeSyncWithIdFromRN;
  }
).__workletsRunOnRuntimeSyncRN = runOnRuntimeSyncFromRN;
(
  globalThis as unknown as {
    __workletsRunOnRuntimeSyncWithIdRN?: typeof runOnRuntimeSyncWithIdFromRN;
  }
).__workletsRunOnRuntimeSyncWithIdRN = runOnRuntimeSyncWithIdFromRN;

/** Runs a worklet on the given Worklet Runtime and returns its value. */
export function runOnRuntimeSync<Args extends unknown[], ReturnValue>(
  workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): ReturnValue {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsModuleProxy?: {
      runOnRuntimeSyncWithId?: (id: number, fn: unknown, args?: unknown[]) => unknown;
    };
    __workletsRunOnRuntimeSyncRN?: (
      rt: WorkletRuntime,
      fn: (...a: Args) => ReturnValue,
      a: Args
    ) => ReturnValue;
  };
  if (g._WORKLET === true) {
    const targetId = (workletRuntime as { runtimeId?: number })?.runtimeId;
    if (typeof targetId !== 'number') {
      throw new Error('[Worklets] Invalid Worklet Runtime.');
    }
    return g.__workletsModuleProxy!.runOnRuntimeSyncWithId!(
      targetId,
      worklet,
      args
    ) as ReturnValue;
  }
  return g.__workletsRunOnRuntimeSyncRN!(workletRuntime, worklet, args);
}

/** Runs a worklet on the Worklet Runtime with the given id and returns its value. */
export function runOnRuntimeSyncWithId<Args extends unknown[], ReturnValue>(
  runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): ReturnValue {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsModuleProxy?: {
      runOnRuntimeSyncWithId?: (id: number, fn: unknown, args?: unknown[]) => unknown;
    };
    __workletsRunOnRuntimeSyncWithIdRN?: (
      id: number,
      fn: (...a: Args) => ReturnValue,
      a: Args
    ) => ReturnValue;
  };
  if (g._WORKLET === true) {
    return g.__workletsModuleProxy!.runOnRuntimeSyncWithId!(
      runtimeId,
      worklet,
      args
    ) as ReturnValue;
  }
  return g.__workletsRunOnRuntimeSyncWithIdRN!(runtimeId, worklet, args);
}

function workletAsyncSettler(callId: number, ok: boolean, payload: unknown): void {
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

function workletAsyncRunner(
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

function runOnRuntimeAsyncFromRN<Args extends unknown[], ReturnValue>(
  workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  args: Args
): Promise<ReturnValue> {
  return new Promise<ReturnValue>((resolve, reject) => {
    const runtimeId = (workletRuntime as { runtimeId?: number }).runtimeId;
    if (
      typeof runtimeId === 'number' &&
      typeof WorkletsModule.isRuntimeAlive === 'function' &&
      !WorkletsModule.isRuntimeAlive(runtimeId)
    ) {
      reject(new Error(kRuntimeAbortedError));
      return;
    }
    const id = nextAsyncCallId++;
    pendingAsyncCalls.set(id, {
      runtimeId: typeof runtimeId === 'number' ? runtimeId : -1,
      started: false,
      resolve: resolve as (v: unknown) => void,
      reject,
    });
    const onRuntime = (): void => {
      'worklet';
      scheduleOnRN(markAsyncCallStarted, id);
      try {
        const res = worklet(...args);
        scheduleOnRN(settleAsyncCall, id, true, res);
      } catch (error) {
        scheduleOnRN(settleAsyncCall, id, false, error);
      }
    };
    scheduleOnRuntime(workletRuntime, onRuntime);
  });
}

function runOnRuntimeAsyncWithIdFromRN<Args extends unknown[], ReturnValue>(
  runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  args: Args
): Promise<ReturnValue> {
  return new Promise<ReturnValue>((resolve, reject) => {
    if (
      typeof WorkletsModule.isRuntimeAlive === 'function' &&
      !WorkletsModule.isRuntimeAlive(runtimeId)
    ) {
      reject(
        new Error(
          `[Worklets] scheduleOnRuntimeWithId: no worklet runtime found for id ${runtimeId}`
        )
      );
      return;
    }
    const id = nextAsyncCallId++;
    pendingAsyncCalls.set(id, {
      runtimeId,
      started: false,
      resolve: resolve as (v: unknown) => void,
      reject,
    });
    const onRuntime = (): void => {
      'worklet';
      scheduleOnRN(markAsyncCallStarted, id);
      try {
        const res = worklet(...args);
        scheduleOnRN(settleAsyncCall, id, true, res);
      } catch (error) {
        scheduleOnRN(settleAsyncCall, id, false, error);
      }
    };
    scheduleOnRuntimeWithId(runtimeId, onRuntime);
  });
}

(
  globalThis as unknown as {
    __workletsRunOnRuntimeAsyncRN?: typeof runOnRuntimeAsyncFromRN;
    __workletsRunOnRuntimeAsyncWithIdRN?: typeof runOnRuntimeAsyncWithIdFromRN;
  }
).__workletsRunOnRuntimeAsyncRN = runOnRuntimeAsyncFromRN;
(
  globalThis as unknown as {
    __workletsRunOnRuntimeAsyncWithIdRN?: typeof runOnRuntimeAsyncWithIdFromRN;
  }
).__workletsRunOnRuntimeAsyncWithIdRN = runOnRuntimeAsyncWithIdFromRN;

/** Runs a worklet on the given Worklet Runtime and settles a promise with it. */
export function runOnRuntimeAsync<Args extends unknown[], ReturnValue>(
  workletRuntime: WorkletRuntime,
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
      { resolve: (v: unknown) => void; reject: (e: unknown) => void; targetId?: number }
    >;
    __workletsModuleProxy?: {
      scheduleOnRuntimeWithId?: (id: number, fn: unknown, args?: unknown[]) => void;
    };
    __workletsRunOnRuntimeAsyncRN?: (
      rt: WorkletRuntime,
      fn: (...a: Args) => ReturnValue,
      a: Args
    ) => Promise<ReturnValue>;
  };
  if (g._WORKLET === true) {
    const targetId = (workletRuntime as { runtimeId?: number })?.runtimeId;
    const callerId = typeof g._WORKLET_RUNTIME_ID === 'number' ? g._WORKLET_RUNTIME_ID : 2;
    return new Promise<ReturnValue>((resolve, reject) => {
      if (typeof targetId !== 'number') {
        reject(new Error('[Worklets] Invalid Worklet Runtime.'));
        return;
      }
      const nextId = (g.__workletsNextAsyncId ?? 0) + 1;
      g.__workletsNextAsyncId = nextId;
      if (g.__workletsPendingAsync === undefined) {
        g.__workletsPendingAsync = {};
      }
      g.__workletsPendingAsync[nextId] = {
        resolve: resolve as (v: unknown) => void,
        reject,
        targetId,
      };
      try {
        g.__workletsModuleProxy?.scheduleOnRuntimeWithId?.(targetId, workletAsyncRunner, [
          callerId,
          nextId,
          worklet,
          args,
          workletAsyncSettler,
        ]);
      } catch (err) {
        delete g.__workletsPendingAsync[nextId];
        reject(err);
      }
    });
  }
  return g.__workletsRunOnRuntimeAsyncRN!(workletRuntime, worklet, args);
}

/** Runs a worklet on the Worklet Runtime with the given id, as a promise. */
export function runOnRuntimeAsyncWithId<Args extends unknown[], ReturnValue>(
  runtimeId: number,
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
      { resolve: (v: unknown) => void; reject: (e: unknown) => void; targetId?: number }
    >;
    __workletsModuleProxy?: {
      scheduleOnRuntimeWithId?: (id: number, fn: unknown, args?: unknown[]) => void;
    };
    __workletsRunOnRuntimeAsyncWithIdRN?: (
      id: number,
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
        targetId: runtimeId,
      };
      try {
        g.__workletsModuleProxy?.scheduleOnRuntimeWithId?.(runtimeId, workletAsyncRunner, [
          callerId,
          nextId,
          worklet,
          args,
          workletAsyncSettler,
        ]);
      } catch (err) {
        delete g.__workletsPendingAsync[nextId];
        reject(err);
      }
    });
  }
  return g.__workletsRunOnRuntimeAsyncWithIdRN!(runtimeId, worklet, args);
}

/** The handle of the UI Worklet Runtime. */
export function getUIRuntimeHolder(): object {
  return WorkletsModule.getUIRuntimeHolder();
}

/** The handle of the scheduler that owns the UI runtime's queues. */
export function getUISchedulerHolder(): object {
  return WorkletsModule.getUISchedulerHolder();
}

/**
 * Stops a Worklet Runtime created with `abortable: true`.
 *
 * Returns whether the runtime was aborted; an unknown or already aborted
 * runtime, and the UI Runtime, answer `false`.
 */
export function abortWorkletRuntime(runtimeId: number): boolean {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsPendingAsync?: Record<
      number,
      { resolve: (v: unknown) => void; reject: (e: unknown) => void; targetId?: number }
    >;
    __workletsModuleProxy?: { abortWorkletRuntime?: (id: number) => boolean };
  };
  if (g._WORKLET === true) {
    if (
      g.__workletsModuleProxy !== undefined &&
      typeof g.__workletsModuleProxy.abortWorkletRuntime === 'function'
    ) {
      const aborted = g.__workletsModuleProxy.abortWorkletRuntime(runtimeId);
      if (aborted && g.__workletsPendingAsync !== undefined) {
        const map = g.__workletsPendingAsync;
        const keys = Object.keys(map);
        for (let i = 0; i < keys.length; i++) {
          const k = Number(keys[i]);
          const entry = map[k];
          if (entry !== undefined && entry.targetId === runtimeId) {
            delete map[k];
            entry.reject(
              new Error(
                '[Worklets] The Worklet Runtime was aborted or destroyed before the worklet finished.'
              )
            );
          }
        }
      }
      return aborted;
    }
    return false;
  }
  const aborted = WorkletsModule.abortWorkletRuntime(runtimeId);
  if (aborted) {
    for (const [callId, entry] of Array.from(pendingAsyncCalls.entries())) {
      if (entry.runtimeId === runtimeId && !entry.started) {
        pendingAsyncCalls.delete(callId);
        entry.reject(new Error(kRuntimeAbortedError));
      }
    }
  }
  return aborted;
}

function normalizeRuntimeConfig(
  configOrName?: WorkletRuntimeConfig | string,
  initializer?: () => void
): NormalizedRuntimeConfig {
  const config = toRuntimeConfig(configOrName, initializer);
  const queue = config.queue;
  const useLegacyCustomQueue =
    queue === undefined && config.useDefaultQueue === false;
  const customQueue = useLegacyCustomQueue
    ? config.customQueue
    : typeof queue === 'object' && queue !== null
      ? queue
      : undefined;
  const enableLocking = config.enableLocking ?? true;
  const enableEventLoop = config.enableEventLoop ?? enableLocking;
  if (!enableLocking && enableEventLoop) {
    throw new Error(
      '[Worklets] The Event Loop cannot be enabled on a runtime without locking. Pass `enableEventLoop: false` together with `enableLocking: false`.'
    );
  }
  assertPollingRate(config.animationQueuePollingRate);
  return {
    name: config.name ?? kDefaultRuntimeName,
    initializer: config.initializer,
    enableEventLoop,
    enableLocking,
    enableNetworking: config.enableNetworking ?? true,
    abortable: config.abortable ?? false,
    useDefaultQueue:
      useLegacyCustomQueue || queue === undefined || queue === 'default',
    customQueue,
  };
}

function toRuntimeConfig(
  configOrName?: WorkletRuntimeConfig | string,
  initializer?: () => void
): WorkletRuntimeConfig {
  if (typeof configOrName === 'string') {
    return { name: configOrName, initializer };
  }
  if (configOrName !== undefined) {
    return configOrName;
  }
  return initializer === undefined ? {} : { initializer };
}

/**
 * The animation-queue polling rate configures the native event loop, which owns
 * the timing of that queue; the bridge call below has no parameter for it. It is
 * still validated, so that a bad value fails loudly here instead of being
 * silently ignored.
 */
function assertPollingRate(pollingRateMs: number | undefined): void {
  if (pollingRateMs === undefined) {
    return;
  }
  if (!Number.isFinite(pollingRateMs) || pollingRateMs <= 0) {
    throw new Error(
      `[Worklets] \`animationQueuePollingRate\` must be a positive number of milliseconds, got ${String(pollingRateMs)}.`
    );
  }
}
