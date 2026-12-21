/**
 * Animation builders and the animation engine.
 *
 * Every `with*` function returns an animation object rather than running an
 * animation: assigning it to a shared value (or returning it from an animated
 * style updater) starts it. `defineAnimation` is the public entry point for
 * custom animations.
 */
import type {
  AnimatableValue,
  Animation,
  AnimationCallback,
  AnimationObject,
  EasingFunction,
  EasingFunctionFactory,
  HigherOrderAnimation,
  StyleLayoutAnimation,
  StyleProps,
  Timestamp,
} from './commonTypes';
import { ReduceMotion } from './commonTypes';
import { Easing, resolveEasing } from './easing';
import { isColor } from './colors';
import { interpolateColor } from './interpolateColor';
import { IS_JEST, tryRequire } from './internal/runtime';
import { enqueueAfterTick, isMockedAnimationTimer } from './internal/frameLoop';
import { isAnimationObject } from './mutables';
import { getReduceMotionForAnimation } from './reducedMotion';
import { logger } from './logger';
import { cancelAnimation } from './mutables';

export interface UiAnimSpec {
  readonly __reanimatedUiAnimSpec: true;
  readonly kind: 'timing' | 'delay';
  readonly toValue?: AnimatableValue;
  readonly duration?: number;
  readonly reduceMotion?: ReduceMotion;
  readonly cbId?: number;
  readonly delayMs?: number;
  readonly delayedAnimation?: unknown;
}

export function isUiAnimSpec(value: unknown): value is UiAnimSpec {
  return (
    value !== null &&
    typeof value === 'object' &&
    (value as { __reanimatedUiAnimSpec?: unknown }).__reanimatedUiAnimSpec === true
  );
}

function invokeUiAnimCallback(cbId: number, finished: boolean, current: AnimatableValue): void {
  'worklet';
  const g = globalThis as unknown as {
    __reanimatedUiCbs?: Record<number, AnimationCallback>;
  };
  const cb = g.__reanimatedUiCbs?.[cbId];
  if (g.__reanimatedUiCbs !== undefined) {
    delete g.__reanimatedUiCbs[cbId];
  }
  if (typeof cb === 'function') {
    cb(finished, current);
  }
}

export function uiWithTiming(
  toValue: AnimatableValue,
  userConfig?: TimingConfig,
  callback?: AnimationCallback
): UiAnimSpec {
  'worklet';
  const g = globalThis as unknown as {
    __reanimatedUiCbs?: Record<number, AnimationCallback>;
    __reanimatedNextUiCbId?: number;
  };
  let cbId = -1;
  if (typeof callback === 'function') {
    if (g.__reanimatedUiCbs === undefined) {
      g.__reanimatedUiCbs = {};
    }
    cbId = (g.__reanimatedNextUiCbId ?? 0) + 1;
    g.__reanimatedNextUiCbId = cbId;
    g.__reanimatedUiCbs[cbId] = callback;
  }
  return {
    __reanimatedUiAnimSpec: true,
    kind: 'timing',
    toValue,
    duration: userConfig?.duration,
    reduceMotion: userConfig?.reduceMotion,
    cbId,
  };
}

export function uiWithDelay(
  delayMs: number,
  delayedAnimation: unknown,
  reduceMotion?: ReduceMotion
): UiAnimSpec {
  'worklet';
  return {
    __reanimatedUiAnimSpec: true,
    kind: 'delay',
    delayMs,
    delayedAnimation,
    reduceMotion,
  };
}

export function hydrateUiAnimSpec(
  spec: UiAnimSpec,
  scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void
): AnimatableValue {
  if (spec.kind === 'delay') {
    const inner = isUiAnimSpec(spec.delayedAnimation)
      ? hydrateUiAnimSpec(spec.delayedAnimation, scheduleOnUI)
      : (spec.delayedAnimation as AnimatableValue);
    return withDelay(spec.delayMs ?? 0, inner, spec.reduceMotion);
  }
  const cbId = spec.cbId ?? -1;
  let callback: AnimationCallback | undefined;
  if (cbId > 0 && typeof scheduleOnUI === 'function') {
    const proxyCb: AnimationCallback = (finished?: boolean, current?: AnimatableValue): void => {
      scheduleOnUI(
        invokeUiAnimCallback,
        cbId,
        Boolean(finished),
        current as AnimatableValue
      );
    };
    (proxyCb as unknown as { __uiCallbackProxy: true }).__uiCallbackProxy = true;
    callback = proxyCb;
  }
  const config: TimingConfig | undefined =
    spec.duration !== undefined || spec.reduceMotion !== undefined
      ? { duration: spec.duration, reduceMotion: spec.reduceMotion }
      : undefined;
  return withTimingImpl(spec.toValue as AnimatableValue, config, callback);
}

export function dispatchAnimationCallback(
  callback: AnimationCallback | undefined,
  finished: boolean,
  current: AnimatableValue
): void {
  if (typeof callback !== 'function') {
    return;
  }
  if (!IS_JEST && '__workletHash' in callback) {
    const closure = (callback as unknown as { __closure?: Record<string, unknown> }).__closure;
    const closureVals =
      closure !== undefined && closure !== null && typeof closure === 'object'
        ? Object.values(closure)
        : [];
    const startsAnimation = closureVals.some(
      (v) =>
        v === withTiming ||
        v === withSpring ||
        v === withDecay ||
        v === withSequence ||
        v === withRepeat ||
        v === withDelay
    );
    if (!startsAnimation) {
      const worklets = getStaticWorkletsBridge();
      if (worklets !== null && typeof worklets.scheduleOnUI === 'function') {
        worklets.scheduleOnUI(callback as unknown as (...a: unknown[]) => void, finished, current);
        return;
      }
    }
  }
  callback(finished, current as never);
}

function getStaticWorkletsBridge(): {
  scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
} | null {
  try {
    // eslint-disable-next-line @typescript-eslint/no-require-imports
    return require('react-native-worklets') as {
      scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
    };
  } catch {
    return null;
  }
}

export { cancelAnimation };

