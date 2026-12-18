/**
 * A Jest-friendly mock of `react-native-worklets`.
 *
 * Consumers such as `react-native-gesture-handler` point their Jest module
 * mapping for the package at `mock.js`, which re-exports this module.
 * Everything runs on the calling
 * thread: schedules run immediately, worklets are called directly, and a
 * serializable is a tagged wrapper around the value it stands for. Nothing here
 * touches the native module, so it works in any test environment.
 */
import type {
  FixedSynchronizable,
  SerializableRef,
  Shareable,
  ShareableConfig,
  Synchronizable,
  SynchronizableConfig,
  WorkletRuntime,
} from '@bench/worklets-api';
import type { WorkletRuntimeConfig } from '@bench/worklets-api/types/types.d.ts';

import { RuntimeKind } from './runtimeKind';

export { RuntimeKind };

/** The UI runtime id, as the real package reports it. */
export const UIRuntimeId = RuntimeKind.UI;

/** Every serializable the mock mints is a tagged wrapper around its value. */
function mockRef<TValue>(value: TValue): SerializableRef<TValue> {
  return {
    __serializableRef: true,
    __mockValue: value,
  } as unknown as SerializableRef<TValue>;
}

export function isSerializableRef<TValue = unknown>(
  value: unknown
): value is SerializableRef<TValue> {
  return (
    typeof value === 'object' &&
    value !== null &&
    (value as { __serializableRef?: unknown }).__serializableRef === true
  );
}

export const createSerializable: <TValue>(
  value: TValue
) => SerializableRef<TValue> = mockRef;
export const createSerializableArray = mockRef;
export const createSerializableObject = mockRef;
export const createSerializableMap = mockRef;
export const createSerializableSet = mockRef;
export const createSerializableError = mockRef;
export const createSerializableRegExp = mockRef;
export const createSerializableArrayBuffer = mockRef;
export const createSerializableArrayBufferView = mockRef;
export const createSerializableHostObject = mockRef;
export const createSerializableString = mockRef;
export const createSerializableNumber = mockRef;
export const createSerializableBoolean = mockRef;
export const createSerializableBigInt = mockRef;
export const createSerializableNull = (_value: null) => mockRef(null);
export const createSerializableUndefined = (_value: undefined) =>
  mockRef(undefined);
export const createSerializableWorklet = mockRef;
export const createSerializableRemoteFunction = mockRef;

export const makeShareableCloneRecursive = mockRef;
export const makeShareableCloneOnUIRecursive = mockRef;
export const makeShareable = <TValue>(value: TValue): TValue => value;

export function registerCustomSerializable(): void {
  // The mock does not serialize, so there is nothing to register.
}

const mockCache = new WeakMap<object, unknown>();

export const serializableMappingCache = {
  set(serializable: object, serializableRef?: SerializableRef) {
    mockCache.set(serializable, serializableRef);
  },
  get(serializable: object) {
    return mockCache.get(serializable);
  },
  delete(serializable: object) {
    return mockCache.delete(serializable);
  },
};

export const shareableMappingCache = serializableMappingCache;

export function getSerializableMapping(value: object) {
  return mockCache.get(value) as SerializableRef | undefined;
}

export function setSerializableMapping(value: object, mapping: unknown): void {
  mockCache.set(value, mapping);
}

export function hasSerializableMapping(value: object): boolean {
  return mockCache.has(value);
}

export function removeSerializableMapping(value: object): void {
  mockCache.delete(value);
}

export function getRuntimeKind(): RuntimeKind {
  return RuntimeKind.ReactNative;
}

export function isRNRuntime(): boolean {
  return true;
}

export function isUIRuntime(): boolean {
  return false;
}

export function isWorkerRuntime(): boolean {
  return false;
}

export function isWorkletRuntime(): boolean {
  return false;
}

export function isWorkletFunction<
  Args extends unknown[] = unknown[],
  ReturnValue = unknown,
>(value: unknown): value is ((...args: Args) => ReturnValue) & {
  __workletHash: number;
} {
  return typeof value === 'function' && '__workletHash' in value;
}

export function scheduleOnUI<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  worklet(...args);
}

export function runOnUI<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => void {
  return worklet;
}

export function runOnUISync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): ReturnValue {
  return worklet(...args);
}

export function executeOnUIRuntimeSync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => ReturnValue {
  return worklet;
}

export function runOnUIAsync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): Promise<ReturnValue> {
  try {
    return Promise.resolve(worklet(...args));
  } catch (error) {
    return Promise.reject(error);
  }
}

export function scheduleOnRN<Args extends unknown[], ReturnValue>(
  fun: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  fun(...args);
}

export function runOnJS<Args extends unknown[], ReturnValue>(
  fun: (...args: Args) => ReturnValue
): (...args: Args) => void {
  return fun;
}

export function runOnRNSync<Args extends unknown[], ReturnValue>(
  fun: (...args: Args) => ReturnValue,
  ...args: Args
): ReturnValue {
  return fun(...args);
}

export function callMicrotasks(): void {
  // Nothing is deferred in the mock.
}

export function getCurrentThreadId(): string {
  return 'com.facebook.react.runtime.JavaScript';
}

let nextRuntimeId = 100;

