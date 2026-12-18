/**
 * The pure-JS replacement for the native Worklets module.
 *
 * Worklets normally talk to C++ through the JSI-installed
 * `globalThis.__workletsModuleProxy`, which owns real threads, a real
 * serializer and real shared memory. Web, Jest and plain Node builds have none
 * of that, so this module implements the same interface single-threaded:
 *
 * - a serializable is a tagged object holding the value it stands for, so
 *   nothing is copied and identity is preserved where the caller expects it;
 * - the UI runtime and the Worker Runtimes run on this thread, behind a queue
 *   that mimics the frame boundary of the real UI run loop;
 * - a failure inside one scheduled callback is reported and does not stop the
 *   other callbacks of the same batch.
 *
 * Everything is bounded: `kMaxPendingHostJobs` pending jobs and
 * `kMaxHostRuntimes` live runtimes, so a runaway host build fails loudly
 * instead of growing without limit.
 */
import type {
  IWorkletsModule,
  SerializableRef,
  SynchronizableRef,
  WorkletRuntime,
} from '@bench/worklets-api';

import {
  getStaticFeatureFlagSources,
  isDevEnabled,
  staticFeatureFlagDefaults,
  workletsGlobals,
  type CustomSerializationEntry,
} from '../globals';
import { RuntimeKind, getRuntimeKind } from '../runtimeKind';
import { workletCallable } from './hostCallable';

/** How many scheduled callbacks may wait for one frame boundary. */
const kMaxPendingHostJobs = 1 << 16;

/** How many Worker Runtimes a host build may create. */
const kMaxHostRuntimes = 64;

/** Runtime ids of Worker Runtimes start past the reserved runtime kinds. */
const kFirstWorkerRuntimeId = 100;

/** Every serializable this module mints is one of these. */
type HostKind =
  | 'opaque'
  | 'self'
  | 'object'
  | 'array'
  | 'map'
  | 'set'
  | 'regexp'
  | 'error'
  | 'arrayBufferView'
  | 'turboModuleLike'
  | 'custom'
  | 'worklet';

interface HostRef {
  __serializableRef: true;
  __remoteFunction?: true;
  __hostKind: HostKind;
  __hostValue?: unknown;
  __hostError?: { name: string; message: string; stack: string | undefined };
  __hostRegExp?: { pattern: string; flags: string };
  __hostView?: {
    typeName: string;
    buffer: ArrayBuffer;
    byteOffset: number;
    length: number;
  };
  __hostProto?: object;
  __hostCustom?: { dataRef: unknown; typeId: number };
}

interface HostSynchronizableState {
  value: unknown;
  isFixed: boolean;
  locked: boolean;
  dirty: boolean;
}

type HostSynchronizableRef = SynchronizableRef<unknown> & {
  __hostSynchronizable: HostSynchronizableState;
};

interface HostRuntime {
  readonly name: string;
  readonly runtimeId: number;
}

function isSerializableOfThisModule(value: unknown): value is HostRef {
  return (
    typeof value === 'object' &&
    value !== null &&
    (value as HostRef).__serializableRef === true
  );
}

function createRef<T>(kind: HostKind, value: unknown): SerializableRef<T> {
  const ref: HostRef = {
    __serializableRef: true,
    __hostKind: kind,
    __hostValue: value,
  };
  return ref as unknown as SerializableRef<T>;
}

function createRefWith<T>(kind: HostKind, decorate: (ref: HostRef) => void) {
  const ref = createRef<T>('custom', undefined) as unknown as HostRef;
  ref.__hostKind = kind;
  decorate(ref);
  return ref;
}

// ---------------------------------------------------------------------------
// The UI queue
// ---------------------------------------------------------------------------

let pendingUIJobs: (() => void)[] = [];
let uiFlushScheduled = false;
let overflowReported = false;

