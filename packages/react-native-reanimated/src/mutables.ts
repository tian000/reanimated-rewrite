/**
 * Shared values ("mutables").
 *
 * A shared value is a tiny observable box whose `value` property is the only
 * supported way to read or write it. Writing an animation object starts the
 * animation on the JS frame loop and streams `animation.current` into the box,
 * which is exactly the contract the public API documents for
 * `withTiming`/`withSpring`/... assignments.
 */
import type { AnimationObject, Mutable } from './commonTypes';
import { isColor } from './colors';
import { dispatchAnimationCallback } from './animations';
import { addFrameTask, getActiveTickTimestamp, removeFrameTask } from './internal/frameLoop';
import { isFrameBatchSettling, markFrameBatchSettling } from './mappers';
import { IS_JEST, monotonicNow, tryRequire } from './internal/runtime';
import { emitWrite, recordRead } from './internal/subscribers';

let nextMutableId = 1;
const rnMutablesById = new Map<number, WeakRef<Mutable<unknown>> | Mutable<unknown>>();
const mutableFrameTasks = new WeakMap<object, number>();

function notifyUiSharedValueWrite(id: number): void {
  const entry = rnMutablesById.get(id);
  if (entry === undefined) {
    return;
  }
  const mutable =
    typeof WeakRef === 'function' && entry instanceof WeakRef
      ? entry.deref()
      : (entry as Mutable<unknown>);
  if (mutable === undefined) {
    rnMutablesById.delete(id);
    return;
  }
  const sync = (mutable as unknown as { __sync?: SynchronizableLike }).__sync;
  if (sync !== undefined) {
    mutable._value = sync.getBlocking();
  }
  notifyListeners(mutable);
  emitWrite(mutable);
}

let settlingAnimationDepth = 0;

/** True while a finishing SharedValue animation is emitting its final settled frame. */
export function isSettlingAnimation(): boolean {
  return settlingAnimationDepth > 0 || isFrameBatchSettling();
}

/**
 * Stops any running animation on a mutable without invoking `writeCurrent`,
 * listeners, or cancellation callbacks (safe for unmount cleanup).
 */
export function silentStopAnimation<Value>(mutable: Mutable<Value>): void {
  const taskId = mutableFrameTasks.get(mutable);
  if (taskId !== undefined) {
    removeFrameTask(taskId);
    mutableFrameTasks.delete(mutable);
  }
  if (mutable._animation !== null && mutable._animation !== undefined) {
    mutable._animation.cancelled = true;
    mutable._animation = null;
  }
}

interface SynchronizableLike<T = unknown> {
  getBlocking(): T;
  setBlocking(value: T): void;
}

interface WorkletsSyncApi {
  WorkletsModule?: unknown;
  createSynchronizable?: <T>(initial: T) => SynchronizableLike<T>;
  registerCustomSerializable?: (data: {
    name?: string;
    determine: (value: object) => boolean;
    pack: (value: object) => unknown;
    unpack: (value: unknown) => object;
  }) => void;
}

let customSharedValueRegistered = false;