/** Upper bounds (TigerStyle: explicit, constexpr-like ceilings). */
const MAX_ANIMATION_STEPS = 100_000;
const DEFAULT_TIMING_DURATION = 300;
const DEFAULT_SPRING_DURATION = 550;
const SPRING_DURATION_FACTOR = 1.5;
const DEFAULT_DECELERATION = 0.998;
const DEFAULT_RUBBER_BAND_FACTOR = 0.6;
const DEFAULT_ENERGY_THRESHOLD = 6e-9;
const DEFAULT_MASS = 4;
const DEFAULT_DAMPING = 120;
const DEFAULT_STIFFNESS = 900;
const TWO_PI = 2 * Math.PI;

/** Marks that an updater runs for its initial value only. */
export const IN_STYLE_UPDATER = { current: false };

/** Style props a layout animation is allowed to animate. */
const LAYOUT_ANIMATION_PROPS = new Set([
  'width',
  'height',
  'originX',
  'originY',
  'borderRadius',
  'globalOriginX',
  'globalOriginY',
  'transform',
  'opacity',
]);

export function isValidLayoutAnimationProp(prop: string): boolean {
  return LAYOUT_ANIMATION_PROPS.has(prop) || prop.startsWith('transform');
}

/** Runs an updater once to obtain its initial value. */
export function initialUpdaterRun<T>(updater: () => T): T {
  IN_STYLE_UPDATER.current = true;
  try {
    return updater();
  } finally {
    IN_STYLE_UPDATER.current = false;
  }
}

export interface RecognizedPrefixSuffix {
  prefix?: string;
  suffix?: string;
  strippedValue: number;
}

const PREFIX_SUFFIX_PATTERN = /^([^0-9-]*)(-?[0-9.]+)(.*)$/;

/** Splits `"12px"` into `{ prefix: '', suffix: 'px', strippedValue: 12 }`. */
export function recognizePrefixSuffix(value: string | number): RecognizedPrefixSuffix {
  if (typeof value === 'number') {
    return { strippedValue: value };
  }
  const match = PREFIX_SUFFIX_PATTERN.exec(value);
  if (match === null) {
    return { strippedValue: Number.NaN };
  }
  return {
    prefix: match[1],
    suffix: match[3],
    strippedValue: Number.parseFloat(match[2]),
  };
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return value !== null && typeof value === 'object' && !Array.isArray(value);
}

export function assertEasingIsWorklet(_easing: EasingFunction | EasingFunctionFactory): void {
  // The JS runtime evaluates easing on the JS thread, so any function is valid.
}

type DecorationKind = 'number' | 'string' | 'color' | 'array' | 'object';

interface Decoration {
  kind: DecorationKind;
  start: number;
  end: number;
  prefix?: string;
  suffix?: string;
  startColor?: string;
  endColor?: string;
  startArray?: number[];
  endArray?: number[];
  keys?: string[];
}

function resolveDecoration(current: unknown, toValue: unknown): Decoration | null {
  if (Array.isArray(toValue)) {
    const startArr = Array.isArray(current) ? current : toValue;
    return {
      kind: 'array',
      start: 0,
      end: 1,
      startArray: startArr.map((v) => (typeof v === 'number' ? v : Number(v) || 0)),
      endArray: toValue.map((v) => (typeof v === 'number' ? v : Number(v) || 0)),
    };
  }
  if (typeof toValue === 'number') {
    if (typeof current === 'string' && isColor(current)) {
      return {
        kind: 'color',
        start: 0,
        end: 1,
        startColor: current,
        endColor: current,
      };
    }
    if (typeof current === 'string' && current.trim().endsWith('%')) {
      return {
        kind: 'string',
        start: 0,
        end: 0,
        prefix: '',
        suffix: current,
      };
    }
    const startNumber = typeof current === 'number' ? current : Number(current);
    return { kind: 'number', start: Number.isFinite(startNumber) ? startNumber : 0, end: toValue };
  }
  if (typeof toValue === 'string') {
    if (isColor(toValue) && isColor(current)) {
      return { kind: 'color', start: 0, end: 1, startColor: current, endColor: toValue };
    }
    const target = recognizePrefixSuffix(toValue);
    const source = recognizePrefixSuffix(typeof current === 'string' ? current : 0);
    if (!Number.isFinite(target.strippedValue) || !Number.isFinite(source.strippedValue)) {
      return null;
    }
    return {
      kind: 'string',
      start: source.strippedValue,
      end: target.strippedValue,
      prefix: target.prefix,
      suffix: target.suffix,
    };
  }
  if (isRecord(toValue)) {
    const keys = Object.keys(toValue).filter((key) => typeof toValue[key] === 'number');
    if (keys.length === 0) {
      return null;
    }
    return { kind: 'object', start: 0, end: 1, keys };
  }
  return null;
}

function applyDecoration(decoration: Decoration, normalized: number, animation: AnimationObject): void {
  switch (decoration.kind) {
    case 'number': {
      animation.current = decoration.start + (decoration.end - decoration.start) * normalized;
      return;
    }
    case 'string': {
      const value = decoration.start + (decoration.end - decoration.start) * normalized;
      animation.current = `${decoration.prefix ?? ''}${value}${decoration.suffix ?? ''}`;
      return;
    }
    case 'color': {
      animation.current = interpolateColor(normalized, [0, 1], [
        decoration.startColor as string,
        decoration.endColor as string,
      ]);
      return;
    }
    case 'array': {
      const startArr = decoration.startArray ?? [];
      const endArr = decoration.endArray ?? [];
      const out: number[] = [];
      for (let i = 0; i < endArr.length; i += 1) {
        const from = startArr[i] ?? 0;
        const to = endArr[i] ?? 0;
        out.push(from + (to - from) * normalized);
      }
      animation.current = out as never;
      return;
    }
    case 'object': {
      const target = (animation.toValue ?? {}) as Record<string, unknown>;
      const source = (animation.startValue ?? {}) as Record<string, unknown>;
      const result: Record<string, unknown> = { ...target };
      for (const key of decoration.keys ?? []) {
        const from = typeof source[key] === 'number' ? (source[key] as number) : 0;
        const to = target[key] as number;
        result[key] = from + (to - from) * normalized;
      }
      animation.current = result as never;
      return;
    }
    default:
      return;
  }
}

