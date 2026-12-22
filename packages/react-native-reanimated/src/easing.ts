/**
 * The `Easing` module.
 *
 * Every function here is pure and worklet-safe: no allocation per call beyond
 * the closures created when the easing is constructed, and no dependency on the
 * host runtime.
 */
import type { EasingFunction, EasingFunctionFactory } from './commonTypes';
import type { UiEasingSpec } from './internal/uiEngine';

export const EasingNameSymbol = Symbol('ReanimatedEasingName');

type NamedEasing = EasingFunction & {
  [EasingNameSymbol]?: string;
  __uiEasingSpec?: UiEasingSpec;
};

function named(easing: EasingFunction, name: string, spec?: UiEasingSpec): NamedEasing {
  const namedEasing = easing as NamedEasing;
  namedEasing[EasingNameSymbol] = name;
  if (spec !== undefined) {
    namedEasing.__uiEasingSpec = spec;
  }
  return namedEasing;
}

/** `f(t) = t`. */
function linear(t: number): number {
  'worklet';
  return t;
}

/**
 * Evaluates a CSS-style cubic bezier between (0,0) and (1,1).
 *
 * `x(t)` is inverted with a bisection search, which is branch-free in the
 * number of iterations, so results are bit-for-bit reproducible across
 * platforms (matters for the deterministic simulation harness).
 */
function cubicBezierEasing(x1: number, y1: number, x2: number, y2: number): EasingFunction {
  'worklet';
  const curveX = (t: number): number => {
    const inverse = 1 - t;
    return 3 * inverse * inverse * t * x1 + 3 * inverse * t * t * x2 + t * t * t;
  };
  const curveY = (t: number): number => {
    const inverse = 1 - t;
    return 3 * inverse * inverse * t * y1 + 3 * inverse * t * t * y2 + t * t * t;
  };
  const BEZIER_ITERATIONS = 24;
  const BEZIER_EPSILON = 1e-6;
  return (x: number): number => {
    'worklet';
    if (x <= 0) {
      return 0;
    }
    if (x >= 1) {
      return 1;
    }
    let low = 0;
    let high = 1;
    let mid = x;
    for (let iteration = 0; iteration < BEZIER_ITERATIONS; iteration += 1) {
      const estimate = curveX(mid);
      if (Math.abs(estimate - x) < BEZIER_EPSILON) {
        break;
      }
      if (estimate < x) {
        low = mid;
      } else {
        high = mid;
      }
      mid = (low + high) / 2;
    }
    return curveY(mid);
  };
}

const easeCurve = cubicBezierEasing(0.42, 0, 1, 1);

/** `cubic-bezier(.42,0,1,1)` — a simple inertial interaction. */
function ease(t: number): number {
  'worklet';
  return easeCurve(t);
}

/** `f(t) = t * t`. */
function quad(t: number): number {
  'worklet';
  return t * t;
}

/** `f(t) = t * t * t`. */
function cubic(t: number): number {
  'worklet';
  return t * t * t;
}

/** `f(t) = t^power`. */
function poly(power: number): EasingFunction {
  'worklet';
  const fn = (t: number): number => {
    'worklet';
    return Math.pow(t, power);
  };
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return fn;
  }
  return named(fn, `poly(${power})`, { kind: 'poly', n: power });
}

/** `f(t) = 1 - cos(t * pi / 2)`. */
function sin(t: number): number {
  'worklet';
  return 1 - Math.cos((t * Math.PI) / 2);
}

/** `f(t) = 1 - sqrt(1 - t * t)`. */
function circle(t: number): number {
  'worklet';
  return 1 - Math.sqrt(1 - t * t);
}

/** `f(t) = 2^(10 * (t - 1))`. */
function exp(t: number): number {
  'worklet';
  return Math.pow(2, 10 * (t - 1));
}

/** A decaying cosine, overshooting `bounciness` times. */
function elastic(bounciness = 1): EasingFunction {
  'worklet';
  const period = bounciness * Math.PI;
  const fn = (t: number): number => {
    'worklet';
    return 1 - Math.pow(Math.cos((t * Math.PI) / 2), 3) * Math.cos(t * period);
  };
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return fn;
  }
  return named(fn, 'elastic', { kind: 'elastic', n: bounciness });
}

/** Pulls back before moving forward. */
function back(s = 1.70158): (t: number) => number {
  'worklet';
  const fn = (t: number): number => {
    'worklet';
    return t * t * ((s + 1) * t - s);
  };
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return fn;
  }
  return named(fn, 'back', { kind: 'back', n: s });
}

/** Four-segment bounce. */
function bounce(t: number): number {
  'worklet';
  if (t < 1 / 2.75) {
    return 7.5625 * t * t;
  }
  if (t < 2 / 2.75) {
    const shifted = t - 1.5 / 2.75;
    return 7.5625 * shifted * shifted + 0.75;
  }
  if (t < 2.5 / 2.75) {
    const shifted = t - 2.25 / 2.75;
    return 7.5625 * shifted * shifted + 0.9375;
  }
  const shifted = t - 2.625 / 2.75;
  return 7.5625 * shifted * shifted + 0.984375;
}

