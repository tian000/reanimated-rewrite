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
import { addFrameTask } from './internal/frameLoop';
import { monotonicNow } from './internal/runtime';
import { emitWrite, recordRead } from './internal/subscribers';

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

function driveAnimation<Value>(mutable: Mutable<Value>): void {
  addFrameTask((timestamp: number) => {
    const animation = mutable._animation;
    if (animation === null || animation === undefined) {
      return false;
    }
    const finished = animation.onFrame(animation, timestamp);
    mutable._value = animation.current as Value;
    if (finished) {
      mutable._animation = null;
      animation.finished = true;
      animation.callback?.(true, animation.current as never);
    }
    notifyListeners(mutable);
    emitWrite(mutable);
    return !finished;
  });
}

function startAnimation<Value>(mutable: Mutable<Value>, animation: AnimationObject): void {
  if (animation.reduceMotion === true) {
    // Reduced motion: jump straight to the target value.
    cutAnimation(mutable);
    mutable._value = (animation.toValue ?? animation.current) as Value;
    notifyListeners(mutable);
    emitWrite(mutable);
    animation.callback?.(true, mutable._value as never);
    return;
  }
  animation.onStart(animation, mutable._value, monotonicNow(), mutable._animation ?? null);
  mutable._animation = animation as AnimationObject<Value>;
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

/**
 * Creates a shared value. Prefer `useSharedValue` inside components; this is
 * the primitive it builds on.
 */
export function makeMutable<Value>(initial: Value): Mutable<Value> {
  const mutable: Mutable<Value> = {
    _isReanimatedSharedValue: true,
    _value: initial,
    _animation: null,
    get value(): Value {
      recordRead(mutable);
      return mutable._value;
    },
    set value(next: Value) {
      valueSetter(mutable, next);
    },
    get(): Value {
      recordRead(mutable);
      return mutable._value;
    },
    set(next: Value | ((value: Value) => Value)): void {
      valueSetter(mutable, applyModifier(mutable._value, next));
    },
    modify(modifier?: (value: Value) => Value, forceUpdate = false): void {
      if (modifier !== undefined) {
        mutable._value = modifier(mutable._value);
      }
      if (forceUpdate || modifier !== undefined) {
        notifyListeners(mutable);
        emitWrite(mutable);
      }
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