function requestFrameCallback(callback: () => void): void {
  const requestFrame = workletsGlobals().requestAnimationFrame;
  if (typeof requestFrame === 'function') {
    requestFrame(callback);
    return;
  }
  setTimeout(callback, 0);
}

function flushUIJobs(): void {
  uiFlushScheduled = false;
  const jobs = pendingUIJobs;
  pendingUIJobs = [];
  for (const job of jobs) {
    try {
      job();
    } catch (error) {
      // One failing callback must not cancel the rest of its batch.
      console.error(error);
    }
  }
}

function scheduleUIJob(job: () => void, apiName: string): void {
  if (pendingUIJobs.length >= kMaxPendingHostJobs) {
    if (!overflowReported) {
      overflowReported = true;
      console.error(
        `[Worklets] ${apiName}: more than ${kMaxPendingHostJobs} callbacks are already waiting for the UI runtime.`
      );
    }
    return;
  }
  pendingUIJobs.push(job);
  if (uiFlushScheduled) {
    return;
  }
  uiFlushScheduled = true;
  requestFrameCallback(flushUIJobs);
}

// ---------------------------------------------------------------------------
// The host runtimes
// ---------------------------------------------------------------------------

const hostRuntimes = new Map<number, HostRuntime>();
let nextWorkerRuntimeId = kFirstWorkerRuntimeId;

let uiRuntimeHolder: object | undefined;
let uiSchedulerHolder: object | undefined;

const dynamicFlags: Record<string, boolean> = { EXAMPLE_DYNAMIC_FLAG: false };

function createHostRuntime(name: string): HostRuntime {
  if (hostRuntimes.size >= kMaxHostRuntimes) {
    throw new Error(
      `[Worklets] Cannot create more than ${kMaxHostRuntimes} Worker Runtimes.`
    );
  }
  const runtime: HostRuntime = { name, runtimeId: nextWorkerRuntimeId };
  nextWorkerRuntimeId += 1;
  hostRuntimes.set(runtime.runtimeId, runtime);
  return runtime;
}

function assertRuntime(runtimeId: number, apiName: string): void {
  if (runtimeId === RuntimeKind.UI || hostRuntimes.has(runtimeId)) {
    return;
  }
  throw new Error(
    `[Worklets] ${apiName}: the Worklet Runtime ${runtimeId} does not exist.`
  );
}

// ---------------------------------------------------------------------------
// Unpacking
// ---------------------------------------------------------------------------