function ensureNativeSharedValueSerializable(): WorkletsSyncApi | null {
  const worklets = tryRequire<WorkletsSyncApi>('react-native-worklets');
  if (worklets === null || typeof worklets.createSynchronizable !== 'function') {
    return null;
  }
  // Accessing `WorkletsModule` forces Metro's inlineRequires to initialize
  // NativeWorklets.ts and install `globalThis.__workletsModuleProxy` synchronously.
  void worklets.WorkletsModule;
  const g = globalThis as unknown as { __workletsModuleProxy?: unknown };
  if (g.__workletsModuleProxy === undefined) {
    return null;
  }
  if (!customSharedValueRegistered && typeof worklets.registerCustomSerializable === 'function') {
    customSharedValueRegistered = true;
    worklets.registerCustomSerializable({
      name: 'reanimated.sharedValue',
      determine: (value: object): boolean => {
        'worklet';
        return (
          value !== null &&
          typeof value === 'object' &&
          '_isReanimatedSharedValue' in value &&
          '__sync' in value
        );
      },
      pack: (value: object): unknown => {
        'worklet';
        const v = value as { __sync: unknown; __mutableId?: number; __onUiWrite?: unknown };
        return { sync: v.__sync, id: v.__mutableId ?? 0, onWrite: v.__onUiWrite };
      },
      unpack: (packed: unknown): object => {
        'worklet';
        const box = packed as {
          sync: SynchronizableLike;
          id?: number;
          onWrite?: (id: number) => void;
        };
        const sync = box.sync;
        const mutableId = box.id ?? 0;
        const onWrite = box.onWrite;
        const listeners: Record<number, (val: unknown) => void> = {};
        const notify = (val: unknown): void => {
          const keys = Object.keys(listeners);
          for (let i = 0; i < keys.length; i += 1) {
            const fn = listeners[Number(keys[i])];
            if (typeof fn === 'function') {
              fn(val);
            }
          }
          if (mutableId > 0 && typeof onWrite === 'function') {
            const g = globalThis as unknown as {
              __workletsModuleProxy?: {
                scheduleOnRNDirect?: (fn: unknown, a0: unknown) => void;
              };
            };
            g.__workletsModuleProxy?.scheduleOnRNDirect?.(onWrite, mutableId);
          }
        };
        return {
          _isReanimatedSharedValue: true,
          __sync: sync,
          __mutableId: mutableId,
          __onUiWrite: onWrite,
          get value(): unknown {
            return sync.getBlocking();
          },
          set value(next: unknown) {
            sync.setBlocking(next);
            notify(next);
          },
          get(): unknown {
            return sync.getBlocking();
          },
          set(next: unknown): void {
            const v =
              typeof next === 'function'
                ? (next as (prev: unknown) => unknown)(sync.getBlocking())
                : next;
            sync.setBlocking(v);
            notify(v);
          },
          modify(fn?: (prev: unknown) => unknown, forceUpdate = true): void {
            const prev = sync.getBlocking();
            let updated = prev;
            if (typeof fn === 'function') {
              const res = fn(prev);
              updated = res !== undefined ? res : prev;
              sync.setBlocking(updated);
            }
            if (forceUpdate) {
              notify(updated);
            }
          },
          addListener(listenerID: number, listener: (val: unknown) => void): void {
            listeners[listenerID] = listener;
          },
          removeListener(listenerID: number): void {
            delete listeners[listenerID];
          },
        };
      },
    });
  }
  return worklets;
}

/** Upper bound on listeners per shared value (TigerStyle explicit bound). */
const MAX_LISTENERS = 1024;

let nextListenerId = 1;

const mutables = new WeakSet<object>();

export type Listener<TValue> = (newValue: TValue) => void;

/** True when `value` looks like an animation object (has an `onFrame`). */
export function isAnimationObject(value: unknown): value is AnimationObject {
  return (
    value !== null &&
    typeof value === 'object' &&
    typeof (value as { onFrame?: unknown }).onFrame === 'function' &&
    typeof (value as { onStart?: unknown }).onStart === 'function'
  );
}

function applyModifier<Value>(
  current: Value,
  next: Value | ((value: Value) => Value)
): Value {
  return typeof next === 'function' ? (next as (value: Value) => Value)(current) : next;
}

function notifyListeners<Value>(mutable: Mutable<Value>): void {
  const listeners = listenersOf(mutable);
  if (listeners.size === 0) {
    return;
  }
  for (const listener of Array.from(listeners.values())) {
    listener(mutable._value);
  }
}

const listenerRegistry = new WeakMap<object, Map<number, Listener<unknown>>>();

function listenersOf(mutable: object): Map<number, Listener<unknown>> {
  let listeners = listenerRegistry.get(mutable);
  if (listeners === undefined) {
    listeners = new Map();
    listenerRegistry.set(mutable, listeners);
  }
  return listeners;
}

function syncWriteToNative<Value>(mutable: Mutable<Value>): void {
  const sync = (mutable as unknown as { __sync?: SynchronizableLike<Value> }).__sync;
  if (sync !== undefined) {
    sync.setBlocking(mutable._value);
  }
}

