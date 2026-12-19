/**
 * The WeakMap cache that gives a value one stable serializable.
 *
 * Every entry is one of five things:
 *
 * - a serializable ref: the cache owns the clone, so the value is serialized
 *   once and every later call returns the very same ref;
 * - `serializableMappingFlag`: the value *is* the clone (a serializable that was
 *   handed to `setSerializableMapping`, or a clone this module minted);
 * - a `WeakRef` to the clone: the value is a JavaScript function, so the cache
 *   must not keep its clone - and through it the function - alive;
 * - an opaque marker from `makeWeakSerializableRef`: the clone's subtree holds
 *   a JavaScript function, which the clone keeps alive through a remote
 *   function, so the cache must not own the clone either;
 * - `remoteFunctionBearingFlag`: a clone whose subtree holds a JavaScript
 *   function. Every such clone owns a remote function that keeps that function
 *   alive as a root the JavaScript collector cannot trace through, so owning
 *   the clone would close a cycle no collection can break.
 *
 * A marker remembers the last clone it stood for through a `WeakRef`, so a hit
 * costs no call to native while something else keeps the clone alive.
 */
import type { SerializableRef } from '@bench/worklets-api';

import { getWeakRefConstructor } from '../globals';
import { WorkletsModule } from '../WorkletsModule/NativeWorklets';

/** A value maps to itself: it already is the serializable. */
export const serializableMappingFlag: unique symbol = Symbol(
  'worklets.serializableMappingFlag'
);

/** A clone whose subtree holds a JavaScript function. */
export const remoteFunctionBearingFlag: unique symbol = Symbol(
  'worklets.remoteFunctionBearingFlag'
);

/** Everything the cache can hold for a key. */
export type MappingEntry = symbol | object;

/** The entries as they are stored, keyed by the value they belong to. */
export const serializableMappingEntries = new WeakMap<object, MappingEntry>();

/** marker -> the last clone it stood for, without owning that clone. */
const markerClones = new WeakMap<object, WeakRef<object>>();

/** Remembers which clone a marker stands for, when the engine has `WeakRef`. */
export function rememberMarkerClone(marker: object, clone: object): void {
  const WeakRefConstructor = getWeakRefConstructor();
  if (WeakRefConstructor === undefined) {
    return;
  }
  markerClones.set(marker, new WeakRefConstructor(clone));
}

/** The clone a marker stood for, if it is still alive. */
function readMarkerClone(marker: object): object | undefined {
  return markerClones.get(marker)?.deref();
}

/**
 * The clone a marker stands for, or `undefined` once it was released.
 *
 * A live clone owns its native serializable, so it answers without a call to
 * native; otherwise native is asked for a fresh reference, which is recorded.
 */
export function derefMarker(
  marker: object
): SerializableRef<unknown> | undefined {
  const remembered = readMarkerClone(marker);
  if (remembered !== undefined) {
    return remembered as SerializableRef<unknown>;
  }
  const revived = WorkletsModule.derefWeakSerializableRef(marker);
  if (revived === undefined) {
    return undefined;
  }
  serializableMappingEntries.set(revived, remoteFunctionBearingFlag);
  rememberMarkerClone(marker, revived);
  return revived;
}

/** Whether an entry is a `WeakRef` to a clone. */
export function isWeakRefEntry(entry: MappingEntry): entry is WeakRef<object> {
  const WeakRefConstructor = getWeakRefConstructor();
  return WeakRefConstructor !== undefined && entry instanceof WeakRefConstructor;
}

/**
 * The mapping cache as the deprecated public API exposes it.
 *
 * `set(value)` records that the value is already a serializable; `set(value,
 * ref)` records an explicit clone.
 */
export const serializableMappingCache: {
  set(serializable: object, serializableRef?: SerializableRef): void;
  get(
    serializable: object
  ): SerializableRef | WeakRef<SerializableRef> | object | symbol | undefined;
  delete(serializable: object): boolean;
} = {
  set(serializable, serializableRef) {
    if (serializableRef === undefined) {
      serializableMappingEntries.set(serializable, serializableMappingFlag);
      return;
    }
    serializableMappingEntries.set(serializable, serializableRef);
  },
  get(serializable) {
    return serializableMappingEntries.get(serializable) as
      | SerializableRef
      | WeakRef<SerializableRef>
      | object
      | symbol
      | undefined;
  },
  delete(serializable) {
    return serializableMappingEntries.delete(serializable);
  },
};

/** @deprecated Use `serializableMappingCache`. */
export const shareableMappingCache: typeof serializableMappingCache =
  serializableMappingCache;

/** The serializable mapped to a value, or `undefined` when there is none. */
export function getSerializableMapping(
  value: object
): SerializableRef | undefined {
  const entry = serializableMappingEntries.get(value);
  if (entry === undefined) {
    return undefined;
  }
  if (typeof entry === 'symbol') {
    return value as SerializableRef;
  }
  if (isWeakRefEntry(entry)) {
    return entry.deref() as SerializableRef | undefined;
  }
  if (isSerializableEntry(entry)) {
    return entry;
  }
  return derefMarker(entry);
}

let createSerializableHook: ((value: unknown) => SerializableRef<unknown>) | undefined;

export function registerCreateSerializableHook(
  fn: (value: unknown) => SerializableRef<unknown>
): void {
  createSerializableHook = fn;
}

/** Records the serializable of a value. */
export function setSerializableMapping(
  value: object,
  mapping: unknown
): void {
  if (mapping === undefined) {
    serializableMappingEntries.set(value, serializableMappingFlag);
    return;
  }
  if (
    typeof mapping === 'object' &&
    mapping !== null &&
    isSerializableEntry(mapping)
  ) {
    serializableMappingEntries.set(value, mapping);
    return;
  }
  if (createSerializableHook !== undefined) {
    const ref = createSerializableHook(mapping);
    serializableMappingEntries.set(value, ref);
    return;
  }
  serializableMappingEntries.set(value, mapping as unknown as object);
}

/** Whether a value has a serializable. */
export function hasSerializableMapping(value: object): boolean {
  return serializableMappingEntries.get(value) !== undefined;
}

/** Forgets the serializable of a value (preserving a SerializableRef's self-mapping). */
export function removeSerializableMapping(value: object): void {
  if (isSerializableEntry(value)) {
    return;
  }
  serializableMappingEntries.delete(value);
}

/** Whether an object is a serializable ref rather than a cache marker. */
export function isSerializableEntry(
  entry: object
): entry is SerializableRef<unknown> {
  return (entry as { __serializableRef?: unknown }).__serializableRef === true;
}