function bezier(x1: number, y1: number, x2: number, y2: number): EasingFunctionFactory {
  'worklet';
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return {
      factory: () => cubicBezierEasing(x1, y1, x2, y2),
      bezier: [x1, y1, x2, y2],
    };
  }
  return {
    factory: () =>
      named(cubicBezierEasing(x1, y1, x2, y2), `bezier(${x1}, ${y1}, ${x2}, ${y2})`, {
        kind: 'bezier',
        x1,
        y1,
        x2,
        y2,
      }),
    bezier: [x1, y1, x2, y2],
  };
}

function bezierFn(x1: number, y1: number, x2: number, y2: number): (x: number) => number {
  'worklet';
  const fn = cubicBezierEasing(x1, y1, x2, y2);
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return fn;
  }
  return named(fn, `bezier(${x1}, ${y1}, ${x2}, ${y2})`, {
    kind: 'bezier',
    x1,
    y1,
    x2,
    y2,
  });
}

function in_(easing: EasingFunction): EasingFunction {
  'worklet';
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return easing;
  }
  const inner = (easing as NamedEasing).__uiEasingSpec;
  return named(easing, `${nameOf(easing)}.in`, inner ? { kind: 'in', inner } : undefined);
}

function out(easing: EasingFunction): EasingFunction {
  'worklet';
  const fn = (t: number): number => {
    'worklet';
    return 1 - easing(1 - t);
  };
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return fn;
  }
  const inner = (easing as NamedEasing).__uiEasingSpec;
  return named(fn, `${nameOf(easing)}.out`, inner ? { kind: 'out', inner } : undefined);
}

function inOut(easing: EasingFunction): EasingFunction {
  'worklet';
  const fn = (t: number): number => {
    'worklet';
    if (t < 0.5) {
      return easing(t * 2) / 2;
    }
    return 1 - easing((1 - t) * 2) / 2;
  };
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return fn;
  }
  const inner = (easing as NamedEasing).__uiEasingSpec;
  return named(fn, `${nameOf(easing)}.inOut`, inner ? { kind: 'inOut', inner } : undefined);
}

function nameOf(easing: EasingFunction): string {
  return (easing as NamedEasing)[EasingNameSymbol] ?? 'easing';
}

/** Discretises a progress value into `n` steps. */
function steps(n = 10, roundToNextStep = true): EasingFunction {
  'worklet';
  const stepCount = Math.max(1, Math.floor(n));
  const fn = (t: number): number => {
    'worklet';
    const clamped = Math.min(Math.max(t, 0), 1);
    const step = clamped * stepCount;
    const index = roundToNextStep ? Math.ceil(step) : Math.floor(step);
    return Math.min(index, stepCount) / stepCount;
  };
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
    return fn;
  }
  return named(fn, `steps(${stepCount})`, { kind: 'steps', n: stepCount, roundToNextStep });
}

export const Easing = {
  linear: named(linear, 'linear', { kind: 'linear' }),
  ease: named(ease, 'ease', { kind: 'bezier', x1: 0.42, y1: 0, x2: 1, y2: 1 }),
  quad: named(quad, 'quad', { kind: 'quad' }),
  cubic: named(cubic, 'cubic', { kind: 'cubic' }),
  poly,
  sin: named(sin, 'sin', { kind: 'sin' }),
  circle: named(circle, 'circle', { kind: 'circle' }),
  exp: named(exp, 'exp', { kind: 'exp' }),
  elastic,
  back,
  bounce: named(bounce, 'bounce', { kind: 'bounce' }),
  bezier,
  bezierFn,
  steps,
  in: in_,
  out,
  inOut,
};

/** Extracts a serializable UI easing spec when available. */
export function extractUiEasingSpec(
  easing?: EasingFunction | EasingFunctionFactory
): UiEasingSpec | undefined {
  if (easing === undefined || easing === null) {
    return undefined;
  }
  if (typeof easing === 'object' && Array.isArray((easing as { bezier?: unknown }).bezier)) {
    const b = (easing as { bezier: number[] }).bezier;
    return { kind: 'bezier', x1: b[0], y1: b[1], x2: b[2], y2: b[3] };
  }
  const resolved = resolveEasing(easing);
  return (resolved as NamedEasing).__uiEasingSpec;
}

/** Resolves either an easing function or an easing factory to a function. */
export function resolveEasing(
  easing: EasingFunction | EasingFunctionFactory
): EasingFunction {
  if (typeof easing === 'function') {
    return easing;
  }
  if (easing !== null && typeof easing === 'object' && typeof easing.factory === 'function') {
    return easing.factory();
  }
  return linear;
}

export { cubicBezierEasing };