function driveAnimation<Value>(
  mutable: Mutable<Value>,
  pendingStart?: {
    animation: AnimationObject;
    previous: AnimationObject | null;
  }
): void {
  let startPending = pendingStart;
  const prevTask = mutableFrameTasks.get(mutable);
  if (prevTask !== undefined) {
    removeFrameTask(prevTask);
  }
  const taskId = addFrameTask((timestamp: number) => {
    const animation = mutable._animation;
    if (animation === null || animation === undefined) {
      mutableFrameTasks.delete(mutable);
      return false;
    }
    if (startPending !== undefined && startPending.animation === animation) {
      animation.onStart(animation, mutable._value, timestamp, startPending.previous);
      startPending = undefined;
    }
    const prevValue = mutable._value;
    const stepFlag = animation as unknown as {
      __stepCompleted?: boolean;
      __pendingStepCallback?: () => void;
    };
    stepFlag.__stepCompleted = false;
    stepFlag.__pendingStepCallback = undefined;
    const finished = animation.onFrame(animation, timestamp);
    const syncPoint = finished || Boolean(stepFlag.__stepCompleted);
    const pendingStepCallback = stepFlag.__pendingStepCallback as (() => void) | undefined;
    stepFlag.__pendingStepCallback = undefined;
    mutable._value = animation.current as Value;
    syncWriteToNative(mutable);
    if (finished) {
      mutable._animation = null;
      mutableFrameTasks.delete(mutable);
      removeFrameTask(taskId);
      animation.finished = true;
    }
    if (
      syncPoint ||
      !Object.is(prevValue, mutable._value) ||
      (typeof mutable._value === 'object' && mutable._value !== null)
    ) {
      if (syncPoint) {
        settlingAnimationDepth += 1;
        markFrameBatchSettling();
      }
      try {
        notifyListeners(mutable);
        emitWrite(mutable);
      } finally {
        if (syncPoint) {
          settlingAnimationDepth -= 1;
        }
      }
    }
    if (typeof pendingStepCallback === 'function') {
      pendingStepCallback();
    }
    if (finished) {
      dispatchAnimationCallback(animation.callback, true, animation.current as never);
    }
    return !finished;
  });
  mutableFrameTasks.set(mutable, taskId);
}

function startAnimation<Value>(mutable: Mutable<Value>, animation: AnimationObject): void {
  if (animation.reduceMotion === true) {
    // Reduced motion: jump straight to the target value.
    cutAnimation(mutable);
    mutable._value = (animation.toValue ?? animation.current) as Value;
    syncWriteToNative(mutable);
    notifyListeners(mutable);
    emitWrite(mutable);
    animation.callback?.(true, mutable._value as never);
    return;
  }
  if (
    typeof mutable._value === 'string' &&
    isColor(mutable._value) &&
    typeof animation.toValue === 'number'
  ) {
    return;
  }
  const previous = (mutable._animation ?? null) as AnimationObject | null;
  if (previous !== null && previous !== animation) {
    previous.cancelled = true;
    dispatchAnimationCallback(previous.callback, false, mutable._value as never);
  }
  const hasNativeUi =
    !IS_JEST &&
    (globalThis as unknown as { __workletsModuleProxy?: unknown }).__workletsModuleProxy !==
      undefined;
  mutable._animation = animation as AnimationObject<Value>;
  if (hasNativeUi) {
    const activeTs = getActiveTickTimestamp();
    if (activeTs !== null) {
      animation.onStart(animation, mutable._value, activeTs, previous);
      driveAnimation(mutable);
      return;
    }
    // Defer `onStart` to the first UI frame tick so it captures the UI
    // animation clock (including `mockAnimationTimer()` in ReJest).
    driveAnimation(mutable, { animation, previous });
    return;
  }
  animation.onStart(animation, mutable._value, monotonicNow(), previous);
  driveAnimation(mutable);
}

function cutAnimation<Value>(mutable: Mutable<Value>): void {
  const animation = mutable._animation;
  if (animation === null || animation === undefined) {
    return;
  }
  mutable._animation = null;
  animation.cancelled = true;
  animation.callback?.(false, animation.current as never);
}

function valueSetter<Value>(mutable: Mutable<Value>, next: Value): void {
  if (isAnimationObject(next)) {
    startAnimation(mutable, next);
    return;
  }
  cutAnimation(mutable);
  mutable._value = next;
  notifyListeners(mutable);
  emitWrite(mutable);
}

/** Dedicated prototype so `serializable.ts` routes SharedValues to `findCustomSerializable`. */
const SharedValuePrototype = Object.create(Object.prototype) as object;

/**
 * Creates a shared value. Prefer `useSharedValue` inside components; this is
 * the primitive it builds on.
 */