/**
 * Wraps an animation so it can animate numbers, prefixed strings (`"50%"`),
 * colors (`"#ff0000"`) and records of numbers.
 */
export function decorateAnimation<T extends AnimationObject | StyleLayoutAnimation>(animation: T): void {
  const baseOnStart = animation.onStart;
  const baseOnFrame = animation.onFrame;
  const state: {
    decoration: Decoration | null;
    innerCurrent: number;
  } = { decoration: null, innerCurrent: 0 };

  animation.onStart = (nextAnimation: any, current: any, timestamp: Timestamp, previous: any): void => {
    const effectiveCurrent = current !== undefined ? current : nextAnimation.toValue;
    state.decoration = resolveDecoration(effectiveCurrent, nextAnimation.toValue);
    if (state.decoration !== null && state.decoration.kind !== 'number') {
      const savedTarget = nextAnimation.toValue;
      nextAnimation.toValue = state.decoration.end;
      baseOnStart(nextAnimation, state.decoration.start, timestamp, previous);
      state.innerCurrent =
        typeof nextAnimation.current === 'number' ? nextAnimation.current : state.decoration.start;
      nextAnimation.toValue = savedTarget;
      nextAnimation.current = effectiveCurrent;
      return;
    }
    const innerStart = state.decoration === null ? effectiveCurrent : state.decoration.start;
    baseOnStart(nextAnimation, innerStart, timestamp, previous);
    nextAnimation.startValue = state.decoration === null ? effectiveCurrent : nextAnimation.startValue;
  };

  animation.onFrame = (nextAnimation: any, timestamp: Timestamp): boolean => {
    const decoration = state.decoration;
    if (decoration !== null && decoration.kind !== 'number') {
      const savedTarget = nextAnimation.toValue;
      nextAnimation.toValue = decoration.end;
      nextAnimation.current = state.innerCurrent;
      const finished = baseOnFrame(nextAnimation, timestamp);
      state.innerCurrent =
        typeof nextAnimation.current === 'number' ? nextAnimation.current : decoration.end;
      nextAnimation.toValue = savedTarget;
      const normalized =
        typeof nextAnimation.__normalized === 'number' ? nextAnimation.__normalized : finished ? 1 : 0;
      applyDecoration(decoration, normalized, nextAnimation);
      return finished;
    }
    return baseOnFrame(nextAnimation, timestamp);
  };
}

export type AnimationToDecoration<
  T extends AnimationObject | StyleLayoutAnimation,
  U extends AnimationObject | StyleLayoutAnimation,
> = T extends StyleLayoutAnimation ? Record<string, unknown> : U | (() => U) | AnimatableValue;

/**
 * Registers a custom animation.
 *
 * @param starting - The initial value (or an animation object/factory passed
 *   through unchanged, which is what `with*` helpers use).
 * @param factory - Creates the animation object; called once per start.
 */
export function defineAnimation<
  T extends AnimationObject | StyleLayoutAnimation,
  U extends AnimationObject | StyleLayoutAnimation = T,
>(starting: AnimationToDecoration<T, U>, factory: () => T): T {
  if (isAnimationObject(starting as unknown)) {
    return starting as unknown as T;
  }
  if (typeof starting === 'function') {
    return starting as unknown as T;
  }
  const animation = factory();
  animation.current = starting as never;
  decorateAnimation(animation);
  return animation;
}

/**
 * Internal variant of {@link defineAnimation} used by the built-in `with*`
 * helpers, whose `starting` value is a plain animatable value.
 */
function defineAnimatableAnimation<T>(starting: unknown, factory: () => AnimationObject): T {
  if (isAnimationObject(starting)) {
    return starting as unknown as T;
  }
  if (typeof starting === 'function') {
    return starting as unknown as T;
  }
  const animation = factory();
  animation.current = starting as never;
  decorateAnimation(animation);
  return animation as unknown as T;
}

function normalizeProgress(current: number, start: number, end: number): number {
  if (start === end) {
    return 1;
  }
  return Math.min(1, Math.max(0, (current - start) / (end - start)));
}

export interface TimingAnimation extends Animation<TimingAnimation> {
  type: string;
  easing: EasingFunction;
  startValue: AnimatableValue;
  startTime: Timestamp;
  progress: number;
  toValue: AnimatableValue;
  current: AnimatableValue;
}

export interface TimingConfig {
  duration?: number;
  reduceMotion?: ReduceMotion;
  easing?: EasingFunction | EasingFunctionFactory;
}

export type WithTimingConfig = TimingConfig;

type withTimingType = <T extends AnimatableValue>(
  toValue: T,
  userConfig?: TimingConfig,
  callback?: AnimationCallback
) => T;

const withTimingImpl = <T extends AnimatableValue>(
  toValue: T,
  userConfig?: TimingConfig,
  callback?: AnimationCallback
): T => {
  const duration = userConfig?.duration ?? DEFAULT_TIMING_DURATION;
  const easing = resolveEasing(userConfig?.easing ?? Easing.inOut(Easing.quad));
  const reduceMotion = userConfig?.reduceMotion;

  return defineAnimatableAnimation<T>(toValue, () => {
    const animation: TimingAnimation = {
      type: 'timing',
      easing,
      startValue: toValue,
      startTime: 0,
      progress: 0,
      toValue,
      current: toValue,
      callback,
      reduceMotion: getReduceMotionForAnimation(reduceMotion),
      onStart(nextAnimation, current, timestamp, previousAnimation) {
        const previous = previousAnimation as TimingAnimation | null;
        const canContinue =
          previous !== null &&
          previous !== undefined &&
          previous.type === 'timing' &&
          previous.toValue === nextAnimation.toValue &&
          previous.startTime !== 0;
        if (canContinue) {
          nextAnimation.startTime = previous.startTime;
          nextAnimation.startValue = previous.startValue;
          nextAnimation.progress = previous.progress;
          return;
        }
        nextAnimation.startTime = timestamp;
        const resolvedStart = current !== undefined ? current : nextAnimation.toValue;
        nextAnimation.startValue = resolvedStart;
        nextAnimation.current = resolvedStart;
      },
      onFrame(nextAnimation, timestamp) {
        const startValue = nextAnimation.startValue as number;
        const endValue = nextAnimation.toValue as number;
        if (duration === 0) {
          nextAnimation.current = endValue;
          nextAnimation.startTime = 0;
          nextAnimation.progress = 1;
          nextAnimation.__normalized = 1;
          return true;
        }
        if (timestamp < nextAnimation.startTime) {
          // A frame before the animation started: hold the start value and
          // rebase the timeline onto this frame.
          nextAnimation.startTime = timestamp;
          nextAnimation.current = nextAnimation.startValue;
          nextAnimation.progress = 0;
          nextAnimation.__normalized = 0;
          return false;
        }
        const progress = Math.min((timestamp - nextAnimation.startTime) / duration, 1);
        nextAnimation.progress = progress;
        if (progress >= 1) {
          nextAnimation.current = endValue;
          nextAnimation.startTime = 0;
          nextAnimation.__normalized = 1;
          return true;
        }
        const eased = nextAnimation.easing(progress);
        nextAnimation.current = startValue + (endValue - startValue) * eased;
        nextAnimation.__normalized = eased;
        return false;
      },
    };
    return animation;
  });
};

