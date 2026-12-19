/**
 * Synchronizables: values whose reads and writes are synchronized across
 * runtimes.
 *
 * The value itself lives natively; this module only decorates the handle with
 * the accessors of the published type, so that a Synchronizable can be read and
 * written from any runtime that received it.
 */
import type {
  FixedSynchronizable,
  Synchronizable,
  SynchronizableConfig,
  SynchronizableRef,
} from '@bench/worklets-api';

import { WorkletsModule } from './WorkletsModule';

/** Creates a Synchronizable holding the given initial value. */
export function createSynchronizable<TValue extends number | boolean>(
  initialValue: TValue,
  config: SynchronizableConfig & { fixedType: true }
): FixedSynchronizable<TValue extends boolean ? boolean : number>;
/** Creates a Synchronizable holding the given initial value. */
export function createSynchronizable<TValue extends number | boolean>(
  initialValue: TValue,
  config: SynchronizableConfig
): Synchronizable<TValue> | FixedSynchronizable<TValue>;
/** Creates a Synchronizable holding the given initial value. */
export function createSynchronizable<TValue = unknown>(
  initialValue: TValue,
  config?: SynchronizableConfig
): Synchronizable<TValue>;
export function createSynchronizable<TValue = unknown>(
  initialValue: TValue,
  config: SynchronizableConfig = {}
): Synchronizable<TValue> {
  const isFixed = config.fixedType === true;
  const syncRef = WorkletsModule.createSynchronizable(
    initialValue,
    isFixed
  ) as SynchronizableRef<TValue>;
  return decorateSynchronizable(syncRef, isFixed);
}

/** Whether a value is a Synchronizable. */
export function isSynchronizable<TValue>(
  value: unknown
): value is Synchronizable<TValue> {
  'worklet';
  return (
    typeof value === 'object' &&
    value !== null &&
    (value as { __synchronizableRef?: unknown }).__synchronizableRef === true
  );
}

/** The accessors this module adds to a native Synchronizable handle. */
interface SynchronizableAccessors<TValue> {
  __synchronizableRef: true;
  getDirty(): TValue;
  getBlocking(): TValue;
  setBlocking(value: TValue | ((prev: TValue) => TValue)): void;
  lock(): void;
  unlock(): void;
  setDirty?(value: number | boolean): void;
}

/**
 * Adds the accessors of the published type to a Synchronizable handle.
 *
 * The handle stays a serializable: every accessor delegates to the native
 * module, which owns the value and the lock that guards it.
 */
function decorateSynchronizable<TValue>(
  syncRef: SynchronizableRef<TValue>,
  isFixed: boolean
): Synchronizable<TValue> {
  const handle = syncRef as unknown as SynchronizableAccessors<TValue>;
  handle.__synchronizableRef = true;
  handle.getDirty = () =>
    WorkletsModule.synchronizableGetDirty<TValue>(syncRef);
  handle.getBlocking = () =>
    WorkletsModule.synchronizableGetBlocking<TValue>(syncRef);
  handle.setBlocking = (value) => {
    if (typeof value === 'function') {
      WorkletsModule.synchronizableLock(syncRef);
      try {
        const prev = WorkletsModule.synchronizableGetBlocking<TValue>(syncRef);
        const next = (value as (prev: TValue) => TValue)(prev);
        WorkletsModule.synchronizableSetBlocking<TValue>(syncRef, next);
      } finally {
        WorkletsModule.synchronizableUnlock(syncRef);
      }
      return;
    }
    WorkletsModule.synchronizableSetBlocking<TValue>(syncRef, value as TValue);
  };
  handle.lock = () => {
    WorkletsModule.synchronizableLock(syncRef);
  };
  handle.unlock = () => {
    WorkletsModule.synchronizableUnlock(syncRef);
  };
  if (isFixed) {
    handle.setDirty = (value) => {
      WorkletsModule.synchronizableSetDirty(
        syncRef as SynchronizableRef<number | boolean>,
        value
      );
    };
  }
  return handle as unknown as Synchronizable<TValue>;
}
