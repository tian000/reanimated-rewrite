/**
 * Shareables: one value with one owning Worklet Runtime.
 *
 * A Shareable is a {@link ShareableHost} on the runtime that hosts it and a
 * {@link ShareableGuest} - synchronous and asynchronous accessors, never the
 * value itself - everywhere else. Both representations are worklets-friendly,
 * which is why the decorators are serialized before they are handed over.
 */
import type {
  SerializableRef,
  Shareable,
  ShareableConfig,
} from '@bench/worklets-api';

import {
  createSerializable,
  isSerializableRef,
} from './memory/serializable';
import { WorkletsModule } from './WorkletsModule';

/**
 * The native contract marks an absent decorator by an absent argument; the
 * published signature types both decorators as required serializables.
 */
const kNoDecorator = undefined as unknown as SerializableRef<unknown>;

/** Creates a Shareable hosted on the Worklet Runtime with the given id. */
export function createShareable<
  TValue = unknown,
  THostDecorated = unknown,
  TGuestDecorated = unknown,
>(
  hostRuntimeId: number,
  initial: TValue,
  config?: ShareableConfig<TValue, THostDecorated, TGuestDecorated>
): Shareable<TValue, THostDecorated, TGuestDecorated> {
  const hostDecorator = config?.hostDecorator;
  const guestDecorator = config?.guestDecorator;
  const shareable = WorkletsModule.createShareable<TValue>(
    hostRuntimeId,
    // The value lives on the host runtime for as long as the Shareable does, so
    // it must outlive the call that created it.
    createSerializable(initial, true),
    config?.initSynchronously ?? false,
    hostDecorator === undefined
      ? kNoDecorator
      : createSerializable(hostDecorator as object),
    guestDecorator === undefined
      ? kNoDecorator
      : createSerializable(guestDecorator as object)
  );
  return shareable as unknown as Shareable<TValue, THostDecorated, TGuestDecorated>;
}

/** Whether a value is a Shareable, host or guest side. */
export function isShareable<
  TValue = unknown,
  THostDecorated = unknown,
  TGuestDecorated = unknown,
>(
  value: unknown
): value is Shareable<TValue, THostDecorated, TGuestDecorated> {
  'worklet';
  return (
    typeof value === 'object' &&
    value !== null &&
    (value as { __shareableRef?: unknown }).__shareableRef === true
  );
}

/** @deprecated Use `isSerializableRef` instead. */
export const isShareableRef: typeof isSerializableRef = isSerializableRef;