export const withTiming: withTimingType = withTimingImpl;

/* ------------------------------------------------------------------------- */
/* Spring                                                                     */
/* ------------------------------------------------------------------------- */

export const Reanimated3DefaultSpringConfig = {
  damping: 10,
  mass: 1,
  stiffness: 100,
} as const;

export const Reanimated3DefaultSpringConfigWithDuration = {
  duration: 1333,
  dampingRatio: 0.5,
} as const;

export const WigglySpringConfig = { damping: 90, mass: 4, stiffness: 900 } as const;
export const WigglySpringConfigWithDuration = { duration: 550, dampingRatio: 0.75 } as const;
export const GentleSpringConfig = { damping: 120, mass: 4, stiffness: 900 } as const;
export const GentleSpringConfigWithDuration = { duration: 550, dampingRatio: 1 } as const;
export const SnappySpringConfig = {
  damping: 110,
  mass: 4,
  stiffness: 900,
  overshootClamping: true,
} as const;
export const SnappySpringConfigWithDuration = {
  duration: 550,
  dampingRatio: 0.92,
  overshootClamping: true,
} as const;

export interface SpringConfig {
  mass?: number;
  overshootClamping?: boolean;
  energyThreshold?: number;
  velocity?: number;
  reduceMotion?: ReduceMotion;
  stiffness?: number;
  damping?: number;
  duration?: number;
  dampingRatio?: number;
  clamp?: { min?: number; max?: number };
}

export type WithSpringConfig = SpringConfig;

export interface SpringAnimation extends Animation<SpringAnimation> {
  current: AnimatableValue;
  toValue: AnimatableValue;
  velocity: number;
  lastTimestamp: Timestamp;
  startTimestamp: Timestamp;
  startValue: number;
  zeta: number;
  omega0: number;
  omega1: number;
  initialEnergy: number;
}

type withSpringType = <T extends AnimatableValue>(
  toValue: T,
  userConfig?: SpringConfig,
  callback?: AnimationCallback
) => T;

interface ResolvedSpringConfig {
  mass: number;
  stiffness: number;
  damping: number;
  velocity: number;
  overshootClamping: boolean;
  energyThreshold: number;
  clamp?: { min?: number; max?: number };
}

/**
 * Resolves user config into physical parameters.
 *
 * With `duration`/`dampingRatio` the stiffness is derived so the visible
 * duration matches the request (the documented factor of 1.5 accounts for a
 * spring's tail).
 */
export function resolveSpringConfig(config: SpringConfig): ResolvedSpringConfig {
  const errors: string[] = [];
  if (config.stiffness !== undefined && config.stiffness <= 0) {
    errors.push(`stiffness must be grater than zero but got ${config.stiffness}`);
  }
  if (config.mass !== undefined && config.mass <= 0) {
    errors.push(`mass must be grater than zero but got ${config.mass}`);
  }
  if (config.damping !== undefined && config.damping <= 0) {
    errors.push(`damping must be grater than zero but got ${config.damping}`);
  }
  if (config.duration !== undefined && config.duration < 0) {
    errors.push(`duration can't be negative, got ${config.duration}`);
  }
  if (errors.length > 0) {
    throw new Error(`[Reanimated] Invalid spring config, ${errors.join(', ')}`);
  }
  const mass = config.mass ?? DEFAULT_MASS;
  const overshootClamping = config.overshootClamping ?? false;
  const energyThreshold = config.energyThreshold ?? DEFAULT_ENERGY_THRESHOLD;
  const velocity = config.velocity ?? 0;
  if (config.duration !== undefined || config.dampingRatio !== undefined) {
    const duration = config.duration ?? DEFAULT_SPRING_DURATION;
    const dampingRatio = config.dampingRatio ?? 1;
    const zeta = Math.min(1, dampingRatio);
    // Settling factor for critically damped energy ratio E(t)/E(0) = 6e-9:
    // ((1 + u)^2 + u^2) * exp(-2u) = 6e-9 => u ≈ 12.36781.
    const uEnergy = 12.367809965767101;
    const durationScale = dampingRatio > 1 ? Math.pow(dampingRatio, 0.9461) : 1;
    const effectiveSeconds = Math.max(
      1e-6,
      ((duration * SPRING_DURATION_FACTOR) / 1000) * durationScale
    );
    const omega0 = uEnergy / effectiveSeconds;
    const stiffness = mass * omega0 * omega0;
    return {
      mass,
      stiffness,
      damping: 2 * zeta * Math.sqrt(mass * stiffness),
      velocity,
      overshootClamping,
      energyThreshold,
      clamp: config.clamp,
    };
  }
  return {
    mass,
    stiffness: config.stiffness ?? DEFAULT_STIFFNESS,
    damping: config.damping ?? DEFAULT_DAMPING,
    velocity,
    overshootClamping,
    energyThreshold,
    clamp: config.clamp,
  };
}

