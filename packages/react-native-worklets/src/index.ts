/**
 * `react-native-worklets` - the clean-room implementation of the 0.14.0 public
 * API.
 *
 * The package is one façade over two halves: this JavaScript layer, which
 * decides what to serialize, when to schedule and which runtime is which, and
 * the native core, which owns the runtimes, the serializer and the threads. The
 * pure-JS host fallback in `WorkletsModule/hostModule.ts` keeps every export
 * working - single-threaded - when no native module is installed.
 */
import { init } from './initializers/initializers';

init();

// Runtime detection & globals.
export {
  RuntimeKind,
  getRuntimeKind,
  isRNRuntime,
  isUIRuntime,
  isWorkerRuntime,
  isWorkletRuntime,
} from './runtimeKind';

// Threads & scheduling.
export {
  callMicrotasks,
  executeOnUIRuntimeSync,
  getCurrentThreadId,
  runOnJS,
  runOnRNSync,
  runOnUI,
  runOnUIAsync,
  runOnUISync,
  scheduleOnRN,
  scheduleOnUI,
} from './threads';

// Worklet Runtimes.
export {
  UIRuntimeId,
  abortWorkletRuntime,
  createWorkletRuntime,
  getUIRuntimeHolder,
  getUISchedulerHolder,
  runOnRuntime,
  runOnRuntimeAsync,
  runOnRuntimeAsyncWithId,
  runOnRuntimeSync,
  runOnRuntimeSyncWithId,
  scheduleOnRuntime,
  scheduleOnRuntimeWithId,
} from './runtimes';

// Serializables.
export {
  createSerializable,
  createSerializableArray,
  createSerializableArrayBuffer,
  createSerializableArrayBufferView,
  createSerializableBigInt,
  createSerializableBoolean,
  createSerializableError,
  createSerializableHostObject,
  createSerializableMap,
  createSerializableNull,
  createSerializableNumber,
  createSerializableObject,
  createSerializableRegExp,
  createSerializableRemoteFunction,
  createSerializableSet,
  createSerializableString,
  createSerializableUndefined,
  createSerializableWorklet,
  isSerializableRef,
  makeShareable,
  makeShareableCloneOnUIRecursive,
  makeShareableCloneRecursive,
  registerCustomSerializable,
} from './memory/serializable';

// The serializable mapping cache.
export {
  getSerializableMapping,
  hasSerializableMapping,
  removeSerializableMapping,
  serializableMappingCache,
  setSerializableMapping,
  shareableMappingCache,
} from './memory/serializableMappingCache';

// Shareables and Synchronizables.
export { createShareable, isShareable, isShareableRef } from './shareables';
export { createSynchronizable, isSynchronizable } from './synchronizable';

// Feature flags.
export {
  getDynamicFeatureFlag,
  getStaticFeatureFlag,
  setDynamicFeatureFlag,
} from './featureFlags';

// Diagnostics.
export { isBundleModeEnabled } from './debug/bundleMode';
export { toggleSlowAnimationsOnUIRuntime } from './debug/slowAnimations';

// Worklet detection.
export { isWorkletFunction } from './workletFunction';

// The Worklets module itself.
export { WorkletsModule } from './WorkletsModule';

export type {
  FixedSynchronizable,
  IWorkletsModule,
  MakeShareableClone,
  RegistrationData,
  SerializableRef,
  Shareable,
  ShareableConfig,
  ShareableGuest,
  ShareableGuestDecorator,
  ShareableGuestMeta,
  ShareableGuestProps,
  ShareableHost,
  ShareableHostDecorator,
  ShareableHostMeta,
  ShareableHostProps,
  ShareableRef,
  Synchronizable,
  SynchronizableConfig,
  SynchronizableRef,
  WorkletFunction,
  WorkletRuntime,
  WorkletsModuleProxy,
  WorkletStackDetails,
} from '@bench/worklets-api';
