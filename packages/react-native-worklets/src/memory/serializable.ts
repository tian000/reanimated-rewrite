/**
 * Clean-room serializer for values that cross a runtime boundary.
 *
 * A serializable is an opaque reference minted by the native module; this
 * module decides *what* to serialize and *how*, keeps one clone per value in
 * `serializableMappingCache`, and reports what cannot be serialized.
 *
 * Three rules shape the implementation:
 *
 * 1. **One clone per value.** A repeated value, including a shared child of two
 *    containers, is cloned once and reused, so the receiving runtime sees the
 *    same sharing the sender had.
 * 2. **The cache never owns a clone that owns a JavaScript function.** Such a
 *    clone holds a remote function, and a function whose closure reaches the
 *    cache key would form a cycle no collector can break. Those clones are
 *    cached through a non-owning marker (see `serializableMappingCache`).
 * 3. **A failed traversal leaves nothing behind.** Every piece of traversal
 *    state is unwound with `try`/`finally`, so a cyclic value that throws does
 *    not corrupt the next call.
 */
import type {
  RegistrationData,
  SerializableRef,
  WorkletFunction,
  WorkletStackDetails,
} from '@bench/worklets-api';
// `FlatSerializableRef` is declared in the pinned types but not re-exported from
// their index, so it is imported from the module that declares it.
import type { FlatSerializableRef } from '@bench/worklets-api/types/memory/types.d.ts';

import { registerWorkletStackDetails } from '../debug/errors';
import {
  getCustomSerializationRegistry,
  getWeakRefConstructor,
  isDevEnabled,
  type CustomSerializationEntry,
} from '../globals';
import { WorkletsModule } from '../WorkletsModule/NativeWorklets';
import { workletCallable } from '../WorkletsModule/hostCallable';
import { hasWorkletHash } from '../workletFunction';
import {
  derefMarker,
  isSerializableEntry,
  isWeakRefEntry,
  registerCreateSerializableHook,
  remoteFunctionBearingFlag,
  rememberMarkerClone,
  serializableMappingEntries,
  serializableMappingFlag,
  type MappingEntry,
} from './serializableMappingCache';

/** How deep a value may nest before serialization is refused. */
const kMaxSerializeDepth = 100;

/** How many worklet hashes may be tracked for stack details. */
const kMaxRegisteredWorkletHashes = 8192;

/**
 * A property probe no ordinary object answers.
 *
 * A JSI HostObject - and any proxy with a `has` trap - answers every `in`
 * check, which is exactly how a host object is told apart from a plain one.
 */
const kHostObjectProbe: unique symbol = Symbol('worklets.hostObjectProbe');

/** The worklet properties that are handled separately from the closure. */
const kWorkletManagedKeys: ReadonlySet<string> = new Set([
  '__closure',
  '__initData',
  '__stackDetails',
]);

/** The values currently being traversed, for cycle detection. */
const activeValues: object[] = [];

/** The property path to the value currently being traversed, for warnings. */
const warningPath: string[] = [];

/** Worklet hashes whose stack details were already registered. */
const registeredWorkletHashes = new Set<number>();

/** A clone, plus what is known about the JavaScript functions it holds. */
interface Clone {
  readonly ref: SerializableRef<unknown>;
  /** `undefined` when it costs a cache read to find out. */
  readonly holds: boolean | undefined;
}

interface WorkletProperties {
  __closure?: unknown;
  __workletHash: number;
  __initData?: unknown;
  __stackDetails?: WorkletStackDetails;
}