export function springEnergy(
  displacement: number,
  velocity: number,
  stiffness: number,
  mass: number
): number {
  return 0.5 * stiffness * displacement * displacement + 0.5 * mass * velocity * velocity;
}

const withSpringImpl = <T extends AnimatableValue>(
  toValue: T,
  userConfig?: SpringConfig,
  callback?: AnimationCallback
): T => {
  const reduceMotion = userConfig?.reduceMotion;
  return defineAnimatableAnimation<T>(toValue, () => {
    const config = resolveSpringConfig(userConfig ?? {});
    const zeta = config.damping / (2 * Math.sqrt(config.mass * config.stiffness));
    const omega0 = Math.sqrt(config.stiffness / config.mass);
    const omega1 = omega0 * Math.sqrt(Math.max(0, 1 - zeta * zeta));
    const animation: SpringAnimation = {
      current: toValue,
      toValue,
      velocity: config.velocity,
      lastTimestamp: 0,
      startTimestamp: 0,
      startValue: 0,
      zeta,
      omega0,
      omega1,
      initialEnergy: 0,
      callback,
      reduceMotion: getReduceMotionForAnimation(reduceMotion),
      onStart(nextAnimation, current, timestamp) {
        const startValue = typeof current === 'number' ? current : Number(current);
        const target = nextAnimation.toValue as number;
        nextAnimation.current = startValue as T;
        nextAnimation.startValue = startValue;
        nextAnimation.startTimestamp = timestamp;
        nextAnimation.lastTimestamp = timestamp;
        nextAnimation.velocity = config.velocity;
        nextAnimation.initialEnergy = springEnergy(
          startValue - target,
          nextAnimation.velocity,
          config.stiffness,
          config.mass
        );
        nextAnimation.__normalized = 0;
      },
      onFrame(nextAnimation, timestamp) {
        const target = nextAnimation.toValue as number;
        const elapsed = timestamp - nextAnimation.startTimestamp;
        if (elapsed < 0) {
          nextAnimation.current = nextAnimation.startValue;
          nextAnimation.__normalized = 0;
          return false;
        }
        const delta = Math.max(0, (timestamp - nextAnimation.lastTimestamp) / 1000);
        nextAnimation.lastTimestamp = timestamp;
        const x0 =
          (typeof nextAnimation.current === 'number'
            ? nextAnimation.current
            : Number(nextAnimation.current)) - target;
        const v0 = nextAnimation.velocity;
        let position: number;
        let velocity: number;
        if (Math.abs(nextAnimation.zeta - 1) < 1e-6) {
          const decay = Math.exp(-nextAnimation.omega0 * delta);
          position = (x0 + (v0 + nextAnimation.omega0 * x0) * delta) * decay;
          velocity = (v0 - nextAnimation.omega0 * (v0 + nextAnimation.omega0 * x0) * delta) * decay;
        } else if (nextAnimation.zeta < 1) {
          const envelope = Math.exp(-nextAnimation.zeta * nextAnimation.omega0 * delta);
          const cos = Math.cos(nextAnimation.omega1 * delta);
          const sin = Math.sin(nextAnimation.omega1 * delta);
          const c2 = (v0 + nextAnimation.zeta * nextAnimation.omega0 * x0) / nextAnimation.omega1;
          position = envelope * (x0 * cos + c2 * sin);
          velocity =
            -nextAnimation.zeta * nextAnimation.omega0 * position +
            envelope * (-x0 * nextAnimation.omega1 * sin + c2 * nextAnimation.omega1 * cos);
        } else {
          const root = nextAnimation.omega0 * Math.sqrt(nextAnimation.zeta * nextAnimation.zeta - 1);
          const envelope = Math.exp(-nextAnimation.zeta * nextAnimation.omega0 * delta);
          const cosh = Math.cosh(root * delta);
          const sinh = Math.sinh(root * delta);
          const c2 = (v0 + nextAnimation.zeta * nextAnimation.omega0 * x0) / root;
          position = envelope * (x0 * cosh + c2 * sinh);
          velocity =
            -nextAnimation.zeta * nextAnimation.omega0 * position +
            envelope * root * (x0 * sinh + c2 * cosh);
        }
        nextAnimation.velocity = velocity;
        let current = target + position;
        if (config.clamp !== undefined) {
          if (config.clamp.min !== undefined) {
            current = Math.max(current, config.clamp.min);
          }
          if (config.clamp.max !== undefined) {
            current = Math.min(current, config.clamp.max);
          }
        }
        if (config.overshootClamping && (current - target) * (nextAnimation.startValue - target) < 0) {
          current = target;
        }
        nextAnimation.current = current;
        nextAnimation.__normalized = normalizeProgress(
          current,
          nextAnimation.startValue,
          target
        );
        const energy = springEnergy(
          current - target,
          nextAnimation.velocity,
          config.stiffness,
          config.mass
        );
        if (delta > 0 && energy <= nextAnimation.initialEnergy * config.energyThreshold) {
          nextAnimation.current = target;
          nextAnimation.__normalized = 1;
          nextAnimation.startTimestamp = 0;
          return true;
        }
        return false;
      },
    };
    return animation;
  });
};

export const withSpring: withSpringType = withSpringImpl;

/* ------------------------------------------------------------------------- */
/* Decay                                                                      */
/* ------------------------------------------------------------------------- */

export type DecayConfig = {
  deceleration?: number;
  velocity?: number;
  clamp?: number[];
  rubberBandEffect?: boolean;
  rubberBandFactor?: number;
  velocityFactor?: number;
  reduceMotion?: ReduceMotion;
};

export type WithDecayConfig = DecayConfig;

type withDecayType = (userConfig: DecayConfig, callback?: AnimationCallback) => number;