function unpackValue(value: unknown, seen: Map<object, unknown>): unknown {
  if (!isSerializableOfThisModule(value)) {
    return value;
  }
  if (seen.has(value)) {
    return seen.get(value);
  }
  switch (value.__hostKind) {
    case 'opaque':
      return value.__hostValue;
    case 'self':
      return value;
    case 'object': {
      const props = value.__hostValue as Record<string, unknown>;
      const unpacked: Record<string, unknown> = {};
      seen.set(value, unpacked);
      defineUnpackedProps(unpacked, props, seen);
      return unpacked;
    }
    case 'array': {
      const elements = value.__hostValue as unknown[];
      const unpacked = new Array<unknown>(elements.length);
      seen.set(value, unpacked);
      for (let index = 0; index < elements.length; index += 1) {
        unpacked[index] = unpackValue(elements[index], seen);
      }
      return unpacked;
    }
    case 'map': {
      const { keys, values } = value.__hostValue as {
        keys: unknown[];
        values: unknown[];
      };
      const unpacked = new Map<unknown, unknown>();
      seen.set(value, unpacked);
      const count = Math.min(keys.length, values.length);
      for (let index = 0; index < count; index += 1) {
        unpacked.set(
          unpackValue(keys[index], seen),
          unpackValue(values[index], seen)
        );
      }
      return unpacked;
    }
    case 'set': {
      const elements = value.__hostValue as unknown[];
      const unpacked = new Set<unknown>();
      seen.set(value, unpacked);
      for (const element of elements) {
        unpacked.add(unpackValue(element, seen));
      }
      return unpacked;
    }
    case 'regexp': {
      const { pattern, flags } = value.__hostRegExp as {
        pattern: string;
        flags: string;
      };
      return new RegExp(pattern, flags);
    }
    case 'error': {
      const { name, message, stack } = value.__hostError as {
        name: string;
        message: string;
        stack: string | undefined;
      };
      const error = new Error(message);
      error.name = name;
      if (stack !== undefined) {
        error.stack = stack;
      }
      return error;
    }
    case 'arrayBufferView': {
      const { typeName, buffer, byteOffset, length } = value.__hostView as {
        typeName: string;
        buffer: ArrayBuffer;
        byteOffset: number;
        length: number;
      };
      const viewConstructor = (
        globalThis as unknown as Record<
          string,
          new (buffer: ArrayBuffer, byteOffset: number, length: number) => object
        >
      )[typeName];
      return new viewConstructor(buffer, byteOffset, length);
    }
    case 'turboModuleLike': {
      const props = value.__hostValue as Record<string, unknown>;
      const unpacked = Object.create(value.__hostProto as object) as Record<
        string,
        unknown
      >;
      seen.set(value, unpacked);
      defineUnpackedProps(unpacked, props, seen);
      return unpacked;
    }
    case 'custom': {
      const { dataRef, typeId } = value.__hostCustom as {
        dataRef: unknown;
        typeId: number;
      };
      const registration: CustomSerializationEntry | undefined =
        workletsGlobals().__customSerializationRegistry?.[typeId];
      if (registration === undefined) {
        return undefined;
      }
      return registration.unpack(unpackValue(dataRef, seen) as object);
    }
    case 'worklet': {
      const props = value.__hostValue as Record<symbol, unknown>;
      return props[workletCallable];
    }
  }
}

function defineUnpackedProps(
  target: Record<string, unknown>,
  props: Record<string, unknown>,
  seen: Map<object, unknown>
): void {
  for (const key of Object.keys(props)) {
    Object.defineProperty(target, key, {
      value: unpackValue(props[key], seen),
      enumerable: true,
      writable: true,
      configurable: true,
    });
  }
}

function unpack<T>(value: unknown): T {
  return unpackValue(value, new Map()) as T;
}

/** Unpacks a serializable that stands for a function into the callable. */
function unpackCallable(
  value: unknown,
  apiName: string
): (...args: unknown[]) => unknown {
  const callable = unpack<unknown>(value);
  if (typeof callable !== 'function') {
    throw new Error(`[Worklets] ${apiName}: the worklet is not a function.`);
  }
  return callable as (...args: unknown[]) => unknown;
}

function unpackArguments(serializableArgs: unknown): unknown[] {
  if (serializableArgs === undefined) {
    return [];
  }
  const args = unpack<unknown>(serializableArgs);
  return Array.isArray(args) ? args : [];
}

function settlePromise(resolveOrReject: unknown, valueOrError: unknown): void {
  if (resolveOrReject === undefined) {
    return;
  }
  const seen = new Map<object, unknown>();
  const settle = unpackValue(resolveOrReject, seen);
  if (typeof settle !== 'function') {
    return;
  }
  (settle as (value: unknown) => void)(unpackValue(valueOrError, seen));
}

function runSettled(
  worklet: unknown,
  args: unknown[],
  resolve: unknown,
  reject: unknown
): void {
  try {
    settlePromise(resolve, unpackCallable(worklet, 'scheduleOnRuntime')(...args));
  } catch (error) {
    settlePromise(reject, error);
  }
}

// ---------------------------------------------------------------------------
// Synchronizables and shareables
// ---------------------------------------------------------------------------

function synchronizableState(
  synchronizableRef: SynchronizableRef<unknown>
): HostSynchronizableState {
  return (synchronizableRef as HostSynchronizableRef).__hostSynchronizable;
}