interface CustomSerializableMatch {
  readonly entry: CustomSerializationEntry;
  readonly index: number;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

/** Whether a value is a serializable reference. */
export function isSerializableRef<TValue = unknown>(
  value: unknown
): value is SerializableRef<TValue> {
  return (
    value !== null &&
    (typeof value === 'object' || typeof value === 'function') &&
    (value as { __serializableRef?: unknown }).__serializableRef === true
  );
}

/** Serializes a value; the returned ref can cross a runtime boundary. */
export function createSerializable<TValue>(
  value: TValue,
  shouldPersistRemote = false,
  depth = 0
): SerializableRef<TValue> {
  return clone(value, shouldPersistRemote, depth).ref as SerializableRef<TValue>;
}

registerCreateSerializableHook((value) => createSerializable(value, false));

/** Serializes an array. */
export function createSerializableArray<TValue extends unknown[]>(
  value: TValue
): SerializableRef<TValue> {
  return createSerializable(value);
}

/** Serializes an object. */
export function createSerializableObject<TValue extends object>(
  value: TValue
): SerializableRef<TValue> {
  return createSerializable(value);
}

/** Serializes a `Map`. */
export function createSerializableMap<TKey, TValue>(
  value: Map<TKey, TValue>
): SerializableRef<Map<TKey, TValue>> {
  return createSerializable(value);
}

/** Serializes a `Set`. */
export function createSerializableSet<TValue>(
  value: Set<TValue>
): SerializableRef<Set<TValue>> {
  return createSerializable(value);
}

/** Serializes an `Error`. */
export function createSerializableError<TValue extends Error>(
  value: TValue
): SerializableRef<TValue> {
  return createSerializable(value);
}

/** Serializes a `RegExp`. */
export function createSerializableRegExp(value: RegExp): SerializableRef<RegExp> {
  return createSerializable(value);
}

/** Serializes an `ArrayBuffer`. */
export function createSerializableArrayBuffer(
  value: ArrayBuffer
): SerializableRef<ArrayBuffer> {
  return createSerializable(value);
}

/** Serializes an `ArrayBuffer` view. */
export function createSerializableArrayBufferView<TValue extends ArrayBufferView>(
  value: TValue
): SerializableRef<TValue> {
  return createSerializable(value);
}

/** Serializes an object as an opaque host object. */
export function createSerializableHostObject<TValue extends object>(
  value: TValue
): SerializableRef<TValue> {
  return WorkletsModule.createSerializableHostObject(value);
}

/** Serializes a string. */
export function createSerializableString(
  value: string
): SerializableRef<string> {
  return WorkletsModule.createSerializableString(value);
}

/** Serializes a number. */
export function createSerializableNumber(
  value: number
): SerializableRef<number> {
  return WorkletsModule.createSerializableNumber(value);
}

/** Serializes a boolean. */
export function createSerializableBoolean(
  value: boolean
): SerializableRef<boolean> {
  return WorkletsModule.createSerializableBoolean(value);
}

/** Serializes a bigint. */
export function createSerializableBigInt(
  value: bigint
): SerializableRef<bigint> {
  return WorkletsModule.createSerializableBigInt(value);
}

/** Serializes `null`. */
export function createSerializableNull(_value: null): SerializableRef<null> {
  return WorkletsModule.createSerializableNull();
}

/** Serializes `undefined`. */
export function createSerializableUndefined(
  _value: undefined
): SerializableRef<undefined> {
  return WorkletsModule.createSerializableUndefined();
}

/** Serializes a worklet with its closure. */
export function createSerializableWorklet<
  TValue extends (...args: never[]) => unknown,
>(value: TValue): SerializableRef<TValue> {
  return cloneWorklet(value as unknown as WorkletFunction, false, 0)
    .ref as unknown as SerializableRef<TValue>;
}

/** Serializes a JavaScript function as a remote function. */
export function createSerializableRemoteFunction<
  TValue extends (...args: never[]) => unknown,
>(value: TValue): SerializableRef<TValue> {
  return cloneFunction(value as unknown as Function, false, 0)
    .ref as unknown as SerializableRef<TValue>;
}

/**
 * @deprecated Use `createSerializable` instead.
 *
 *   Serializes a value recursively.
 */
export function makeShareableCloneRecursive<TValue>(
  value: TValue,
  shouldPersistRemote = false,
  depth = 0
): SerializableRef<TValue> {
  return createSerializable(value, shouldPersistRemote, depth);
}

/**
 * @deprecated No shared memory is created any more; the value is only
 *   registered as a serializable so that repeated serialization reuses one
 *   clone.
 */
export function makeShareable<TValue>(value: TValue): TValue {
  clone(value, false, 0);
  return value;
}

/**
 * @deprecated This function is no longer supported.
 *
 *   Serializes a value recursively for the UI runtime.
 */
export function makeShareableCloneOnUIRecursive<TValue>(
  value: TValue
): FlatSerializableRef<TValue> {
  return clone(value, false, 0).ref as unknown as FlatSerializableRef<TValue>;
}

/**
 * Registers a custom serializable.
 *
 * The registry is a plain list on the global object so that a library can
 * register before this package loads and so that the native side reads the very
 * same list; `typeId` is the registration's position in it.
 */
export function registerCustomSerializable<
  TValue extends object,
  TPacked extends object,
>(registrationData: RegistrationData<TValue, TPacked>): void {
  const registry = getCustomSerializationRegistry();
  const existingIndex = registry.findIndex(
    (entry) => entry.name === registrationData.name
  );
  if (existingIndex !== -1) {
    if (isDevEnabled()) {
      console.warn(
        `[Worklets] A Custom Serializable named \`${registrationData.name}\` is already registered.`
      );
    }
    return;
  }
  registry.push(registrationData as unknown as CustomSerializationEntry);
  const typeId = registry.length - 1;
  if (typeof WorkletsModule.registerCustomSerializable === 'function') {
    WorkletsModule.registerCustomSerializable(
      createSerializable(registrationData.determine),
      createSerializable(registrationData.pack),
      createSerializable(registrationData.unpack),
      typeId
    );
  }
}

// ---------------------------------------------------------------------------
// Traversal
// ---------------------------------------------------------------------------

function clone(
  value: unknown,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  if (depth > kMaxSerializeDepth) {
    throw new Error(
      `[Worklets] Cannot serialize a value nested deeper than ${kMaxSerializeDepth} levels.`
    );
  }
  if (isSerializableRef(value)) {
    return cloneReference(value);
  }
  if (typeof value === 'object') {
    if (value === null) {
      return leaf(WorkletsModule.createSerializableNull());
    }
    return cloneObject(value, shouldPersistRemote, depth);
  }
  if (typeof value === 'function') {
    return hasWorkletHash(value)
      ? cloneWorklet(value, shouldPersistRemote, depth)
      : cloneFunction(value, shouldPersistRemote, depth);
  }
  return clonePrimitive(value);
}

function leaf(ref: SerializableRef<unknown>): Clone {
  return { ref, holds: false };
}

function isObjectLike(value: unknown): value is object {
  return (
    (typeof value === 'object' && value !== null) || typeof value === 'function'
  );
}

function clonePrimitive(value: unknown): Clone {
  if (value === undefined) {
    return leaf(WorkletsModule.createSerializableUndefined());
  }
  if (typeof value === 'boolean') {
    return leaf(WorkletsModule.createSerializableBoolean(value));
  }
  if (typeof value === 'number') {
    return leaf(WorkletsModule.createSerializableNumber(value));
  }
  if (typeof value === 'bigint') {
    return leaf(WorkletsModule.createSerializableBigInt(value));
  }
  if (typeof value === 'string') {
    return leaf(WorkletsModule.createSerializableString(value));
  }
  if (typeof value === 'symbol') {
    return leaf(WorkletsModule.createSerializableString(value.toString()));
  }
  return cloneUnsupported(value);
}

/**
 * A value that is already a serializable.
 *
 * The clone's own entry says whether it holds a JavaScript function; a
 * reference this runtime did not mint says so through `__remoteFunction`.
 */
function cloneReference(ref: SerializableRef<unknown>): Clone {
  const entry = serializableMappingEntries.get(ref);
  if (typeof entry === 'symbol') {
    return { ref, holds: entry === remoteFunctionBearingFlag };
  }
  if (entry !== undefined) {
    return { ref, holds: false };
  }
  const holds = isRemoteFunction(ref);
  serializableMappingEntries.set(
    ref,
    holds ? remoteFunctionBearingFlag : serializableMappingFlag
  );
  return { ref, holds };
}

function cloneObject(
  value: object,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const entry = serializableMappingEntries.get(value);
  if (entry !== undefined) {
    const hit = readEntry(entry, value);
    if (hit !== undefined) {
      return hit;
    }
  }
  enterValue(value);
  try {
    const created = cloneObjectUncached(value, shouldPersistRemote, depth);
    recordEntry(value, created, shouldPersistRemote);
    return created;
  } finally {
    leaveValue();
  }
}

function tryCreateSerializableNative(
  value: object,
  shouldPersistRemote: boolean,
  depth: number
): Clone | undefined {
  if (depth !== 0) {
    return undefined;
  }
  const nativeFn = (
    WorkletsModule as unknown as {
      createSerializableNative?: (
        val: unknown,
        persist: boolean
      ) => SerializableRef<unknown> | undefined;
    }
  ).createSerializableNative;
  if (typeof nativeFn !== 'function') {
    return undefined;
  }
  const ref = nativeFn(value, shouldPersistRemote);
  if (ref === undefined) {
    return undefined;
  }
  return { ref, holds: false };
}

function cloneObjectUncached(
  value: object,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  if (Array.isArray(value)) {
    const fast = tryCreateSerializableNative(value, shouldPersistRemote, depth);
    if (fast !== undefined) {
      return fast;
    }
    return cloneArrayElements(value, shouldPersistRemote, depth);
  }
  if (value instanceof Map) {
    const fast = tryCreateSerializableNative(value, shouldPersistRemote, depth);
    if (fast !== undefined) {
      return fast;
    }
    return cloneMapEntries(value, shouldPersistRemote, depth);
  }
  if (value instanceof Set) {
    const fast = tryCreateSerializableNative(value, shouldPersistRemote, depth);
    if (fast !== undefined) {
      return fast;
    }
    return cloneSetElements(value, shouldPersistRemote, depth);
  }
  if (value instanceof RegExp) {
    return leaf(
      WorkletsModule.createSerializableRegExp(value.source, value.flags)
    );
  }
  if (value instanceof ArrayBuffer) {
    return leaf(WorkletsModule.createSerializableArrayBuffer(value));
  }
  if (ArrayBuffer.isView(value)) {
    return leaf(cloneArrayBufferView(value));
  }
  if (value instanceof Error) {
    return leaf(
      WorkletsModule.createSerializableError(
        value.name,
        value.message,
        value.stack
      )
    );
  }
  const prototype = Object.getPrototypeOf(value) as object | null;
  if (prototype !== Object.prototype) {
    if (prototype !== null && answersHostObjectProbe(prototype)) {
      return cloneTurboModuleLike(value, prototype, shouldPersistRemote, depth);
    }
    const custom = findCustomSerializable(value);
    if (custom !== undefined) {
      return cloneCustomSerializable(custom, value, shouldPersistRemote, depth);
    }
  }
  if (answersHostObjectProbe(value)) {
    return leaf(WorkletsModule.createSerializableHostObject(value));
  }
  if (prototype === null || prototype === Object.prototype) {
    if (
      isRemoteFunction(value) &&
      typeof (value as { __remoteFunctionId?: unknown }).__remoteFunctionId ===
        'number' &&
      typeof (value as { __remoteRuntimeId?: unknown }).__remoteRuntimeId ===
        'number'
    ) {
      return {
        ref: WorkletsModule.createSerializableObject(
          value,
          shouldPersistRemote,
          value
        ),
        holds: true,
      };
    }
    const fast = tryCreateSerializableNative(value, shouldPersistRemote, depth);
    if (fast !== undefined) {
      return fast;
    }
    return clonePlainObject(value, shouldPersistRemote, depth);
  }
  return cloneUnsupported(value);
}

function cloneArrayBufferView(view: ArrayBufferView): SerializableRef<unknown> {
  const typeName = (view as { constructor: { name: string } }).constructor.name;
  const elementLength = (view as { length?: unknown }).length;
  const length =
    typeof elementLength === 'number' ? elementLength : view.byteLength;
  return WorkletsModule.createSerializableArrayBufferView(
    typeName,
    view.buffer as ArrayBuffer,
    view.byteOffset,
    length
  );
}

/** The serialized properties of an object, and what they hold. */
interface ClonedProps {
  readonly props: Record<string, unknown>;
  readonly holds: boolean;
}

/**
 * Serializes the own enumerable properties of an object.
 *
 * The properties object has no prototype, so a `__proto__` key stays an own
 * property the way `JSON.parse` produced it instead of rewriting the prototype.
 */
function cloneObjectProps(
  value: object,
  shouldPersistRemote: boolean,
  depth: number
): ClonedProps {
  const source = value as Record<string, unknown>;
  const props: Record<string, unknown> = Object.create(null);
  let holds = false;
  for (const key of Object.keys(source)) {
    pushPath(`["${key}"]`);
    try {
      const child = clone(source[key], shouldPersistRemote, depth + 1);
      props[key] = child.ref;
      holds = holds || bearsRemoteFunction(child);
    } finally {
      popPath();
    }
  }
  return { props, holds };
}

function clonePlainObject(
  value: object,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const { props, holds } = cloneObjectProps(value, shouldPersistRemote, depth);
  return {
    ref: WorkletsModule.createSerializableObject(
      props,
      shouldPersistRemote,
      value
    ),
    holds,
  };
}

function cloneTurboModuleLike(
  value: object,
  prototype: object,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const { props, holds } = cloneObjectProps(value, shouldPersistRemote, depth);
  return {
    ref: WorkletsModule.createSerializableTurboModuleLike(props, prototype),
    holds,
  };
}

function cloneArrayElements(
  value: unknown[],
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const elements = new Array<unknown>(value.length);
  let holds = false;
  for (let index = 0; index < value.length; index += 1) {
    pushPath(`[${index}]`);
    try {
      const child = clone(value[index], shouldPersistRemote, depth + 1);
      elements[index] = child.ref;
      holds = holds || bearsRemoteFunction(child);
    } finally {
      popPath();
    }
  }
  return {
    ref: WorkletsModule.createSerializableArray(elements, shouldPersistRemote),
    holds,
  };
}

function cloneMapEntries(
  value: Map<unknown, unknown>,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const keys: unknown[] = [];
  const values: unknown[] = [];
  let holds = false;
  let index = 0;
  for (const [key, entryValue] of value) {
    pushPath(`.keys()[${index}]`);
    try {
      const keyClone = clone(key, shouldPersistRemote, depth + 1);
      keys.push(keyClone.ref);
      holds = holds || bearsRemoteFunction(keyClone);
    } finally {
      popPath();
    }
    pushPath(`.values()[${index}]`);
    try {
      const valueClone = clone(entryValue, shouldPersistRemote, depth + 1);
      values.push(valueClone.ref);
      holds = holds || bearsRemoteFunction(valueClone);
    } finally {
      popPath();
    }
    index += 1;
  }
  return {
    ref: WorkletsModule.createSerializableMap(keys, values),
    holds,
  };
}

function cloneSetElements(
  value: Set<unknown>,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const elements: unknown[] = [];
  let holds = false;
  let index = 0;
  for (const element of value) {
    pushPath(`.values()[${index}]`);
    try {
      const child = clone(element, shouldPersistRemote, depth + 1);
      elements.push(child.ref);
      holds = holds || bearsRemoteFunction(child);
    } finally {
      popPath();
    }
    index += 1;
  }
  return {
    ref: WorkletsModule.createSerializableSet(elements),
    holds,
  };
}

function cloneCustomSerializable(
  match: CustomSerializableMatch,
  value: object,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const cached = serializableMappingEntries.get(value);
  if (cached !== undefined) {
    const hit = readEntry(cached, value);
    if (hit !== undefined) {
      return hit;
    }
  }
  // Only the packed representation is part of this clone; whatever `determine`
  // or `pack` serialize on their own belongs to the values they serialized.
  const packed = match.entry.pack(value) as unknown;
  pushPath('.packed');
  let data: Clone;
  try {
    data = clone(packed, shouldPersistRemote, depth + 1);
  } finally {
    popPath();
  }
  const ref = WorkletsModule.createCustomSerializable(data.ref, match.index);
  const holds = bearsRemoteFunction(data);
  if (!holds) {
    serializableMappingEntries.set(value, ref);
  }
  return { ref, holds };
}

function cloneFunction(
  fun: Function,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const custom = findCustomSerializable(fun as object);
  if (custom !== undefined) {
    return cloneCustomSerializable(custom, fun as object, shouldPersistRemote, depth);
  }
  const entry = serializableMappingEntries.get(fun as object);
  if (entry !== undefined) {
    const hit = readEntry(entry, fun as object);
    if (hit !== undefined) {
      return hit;
    }
  }
  const ref = WorkletsModule.createSerializableNonWorkletFunction(
    fun as (...args: never[]) => unknown,
    fun.name === '' ? undefined : fun.name
  );
  if (ref === undefined || ref === null || (typeof ref !== 'object' && typeof ref !== 'function')) {
    return leaf(WorkletsModule.createSerializableUndefined());
  }
  serializableMappingEntries.set(ref, remoteFunctionBearingFlag);
  if (shouldPersistRemote) {
    serializableMappingEntries.set(fun as object, ref);
  } else {
    rememberFunctionClone(fun as object, ref);
  }
  return { ref, holds: true };
}

/**
 * A JavaScript function is cached through a `WeakRef` to its clone: the cache
 * must not be what keeps a function - and its closure - alive.
 */
function rememberFunctionClone(fun: object, ref: SerializableRef<unknown>): void {
  const WeakRefConstructor = getWeakRefConstructor();
  if (WeakRefConstructor === undefined) {
    return;
  }
  serializableMappingEntries.set(
    fun,
    new WeakRefConstructor(ref as object) as unknown as object
  );
}

function cloneWorklet(
  worklet: WorkletFunction,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const entry = serializableMappingEntries.get(worklet);
  if (entry !== undefined) {
    const hit = readEntry(entry, worklet);
    if (hit !== undefined) {
      return hit;
    }
  }
  enterValue(worklet);
  try {
    const created = createWorkletClone(worklet, shouldPersistRemote, depth);
    recordEntry(worklet, created, shouldPersistRemote);
    return created;
  } finally {
    leaveValue();
  }
}

function createWorkletClone(
  worklet: WorkletFunction,
  shouldPersistRemote: boolean,
  depth: number
): Clone {
  const properties = worklet as unknown as WorkletProperties;
  const props: Record<string, unknown> = Object.create(null);
  let holds = false;
  for (const key of Object.keys(worklet)) {
    if (kWorkletManagedKeys.has(key)) {
      continue;
    }
    const property = (worklet as unknown as Record<string, unknown>)[key];
    if (!isObjectLike(property)) {
      props[key] = property;
      continue;
    }
    pushPath(`.${key}`);
    try {
      const child = clone(property, shouldPersistRemote, depth + 1);
      props[key] = child.ref;
      holds = holds || bearsRemoteFunction(child);
    } finally {
      popPath();
    }
  }
  if (properties.__closure !== undefined) {
    pushPath('.__closure');
    try {
      const closure = clone(properties.__closure, shouldPersistRemote, depth + 1);
      props.__closure = closure.ref;
      holds = holds || bearsRemoteFunction(closure);
    } finally {
      popPath();
    }
  }
  registerWorkletStackDetailsOnce(properties);
  if (properties.__initData !== undefined) {
    pushPath('.__initData');
    try {
      props.__initData = cloneInitData(
        properties.__initData,
        shouldPersistRemote,
        depth + 1
      );
    } finally {
      popPath();
    }
  }
  // Symbols are invisible to native property enumeration: the host fallback
  // finds the callable here, a native build never sees it.
  (props as unknown as Record<symbol, unknown>)[workletCallable] = worklet;
  return {
    ref: WorkletsModule.createSerializableWorklet(props, shouldPersistRemote),
    holds,
  };
}

/**
 * A worklet's init data carries the code and source maps the UI runtime
 * compiles. It must outlive a transient worklet clone, so it is serialized once
 * as part of the worklet and once as a persisted entry - the second lookup is a
 * cache hit and mints nothing.
 */
function cloneInitData(
  initData: unknown,
  shouldPersistRemote: boolean,
  depth: number
): SerializableRef<unknown> {
  const created = clone(initData, shouldPersistRemote, depth);
  clone(initData, true, depth);
  return created.ref;
}

function registerWorkletStackDetailsOnce(properties: WorkletProperties): void {
  const stackDetails = properties.__stackDetails;
  if (stackDetails === undefined) {
    return;
  }
  const hash = properties.__workletHash;
  if (registeredWorkletHashes.has(hash)) {
    return;
  }
  if (registeredWorkletHashes.size >= kMaxRegisteredWorkletHashes) {
    return;
  }
  registeredWorkletHashes.add(hash);
  registerWorkletStackDetails(hash, stackDetails);
}

function cloneUnsupported(value: unknown): Clone {
  warnUnsupportedValue(value);
  return leaf(WorkletsModule.createSerializableUndefined());
}

// ---------------------------------------------------------------------------
// Cache plumbing
// ---------------------------------------------------------------------------

function readEntry(entry: MappingEntry, key: object): Clone | undefined {
  if (typeof entry === 'symbol') {
    return { ref: key as SerializableRef<unknown>, holds: false };
  }
  if (isWeakRefEntry(entry)) {
    const live = entry.deref();
    return live === undefined
      ? undefined
      : { ref: live as SerializableRef<unknown>, holds: true };
  }
  if (isSerializableEntry(entry)) {
    // A clone this cache did not mint: what it holds costs one cache read, and
    // only a parent that needs the answer pays for it.
    return { ref: entry, holds: undefined };
  }
  const revived = derefMarker(entry);
  return revived === undefined ? undefined : { ref: revived, holds: true };
}

/**
 * Records a freshly minted clone.
 *
 * The clone's own entry always says what it holds; the value's entry owns the
 * clone only when that is safe (see `serializableMappingCache`).
 */
function recordEntry(key: object, created: Clone, persist: boolean): void {
  if (created.ref === null || created.ref === undefined || typeof created.ref !== 'object') {
    return;
  }
  const holds = bearsRemoteFunction(created);
  serializableMappingEntries.set(
    created.ref,
    holds ? remoteFunctionBearingFlag : serializableMappingFlag
  );
  if (!holds || persist) {
    serializableMappingEntries.set(key, created.ref);
    return;
  }
  const marker = WorkletsModule.makeWeakSerializableRef(created.ref);
  serializableMappingEntries.set(key, marker);
  rememberMarkerClone(marker, created.ref);
}

/** Whether a clone's subtree holds a JavaScript function. */
function bearsRemoteFunction(clone: Clone): boolean {
  if (clone.holds !== undefined) {
    return clone.holds;
  }
  if (isRemoteFunction(clone.ref)) {
    return true;
  }
  return (
    serializableMappingEntries.get(clone.ref as object) ===
    remoteFunctionBearingFlag
  );
}

function isRemoteFunction(value: unknown): boolean {
  return (value as { __remoteFunction?: unknown }).__remoteFunction === true;
}

// ---------------------------------------------------------------------------
// Probes and diagnostics
// ---------------------------------------------------------------------------

function answersHostObjectProbe(value: object): boolean {
  try {
    return kHostObjectProbe in value;
  } catch {
    // A native HostObject whose `has` trap throws is a host object all the
    // same - a plain JavaScript object never throws on `in`.
    return true;
  }
}

let inCustomDetermine = false;

function findCustomSerializable(value: object): CustomSerializableMatch | undefined {
  if (inCustomDetermine) {
    return undefined;
  }
  const registry = getCustomSerializationRegistry();
  inCustomDetermine = true;
  try {
    for (let index = 0; index < registry.length; index += 1) {
      const entry = registry[index];
      if (entry.determine(value)) {
        return { entry, index };
      }
    }
    return undefined;
  } finally {
    inCustomDetermine = false;
  }
}

function enterValue(value: object): void {
  if (activeValues.includes(value)) {
    throw new Error(
      `Trying to convert a cyclic object of type \`${describeType(value)}\` to a serializable. This is not supported.`
    );
  }
  activeValues.push(value);
}

function leaveValue(): void {
  activeValues.pop();
}

function pushPath(label: string): void {
  warningPath.push(label);
}

function popPath(): void {
  warningPath.pop();
}

function warnUnsupportedValue(value: unknown): void {
  if (!isDevEnabled()) {
    return;
  }
  const located =
    warningPath.length === 0
      ? ''
      : ` It was located at \`${warningPath.join('')}\`.`;
  console.warn(
    `[Worklets] Cannot copy value of type \`${describeType(value)}\`.${located}`
  );
}

function describeType(value: unknown): string {
  if (value === null) {
    return 'null';
  }
  if (typeof value === 'function') {
    return (value as Function).name || 'Function';
  }
  if (typeof value === 'object') {
    const constructor = (value as { constructor?: { name?: string } })
      .constructor;
    return constructor?.name ?? 'Object';
  }
  return typeof value;
}