const withDecayImpl: withDecayType = (userConfig, callback) => {
  const startValue = 0;
  return defineAnimatableAnimation<AnimationObject>(startValue, () => {
    const deceleration = userConfig.deceleration ?? DEFAULT_DECELERATION;
    const velocity = userConfig.velocity ?? 0;
    const velocityFactor = userConfig.velocityFactor ?? 1;
    const clampRange = userConfig.clamp;
    const rubberBandFactor = userConfig.rubberBandFactor ?? DEFAULT_RUBBER_BAND_FACTOR;
    const animation: AnimationObject = {
      current: startValue,
      toValue: 0,
      velocity,
      callback,
      reduceMotion: getReduceMotionForAnimation(userConfig.reduceMotion),
      onStart(nextAnimation, current, timestamp) {
        const start = typeof current === 'number' ? current : Number(current) || 0;
        nextAnimation.startValue = start;
        nextAnimation.current = start;
        nextAnimation.startTime = timestamp;
        nextAnimation.lastTimestamp = timestamp;
        nextAnimation.velocity = velocity;
        nextAnimation.__normalized = 0;
      },
      onFrame(nextAnimation, timestamp) {
        const startTime = nextAnimation.startTime as number;
        const lastTs = (nextAnimation.lastTimestamp as number) ?? startTime;
        const elapsed = timestamp - startTime;
        const dt = Math.max(0, timestamp - lastTs);
        nextAnimation.lastTimestamp = timestamp;
        if (elapsed < 0) {
          nextAnimation.current = nextAnimation.startValue;
          return false;
        }
        const prevPos = nextAnimation.current as number;
        const rbState = nextAnimation as unknown as {
          __rubberBandBound?: number;
        };
        if (
          clampRange !== undefined &&
          clampRange.length === 2 &&
          userConfig.rubberBandEffect &&
          rbState.__rubberBandBound !== undefined
        ) {
          const [min, max] = clampRange;
          if (prevPos >= min && prevPos <= max) {
            nextAnimation.current = rbState.__rubberBandBound;
            nextAnimation.toValue = rbState.__rubberBandBound;
            nextAnimation.velocity = 0;
            nextAnimation.startTime = 0;
            return true;
          }
        }
        let springAccel = 0;
        let prevOvershoot = 0;
        if (clampRange !== undefined && clampRange.length === 2 && userConfig.rubberBandEffect) {
          const [min, max] = clampRange;
          if (prevPos < min) {
            prevOvershoot = min - prevPos;
            springAccel = prevOvershoot * rubberBandFactor;
            rbState.__rubberBandBound = min;
          } else if (prevPos > max) {
            prevOvershoot = max - prevPos;
            springAccel = prevOvershoot * rubberBandFactor;
            rbState.__rubberBandBound = max;
          }
        }
        const kv = Math.exp(-(1 - deceleration) * (elapsed / 10));
        const currentVelocity = (nextAnimation.velocity as number) * kv + springAccel;
        const position = prevPos + (currentVelocity * velocityFactor * dt) / 1000;
        if (clampRange !== undefined && clampRange.length === 2) {
          const [min, max] = clampRange;
          if (!userConfig.rubberBandEffect) {
            if (position < min) {
              nextAnimation.current = min;
              nextAnimation.toValue = min;
              nextAnimation.velocity = 0;
              nextAnimation.startTime = 0;
              return true;
            }
            if (position > max) {
              nextAnimation.current = max;
              nextAnimation.toValue = max;
              nextAnimation.velocity = 0;
              nextAnimation.startTime = 0;
              return true;
            }
          } else {
            if (position < min) {
              rbState.__rubberBandBound = min;
            } else if (position > max) {
              rbState.__rubberBandBound = max;
            }
          }
          nextAnimation.toValue = position;
        }
        nextAnimation.velocity = currentVelocity;
        nextAnimation.current = position;
        nextAnimation.__normalized = normalizeProgress(
          position,
          nextAnimation.startValue as number,
          (nextAnimation.toValue as number) ?? position
        );
        let curOvershoot = 0;
        if (clampRange !== undefined && clampRange.length === 2 && userConfig.rubberBandEffect) {
          const [min, max] = clampRange;
          if (position < min) curOvershoot = min - position;
          else if (position > max) curOvershoot = max - position;
        }
        if (
          !Number.isFinite(currentVelocity) ||
          (Math.abs(currentVelocity) < 1 && Math.abs(curOvershoot) < 0.5)
        ) {
          if (clampRange !== undefined && clampRange.length === 2 && userConfig.rubberBandEffect) {
            const [min, max] = clampRange;
            if (position < min) nextAnimation.current = min;
            else if (position > max) nextAnimation.current = max;
          }
          nextAnimation.startTime = 0;
          return true;
        }
        if (elapsed > MAX_ANIMATION_STEPS) {
          return true;
        }
        return false;
      },
    };
    return animation;
  }) as unknown as number;
};

export const withDecay: withDecayType = withDecayImpl;

/* ------------------------------------------------------------------------- */
/* Higher-order modifiers                                                     */
/* ------------------------------------------------------------------------- */

export interface DelayAnimation extends Animation<DelayAnimation>, HigherOrderAnimation {
  startTime: Timestamp;
  started: boolean;
  previousAnimation: DelayAnimation | null;
  current: AnimatableValue;
}

type withDelayType = <T extends AnimatableValue>(
  delayMs: number,
  delayedAnimation: T,
  reduceMotion?: ReduceMotion
) => T;

const withDelayImpl = <T extends AnimatableValue>(
  delayMs: number,
  delayedAnimation: T,
  reduceMotion?: ReduceMotion
): T => {
  const animation = delayedAnimation as unknown as AnimationObject;
  const wrapped: AnimationObject & HigherOrderAnimation = {
    ...animation,
    isHigherOrder: true,
    reduceMotion: getReduceMotionForAnimation(reduceMotion) ?? animation.reduceMotion,
    onStart(nextAnimation, current, timestamp, previousAnimation) {
      const delayed = nextAnimation as DelayAnimation;
      delayed.startTime = timestamp;
      delayed.started = false;
      delayed.current = (current !== undefined ? current : animation.toValue) as AnimatableValue;
      delayed.previousAnimation = previousAnimation as DelayAnimation;
    },
    onFrame(nextAnimation, timestamp) {
      const delayed = nextAnimation as DelayAnimation;
      if (!delayed.started) {
        if (timestamp - delayed.startTime < delayMs) {
          return false;
        }
        delayed.started = true;
        animation.onStart(
          animation,
          delayed.current,
          delayed.startTime + delayMs,
          delayed.previousAnimation
        );
      }
      const finished = animation.onFrame(animation, timestamp);
      delayed.current = animation.current as never;
      delayed.__normalized = animation.__normalized;
      const innerStep = animation as unknown as { __stepCompleted?: boolean };
      if (innerStep.__stepCompleted) {
        (delayed as unknown as { __stepCompleted?: boolean }).__stepCompleted = true;
        innerStep.__stepCompleted = false;
      }
      return finished;
    },
  };
  return wrapped as unknown as T;
};