export function createWorkletRuntime(
  _configOrName?: WorkletRuntimeConfig | string,
  _initializer?: () => void
): WorkletRuntime {
  nextRuntimeId += 1;
  return {
    name: `mock-runtime-${nextRuntimeId}`,
    runtimeId: nextRuntimeId,
  } as WorkletRuntime;
}

export function scheduleOnRuntime<Args extends unknown[], ReturnValue>(
  _workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  worklet(...args);
}

export function scheduleOnRuntimeWithId<Args extends unknown[], ReturnValue>(
  _runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): void {
  worklet(...args);
}

export function runOnRuntime<Args extends unknown[], ReturnValue>(
  _workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => ReturnValue {
  return worklet;
}

export function runOnRuntimeSync<Args extends unknown[], ReturnValue>(
  _workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): ReturnValue {
  return worklet(...args);
}

export function runOnRuntimeSyncWithId<Args extends unknown[], ReturnValue>(
  _runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): ReturnValue {
  return worklet(...args);
}

export function runOnRuntimeAsync<Args extends unknown[], ReturnValue>(
  _workletRuntime: WorkletRuntime,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): Promise<ReturnValue> {
  return runOnUIAsync(worklet, ...args);
}

export function runOnRuntimeAsyncWithId<Args extends unknown[], ReturnValue>(
  _runtimeId: number,
  worklet: (...args: Args) => ReturnValue,
  ...args: Args
): Promise<ReturnValue> {
  return runOnUIAsync(worklet, ...args);
}

const uiRuntimeHolder = {};
const uiSchedulerHolder = {};

export function getUIRuntimeHolder(): object {
  return uiRuntimeHolder;
}

export function getUISchedulerHolder(): object {
  return uiSchedulerHolder;
}

export function abortWorkletRuntime(_runtimeId: number): boolean {
  return true;
}

export function createShareable<
  TValue = unknown,
  THostDecorated = unknown,
  TGuestDecorated = unknown,
>(
  _hostRuntimeId: number,
  initial: TValue,
  _config?: ShareableConfig<TValue, THostDecorated, TGuestDecorated>
): Shareable<TValue, THostDecorated, TGuestDecorated> {
  let value = initial;
  return {
    __shareableRef: true,
    isHost: true,
    value,
    getSync: () => value,
    getAsync: () => Promise.resolve(value),
    setSync: (next: TValue) => {
      value = typeof next === 'function' ? (next as (prev: TValue) => TValue)(value) : next;
    },
    setAsync: (next: TValue) => {
      value = typeof next === 'function' ? (next as (prev: TValue) => TValue)(value) : next;
    },
  } as unknown as Shareable<TValue, THostDecorated, TGuestDecorated>;
}

export function isShareable(value: unknown): boolean {
  return (
    typeof value === 'object' &&
    value !== null &&
    (value as { __shareableRef?: unknown }).__shareableRef === true
  );
}

export const isShareableRef: typeof isSerializableRef = isSerializableRef;

export function createSynchronizable<TValue = unknown>(
  initialValue: TValue,
  _config?: SynchronizableConfig
): Synchronizable<TValue> {
  let value = initialValue;
  const synchronizable = {
    __serializableRef: true,
    __synchronizableRef: true,
    getDirty: () => value,
    getBlocking: () => value,
    setBlocking: (next: TValue) => {
      value =
        typeof next === 'function'
          ? (next as (prev: TValue) => TValue)(value)
          : next;
    },
    setDirty: (next: TValue) => {
      value = next;
    },
    lock: () => undefined,
    unlock: () => undefined,
  };
  return synchronizable as unknown as Synchronizable<TValue> &
    FixedSynchronizable<number | boolean>;
}

export function isSynchronizable<TValue>(
  value: unknown
): value is Synchronizable<TValue> {
  return (
    typeof value === 'object' &&
    value !== null &&
    (value as { __synchronizableRef?: unknown }).__synchronizableRef === true
  );
}

const staticFlags: Record<string, boolean> = {
  RUNTIME_TEST_FLAG: false,
  IOS_DYNAMIC_FRAMERATE_ENABLED: true,
  ENABLE_CROSS_RUNTIME_STACK_TRACES: true,
};

const dynamicFlags: Record<string, boolean> = { EXAMPLE_DYNAMIC_FLAG: false };

export function getStaticFeatureFlag(
  name: 'RUNTIME_TEST_FLAG' | 'IOS_DYNAMIC_FRAMERATE_ENABLED' | 'ENABLE_CROSS_RUNTIME_STACK_TRACES'
): boolean {
  return staticFlags[name] ?? false;
}

export function setDynamicFeatureFlag(
  name: 'EXAMPLE_DYNAMIC_FLAG',
  value: boolean
): void {
  dynamicFlags[name] = value;
}

export function getDynamicFeatureFlag(
  name: 'EXAMPLE_DYNAMIC_FLAG'
): boolean {
  return dynamicFlags[name] ?? false;
}

export function isBundleModeEnabled(): boolean {
  return false;
}

export function toggleSlowAnimationsOnUIRuntime(): boolean {
  return false;
}

/**
 * No native module exists in the mock, so every method access fails loudly
 * instead of silently returning `undefined`.
 */
export const WorkletsModule = new Proxy(
  {},
  {
    get(_target, property) {
      throw new Error(
        `[react-native-worklets] WorkletsModule.${String(property)} is not available in the mock.`
      );
    },
  }
) as unknown as import('@bench/worklets-api').IWorkletsModule;