function resolveNextValue(next: unknown, previous: unknown): unknown {
  return typeof next === 'function'
    ? (next as (prev: unknown) => unknown)(previous)
    : next;
}

function createHostShareable(
  hostRuntimeId: number,
  initial: unknown,
  decorateHost: unknown,
  decorateGuest: unknown
): object {
  const state = { value: unpack<unknown>(initial) };
  const isHost = getRuntimeKind() === hostRuntimeId;
  const shareable: Record<string, unknown> = {
    __serializableRef: true,
    __hostKind: 'self',
    __shareableRef: true,
    isHost,
    // The host side reads the value, the guest side reads it through the
    // accessors; both see the same state.
    get value(): unknown {
      return state.value;
    },
    getSync: () => state.value,
    getAsync: () => Promise.resolve(state.value),
    setSync: (value: unknown) => {
      state.value = resolveNextValue(value, state.value);
    },
    setAsync: (value: unknown) => {
      state.value = resolveNextValue(value, state.value);
    },
  };
  const decorate = isHost ? decorateHost : decorateGuest;
  if (decorate !== undefined) {
    const decorator = unpack<unknown>(decorate);
    if (typeof decorator === 'function') {
      decorator(shareable);
    }
  }
  return shareable;
}

// ---------------------------------------------------------------------------
// The module
// ---------------------------------------------------------------------------