export const withDelay: withDelayType = withDelayImpl;

export interface RepeatAnimation extends Animation<RepeatAnimation>, HigherOrderAnimation {
  reps: number;
  startValue: AnimatableValue;
  toValue?: AnimatableValue;
  previousAnimation?: RepeatAnimation;
}

type withRepeatType = <T extends AnimatableValue>(
  animation: T,
  numberOfReps?: number,
  reverse?: boolean,
  callback?: AnimationCallback,
  reduceMotion?: ReduceMotion
) => T;

const INFINITE_REPS = -1;

const withRepeatImpl = <T extends AnimatableValue>(
  animation: T,
  numberOfReps = 2,
  reverse = false,
  callback?: AnimationCallback,
  reduceMotion?: ReduceMotion
): T => {
  const inner = animation as unknown as AnimationObject;
  const infinite = numberOfReps === INFINITE_REPS || !Number.isFinite(numberOfReps);
  const wrapped: AnimationObject & HigherOrderAnimation = {
    ...inner,
    isHigherOrder: true,
    callback,
    reduceMotion: getReduceMotionForAnimation(reduceMotion) ?? inner.reduceMotion,
    onStart(nextAnimation, current, timestamp, previousAnimation) {
      const repeat = nextAnimation as RepeatAnimation;
      if (repeat.reps === undefined) {
        repeat.reps = 0;
      }
      repeat.startValue = current;
      repeat.toValue = inner.toValue;
      inner.onStart(inner, current, timestamp, previousAnimation);
    },
    onFrame(nextAnimation, timestamp) {
      const repeat = nextAnimation as RepeatAnimation;
      const finished = inner.onFrame(inner, timestamp);
      repeat.current = inner.current;
      repeat.__normalized = inner.__normalized;
      if (!finished) {
        return false;
      }
      inner.callback?.(true, inner.current as never);
      repeat.reps += 1;
      if (!infinite && repeat.reps >= numberOfReps) {
        return true;
      }
      const shouldReverse = reverse && repeat.reps % 2 === 1;
      const originalTarget = repeat.toValue;
      const nextStart = shouldReverse ? originalTarget : repeat.startValue;
      const nextTarget = shouldReverse ? repeat.startValue : originalTarget;
      inner.toValue = nextTarget;
      inner.onStart(inner, nextStart, timestamp, null);
      repeat.current = inner.current;
      return false;
    },
  };
  return wrapped as unknown as T;
};

export const withRepeat: withRepeatType = withRepeatImpl;

export interface SequenceAnimation extends Animation<SequenceAnimation>, HigherOrderAnimation {
  animationIndex: number;
}

/** Runs animations one after another. */
export function withSequence<T extends AnimatableValue>(
  _reduceMotion: ReduceMotion,
  ...animations: T[]
): T;
export function withSequence<T extends AnimatableValue>(...animations: T[]): T;
export function withSequence<T extends AnimatableValue>(
  ...args: unknown[]
): T {
  const hasReduceMotion = typeof args[0] === 'string' && args.length > 1;
  const reduceMotion = hasReduceMotion ? (args[0] as ReduceMotion) : undefined;
  const animations = (hasReduceMotion ? args.slice(1) : args) as unknown as AnimationObject[];
  const first = animations[0];
  const wrapped: AnimationObject & HigherOrderAnimation = {
    ...first,
    isHigherOrder: true,
    reduceMotion: getReduceMotionForAnimation(reduceMotion) ?? first?.reduceMotion,
    callback(finished?: boolean, current?: AnimatableValue) {
      if (finished) {
        return;
      }
      const seq = wrapped as unknown as SequenceAnimation;
      const startIdx = typeof seq.animationIndex === 'number' ? seq.animationIndex : 0;
      for (let i = startIdx; i < animations.length; i += 1) {
        dispatchAnimationCallback(animations[i]?.callback, false, current as AnimatableValue);
      }
    },
    onStart(nextAnimation, current, timestamp, previousAnimation) {
      const sequence = nextAnimation as SequenceAnimation;
      sequence.animationIndex = 0;
      if (first !== undefined) {
        first.onStart(first, current, timestamp, previousAnimation);
        nextAnimation.current = first.current;
        nextAnimation.__normalized = first.__normalized;
      }
    },
    onFrame(nextAnimation, timestamp) {
      const sequence = nextAnimation as SequenceAnimation;
      const active = animations[sequence.animationIndex];
      if (active === undefined) {
        return true;
      }
      const finished = active.onFrame(active, timestamp);
      nextAnimation.current = active.current;
      nextAnimation.__normalized = active.__normalized;
      if (!finished) {
        return false;
      }
      active.finished = true;
      (nextAnimation as unknown as { __stepCompleted?: boolean }).__stepCompleted = true;
      const stepCb = active.callback;
      const stepVal = active.current;
      if (typeof stepCb === 'function') {
        if (!IS_JEST && !isMockedAnimationTimer()) {
          setTimeout(() => {
            dispatchAnimationCallback(stepCb, true, stepVal as AnimatableValue);
          }, 4);
        } else if (!IS_JEST) {
          enqueueAfterTick(() => {
            dispatchAnimationCallback(stepCb, true, stepVal as AnimatableValue);
          });
        } else {
          dispatchAnimationCallback(stepCb, true, stepVal as AnimatableValue);
        }
      }
      sequence.animationIndex += 1;
      const next = animations[sequence.animationIndex];
      if (next === undefined) {
        return true;
      }
      next.onStart(next, active.current, timestamp, null);
      nextAnimation.current = next.current;
      return false;
    },
  };
  return wrapped as unknown as T;
}