export function makeMutable<Value>(initial: Value): Mutable<Value> {
  const worklets = ensureNativeSharedValueSerializable();
  const sync: SynchronizableLike<Value> | null =
    worklets?.createSynchronizable !== undefined ? worklets.createSynchronizable(initial) : null;

  const readCurrent = (): Value => {
    if (sync !== null) {
      const live = sync.getBlocking();
      mutable._value = live;
      return live;
    }
    return mutable._value;
  };

  let writeDepth = 0;
  const writeCurrent = (next: Value): void => {
    if (writeDepth >= 8) {
      return;
    }
    writeDepth += 1;
    try {
      // Sync the new value to native BEFORE `valueSetter` triggers `emitWrite`,
      // so synchronous mappers reading `.value` (which calls `sync.getBlocking()`)
      // observe the newly written value instead of the stale pre-write value.
      if (sync !== null && !isAnimationObject(next)) {
        sync.setBlocking(next);
      }
      valueSetter(mutable, next);
    } finally {
      writeDepth -= 1;
    }
  };

  const mutable: Mutable<Value> = {
    _isReanimatedSharedValue: true,
    _value: initial,
    _animation: null,
    get value(): Value {
      recordRead(mutable);
      return readCurrent();
    },
    set value(next: Value) {
      writeCurrent(next);
    },
    get(): Value {
      recordRead(mutable);
      return readCurrent();
    },
    set(next: Value | ((value: Value) => Value)): void {
      writeCurrent(applyModifier(readCurrent(), next));
    },
    modify(modifier?: (value: Value) => Value, forceUpdate = false): void {
      const apply = (): void => {
        if (modifier !== undefined) {
          const prev = readCurrent();
          const result = modifier(prev);
          const updated = result !== undefined ? result : prev;
          mutable._value = updated;
          if (sync !== null) {
            sync.setBlocking(updated);
          }
        }
        if (forceUpdate || modifier !== undefined) {
          notifyListeners(mutable);
          emitWrite(mutable);
        }
      };
      if (!IS_JEST && sync !== null) {
        void Promise.resolve().then(apply);
        return;
      }
      apply();
    },
    addListener(listenerID: number, listener: Listener<Value>): void {
      const listeners = listenersOf(mutable);
      if (listeners.size >= MAX_LISTENERS) {
        throw new Error(
          `[react-native-reanimated] a shared value cannot have more than ${MAX_LISTENERS} listeners`
        );
      }
      listeners.set(listenerID, listener as Listener<unknown>);
    },
    removeListener(listenerID: number): void {
      listenersOf(mutable).delete(listenerID);
    },
    setDirtyFlag(_dirty: boolean): void {
      // Only meaningful on the UI runtime, where the flag schedules a commit.
    },
  };
  if (sync !== null) {
    const mutableId = nextMutableId;
    nextMutableId += 1;
    Object.setPrototypeOf(mutable, SharedValuePrototype);
    Object.defineProperty(mutable, '__sync', {
      value: sync,
      enumerable: false,
      configurable: true,
    });
    Object.defineProperty(mutable, '__mutableId', {
      value: mutableId,
      enumerable: false,
      configurable: true,
    });
    Object.defineProperty(mutable, '__onUiWrite', {
      value: notifyUiSharedValueWrite,
      enumerable: false,
      configurable: true,
    });
    rnMutablesById.set(
      mutableId,
      typeof WeakRef === 'function'
        ? new WeakRef(mutable as Mutable<unknown>)
        : (mutable as Mutable<unknown>)
    );
  }
  mutables.add(mutable);
  return mutable;
}

/** Cancels the animation currently driving `sharedValue`, if any. */
export function cancelAnimation<TValue>(sharedValue: Mutable<TValue> | { value: TValue }): void {
  if (sharedValue === null || typeof sharedValue !== 'object') {
    return;
  }
  if ('_isReanimatedSharedValue' in sharedValue) {
    cutAnimation(sharedValue as Mutable<TValue>);
    return;
  }
  if ('_animation' in sharedValue) {
    cutAnimation(sharedValue as Mutable<TValue>);
  }
}

/** Allocates a listener id; ids are unique for the lifetime of the process. */
export function nextListenerID(): number {
  const id = nextListenerId;
  nextListenerId += 1;
  return id;
}

/** Registers a listener and returns its id. */
export function addListener<Value>(
  mutable: Mutable<Value>,
  listener: (value: Value) => void
): number {
  const id = nextListenerID();
  mutable.addListener(id, listener);
  return id;
}