/** A runtime-less module used when no native Worklets module is installed. */
export function createHostWorkletsModule(): IWorkletsModule {
  return {
    createSerializableImport: <TValue>(source: string, imported: string) => {
      // Bundle Mode imports are resolved inside a bundle by the native runtime;
      // a host build has no bundle to resolve them in.
      if (isDevEnabled()) {
        console.warn(
          `[Worklets] The Bundle Mode import \`${imported}\` from \`${source}\` is unavailable in the host fallback.`
        );
      }
      return createRef<TValue>('opaque', undefined);
    },
    createSerializableString: (str) => createRef('opaque', str),
    createSerializableNumber: (num) => createRef('opaque', num),
    createSerializableBoolean: (bool) => createRef('opaque', bool),
    createSerializableBigInt: (bigInt) => createRef('opaque', bigInt),
    createSerializableUndefined: () => createRef('opaque', undefined),
    createSerializableNull: () => createRef('opaque', null),
    createSerializableTurboModuleLike: <
      TProps extends object,
      TProto extends object,
    >(
      props: TProps,
      proto: TProto
    ) => {
      const ref = createRef<TProps>('turboModuleLike', props);
      (ref as unknown as HostRef).__hostProto = proto;
      return ref;
    },
    createSerializableObject: <T extends object>(obj: T) =>
      createRef<T>('object', obj),
    createSerializableHostObject: <T extends object>(obj: T) =>
      createRef<T>('opaque', obj),
    createSerializableArray: (array) => createRef('array', array),
    createSerializableArrayBuffer: (arrayBuffer) =>
      createRef('opaque', arrayBuffer),
    createSerializableMap: (keys, values) => createRef('map', { keys, values }),
    createSerializableSet: (values) => createRef('set', values),
    createSerializableError: (name, message, stack) =>
      createRefWith<Error>('error', (ref) => {
        ref.__hostError = { name, message, stack };
      }) as unknown as SerializableRef<Error>,
    createSerializableRegExp: (pattern, flags) =>
      createRefWith<RegExp>('regexp', (ref) => {
        ref.__hostRegExp = { pattern, flags };
      }) as unknown as SerializableRef<RegExp>,
    createSerializableArrayBufferView: <TValue extends ArrayBufferView>(
      typeName: string,
      buffer: ArrayBuffer,
      byteOffset: number,
      length: number
    ) =>
      createRefWith<TValue>('arrayBufferView', (ref) => {
        ref.__hostView = { typeName, buffer, byteOffset, length };
      }) as unknown as SerializableRef<TValue>,
    createSerializableNonWorkletFunction: (fun) => {
      const ref = createRef<typeof fun>('opaque', fun);
      (ref as unknown as HostRef).__remoteFunction = true;
      return ref;
    },
    createSerializableWorklet: (worklet) => {
      const ref = createRef<object>('worklet', worklet);
      (ref as unknown as HostRef).__remoteFunction = true;
      return ref;
    },
    makeWeakSerializableRef: (serializable) => ({ marker: serializable }),
    derefWeakSerializableRef: (marker) =>
      (marker as { marker: SerializableRef<unknown> }).marker,
    createCustomSerializable: (data, typeId) =>
      createRefWith('custom', (ref) => {
        ref.__hostCustom = { dataRef: data, typeId };
      }) as unknown as SerializableRef<unknown>,
    registerCustomSerializable: () => {
      // The registry lives in JS (`globalThis.__customSerializationRegistry`),
      // so a host build has nothing to install on the native side.
    },
    createShareable: <TValue>(
      hostRuntimeId: number,
      initial: SerializableRef<TValue>,
      _initSynchronously: boolean,
      decorateHost: SerializableRef<unknown>,
      decorateGuest: SerializableRef<unknown>
    ) =>
      createHostShareable(
        hostRuntimeId,
        initial,
        decorateHost,
        decorateGuest
      ) as unknown as SerializableRef<TValue>,
    scheduleOnRN: (fun, args) => {
      const callable = unpackCallable(fun, 'scheduleOnRN');
      const unpackedArgs = unpackArguments(args);
      queueMicrotask(() => {
        try {
          callable(...unpackedArgs);
        } catch (error) {
          console.error(error);
        }
      });
    },
    runOnRNSync: (fun, args) =>
      unpackCallable(fun, 'runOnRNSync')(...unpackArguments(args)) as never,
    scheduleOnUI: (serializableArrayOfWorklets, serializableArrayOfArguments) => {
      const worklet = unpack<unknown[]>(serializableArrayOfWorklets)[0];
      const args = unpackArguments(serializableArrayOfArguments);
      scheduleUIJob(() => {
        unpackCallable(worklet, 'scheduleOnUI')(...args);
      }, 'scheduleOnUI');
    },
    runOnUISync: (serializable) =>
      unpackCallable(serializable, 'runOnUISync')() as never,
    createWorkletRuntime: (
      name,
      _initializer,
      _useDefaultQueue,
      _customQueue,
      enableEventLoop,
      enableLocking,
      _enableNetworking,
      _abortable
    ) => {
      if (enableEventLoop && !enableLocking) {
        throw new Error(
          '[Worklets] The Event Loop cannot be enabled on a runtime without locking.'
        );
      }
      const runtime = createHostRuntime(name);
      return {
        name: runtime.name,
        runtimeId: runtime.runtimeId,
      } as unknown as WorkletRuntime;
    },
    scheduleOnRuntime: (workletRuntime, worklet, _stack, resolve, reject) => {
      assertRuntime(workletRuntime.runtimeId, 'scheduleOnRuntime');
      scheduleUIJob(
        () => runSettled(worklet, [], resolve, reject),
        'scheduleOnRuntime'
      );
    },
    scheduleOnRuntimeWithId: (runtimeId, worklet, _stack, resolve, reject) => {
      assertRuntime(runtimeId, 'scheduleOnRuntimeWithId');
      scheduleUIJob(
        () => runSettled(worklet, [], resolve, reject),
        'scheduleOnRuntimeWithId'
      );
    },
    abortWorkletRuntime: (runtimeId) => {
      const runtime = hostRuntimes.get(runtimeId);
      if (runtime === undefined) {
        return false;
      }
      hostRuntimes.delete(runtimeId);
      return true;
    },
    runOnRuntimeSync: (workletRuntime, worklet) => {
      assertRuntime(workletRuntime.runtimeId, 'runOnRuntimeSync');
      return unpackCallable(worklet, 'runOnRuntimeSync')() as never;
    },
    runOnRuntimeSyncWithId: (runtimeId, worklet) => {
      assertRuntime(runtimeId, 'runOnRuntimeSyncWithId');
      return unpackCallable(worklet, 'runOnRuntimeSyncWithId')() as never;
    },
    handlePromise: (resolveOrReject, valueOrError) => {
      settlePromise(resolveOrReject, valueOrError);
    },
    reportFatalErrorOnJS: (message, stack, name) => {
      const error = new Error(message);
      error.name = name;
      error.stack = stack;
      console.error(error);
    },
    createSynchronizable: <TValue>(
      value: SerializableRef<TValue> | TValue,
      isFixed: boolean
    ) =>
      ({
        __serializableRef: true,
        __hostKind: 'self',
        __synchronizableRef: true,
        __hostSynchronizable: {
          value: unpack<unknown>(value),
          isFixed,
          locked: false,
          dirty: false,
        },
      }) as unknown as SynchronizableRef<TValue>,
    synchronizableGetDirty: (synchronizableRef) => {
      const state = synchronizableState(synchronizableRef);
      state.dirty = false;
      return state.value as never;
    },
    synchronizableGetBlocking: (synchronizableRef) =>
      synchronizableState(synchronizableRef).value as never,
    synchronizableSetBlocking: (synchronizableRef, value) => {
      const state = synchronizableState(synchronizableRef);
      const next = resolveNextValue(unpack<unknown>(value), state.value);
      if (state.isFixed && typeof next !== typeof state.value) {
        throw new Error(
          '[Worklets] A Synchronizable created with `fixedType` cannot change its type.'
        );
      }
      state.value = next;
      state.dirty = true;
    },
    synchronizableSetDirty: (synchronizableRef, value) => {
      const state = synchronizableState(synchronizableRef);
      state.value = value;
      state.dirty = true;
    },
    synchronizableLock: (synchronizableRef) => {
      synchronizableState(synchronizableRef).locked = true;
    },
    synchronizableUnlock: (synchronizableRef) => {
      synchronizableState(synchronizableRef).locked = false;
    },
    getStaticFeatureFlag: (name: string) => {
      const sources = getStaticFeatureFlagSources();
      if (name in sources) {
        return sources[name] as boolean;
      }
      if (name in staticFeatureFlagDefaults) {
        return staticFeatureFlagDefaults[
          name as keyof typeof staticFeatureFlagDefaults
        ];
      }
      return false;
    },
    setDynamicFeatureFlag: (name: string, value: boolean) => {
      dynamicFlags[name] = value;
    },
    isRuntimeAlive: (runtimeId) =>
      runtimeId === RuntimeKind.UI || hostRuntimes.has(runtimeId),
    getCurrentThreadId: () => {
      switch (getRuntimeKind()) {
        case RuntimeKind.UI:
          return 'com.facebook.react.runtime.UI';
        case RuntimeKind.Worker:
          return 'com.facebook.react.runtime.Worker';
        case RuntimeKind.ReactNative:
          return 'com.facebook.react.runtime.JavaScript';
      }
    },
    getUIRuntimeHolder: () => {
      uiRuntimeHolder ??= { runtimeId: RuntimeKind.UI };
      return uiRuntimeHolder;
    },
    getUISchedulerHolder: () => {
      uiSchedulerHolder ??= { runtimeId: RuntimeKind.UI, kind: 'scheduler' };
      return uiSchedulerHolder;
    },
    toggleSlowAnimationsOnUIRuntime: () => {
      // Slow animations are an Android-only native debugging aid.
      console.warn(
        '[Worklets] Toggling slow animations requires the native Android module.'
      );
      return false;
    },
  };
}