export interface ClampAnimation extends Animation<AnimationObject>, HigherOrderAnimation {
  current: AnimatableValue;
}

type withClampType = <T extends number | string>(
  config: { min?: T; max?: T },
  clampedAnimation: T
) => T;

const withClampImpl = <T extends number | string>(
  config: { min?: T; max?: T },
  clampedAnimation: T
): T => {
  const inner = clampedAnimation as unknown as AnimationObject;
  const wrapped: AnimationObject & HigherOrderAnimation = {
    ...inner,
    isHigherOrder: true,
    onStart(nextAnimation, current, timestamp, previousAnimation) {
      inner.onStart(inner, current, timestamp, previousAnimation);
    },
    onFrame(nextAnimation, timestamp) {
      const finished = inner.onFrame(inner, timestamp);
      nextAnimation.current = clampValue(inner.current, config);
      nextAnimation.__normalized = inner.__normalized;
      return finished;
    },
  };
  return wrapped as unknown as T;
};

function clampValue<T extends number | string>(value: unknown, config: { min?: T; max?: T }): unknown {
  if (typeof value === 'number') {
    let clamped = value;
    if (typeof config.min === 'number') {
      clamped = Math.max(clamped, config.min);
    }
    if (typeof config.max === 'number') {
      clamped = Math.min(clamped, config.max);
    }
    return clamped;
  }
  return value;
}

export const withClamp: withClampType = withClampImpl;

/* ------------------------------------------------------------------------- */
/* Style animations                                                           */
/* ------------------------------------------------------------------------- */

function styleHasAnimations(style: unknown): boolean {
  if (isAnimationObject(style)) {
    return true;
  }
  if (style === null || typeof style !== 'object') {
    return false;
  }
  for (const value of Object.values(style as Record<string, unknown>)) {
    if (styleHasAnimations(value)) {
      return true;
    }
  }
  return false;
}

function startStyleAnimations(style: unknown, current: unknown, timestamp: Timestamp): void {
  if (isAnimationObject(style)) {
    style.onStart(style, current, timestamp, null);
    return;
  }
  if (style === null || typeof style !== 'object') {
    return;
  }
  const currentRecord = isRecord(current) ? current : {};
  for (const [key, value] of Object.entries(style as Record<string, unknown>)) {
    startStyleAnimations(value, currentRecord[key], timestamp);
  }
}

function stepStyleAnimations(
  style: unknown,
  timestamp: Timestamp,
  stepOut?: { completed: boolean }
): boolean {
  if (isAnimationObject(style)) {
    if (style.finished) {
      return true;
    }
    const stepFlag = style as unknown as { __stepCompleted?: boolean };
    stepFlag.__stepCompleted = false;
    const done = style.onFrame(style, timestamp);
    if (stepFlag.__stepCompleted && stepOut !== undefined) {
      stepOut.completed = true;
      stepFlag.__stepCompleted = false;
    }
    if (done) {
      style.finished = true;
      if (!('animationIndex' in style) && typeof style.callback === 'function') {
        const cb = style.callback;
        const val = style.current;
        if ('__uiCallbackProxy' in cb) {
          cb(true, val as never);
        } else if ('__workletHash' in cb) {
          const g = globalThis as unknown as { __workletsModuleProxy?: unknown };
          const worklets =
            g.__workletsModuleProxy !== undefined
              ? tryRequire<{
                  scheduleOnUI?: (fn: unknown, ...a: unknown[]) => void;
                }>('react-native-worklets')
              : null;
          if (worklets !== null && typeof worklets.scheduleOnUI === 'function') {
            worklets.scheduleOnUI(cb, true, val);
          } else {
            cb(true, val as never);
          }
        }
      }
    }
    return done;
  }
  if (style === null || typeof style !== 'object') {
    return true;
  }
  let allFinished = true;
  for (const value of Object.values(style as Record<string, unknown>)) {
    if (!stepStyleAnimations(value, timestamp, stepOut)) {
      allFinished = false;
    }
  }
  return allFinished;
}

function materializeStyle(style: unknown, current: unknown): unknown {
  if (isAnimationObject(style)) {
    return style.current;
  }
  if (style === null || typeof style !== 'object' || Array.isArray(style)) {
    return style;
  }
  const currentRecord = isRecord(current) ? current : {};
  const result: Record<string, unknown> = {};
  for (const [key, value] of Object.entries(style as Record<string, unknown>)) {
    result[key] = materializeStyle(value, currentRecord[key]);
  }
  return result;
}

/**
 * Wraps a style whose leaves are animations into a single style animation.
 */
export function withStyleAnimation(
  styleAnimations: unknown,
  callback?: (finished: boolean) => void,
  startFromPreviousAnimation = false
): StyleLayoutAnimation {
  const animation: StyleLayoutAnimation = {
    current: {},
    styleAnimations,
    isHigherOrder: true,
    onStart(nextAnimation, value, now) {
      const current =
        startFromPreviousAnimation && isRecord(nextAnimation.current)
          ? (nextAnimation.current as StyleProps)
          : isRecord(value)
            ? (value as StyleProps)
            : {};
      const startTime = typeof now === 'number' && Number.isFinite(now) ? now : Date.now();
      startStyleAnimations(styleAnimations, current, startTime);
      nextAnimation.current = materializeStyle(styleAnimations, current) as StyleProps;
    },
    onFrame(nextAnimation, timestamp) {
      const stepOut = { completed: false };
      const finished = stepStyleAnimations(styleAnimations, timestamp, stepOut);
      if (stepOut.completed) {
        (nextAnimation as unknown as { __stepCompleted?: boolean }).__stepCompleted = true;
      }
      nextAnimation.current = materializeStyle(styleAnimations, nextAnimation.current) as StyleProps;
      return finished;
    },
    callback: callback as unknown as AnimationCallback | undefined,
  };
  return animation;
}

/** True when a style (recursively) contains at least one animation. */
export function hasStyleAnimations(style: unknown): boolean {
  return styleHasAnimations(style);
}

export { isAnimationObject };
export function warnAboutInvalidAnimation(): void {
  logger.warnOnce(
    'An animation was started on a shared value that is already animated. The previous animation was cancelled.',
    1
  );
}
