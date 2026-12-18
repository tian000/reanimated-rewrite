/**
 * CSS animations and transitions surface (`css.*`).
 *
 * The styles themselves are evaluated by the host view; this module owns the
 * JavaScript-visible part: timing functions, keyframes rules and the `css.create`
 * registry used to type style objects.
 */
import { createCSSAnimatedComponent } from './createAnimatedComponent';

/** CSS `linear()` control point. */
export type ControlPoint = number | [number, ...`${number}%`[]];

export type StepsModifier = 'jump-start' | 'start' | 'jump-end' | 'end' | 'jump-none' | 'jump-both';

export type PredefinedTimingFunction =
  | 'linear'
  | 'ease'
  | 'ease-in'
  | 'ease-out'
  | 'ease-in-out'
  | 'step-start'
  | 'step-end';

export interface Point {
  x: number;
  y: number;
}

export type NormalizedCubicBezierEasing = {
  name: string;
  x1: number;
  y1: number;
  x2: number;
  y2: number;
};

export type NormalizedLinearEasing = { name: string; points: Point[] };
export type NormalizedStepsEasing = { name: string; points: Point[] };

export type NormalizedCSSTimingFunction =
  | PredefinedTimingFunction
  | NormalizedCubicBezierEasing
  | NormalizedLinearEasing
  | NormalizedStepsEasing;

export interface ParametrizedTimingFunction {
  toString(): string;
  normalize(): NormalizedCSSTimingFunction;
}

const MAX_STEPS = 1000;

export const ERROR_MESSAGES = {
  invalidCoordinate: (coordinate: string, value: number): string =>
    `Invalid ${coordinate} coordinate: ${value}. Coordinates must be finite numbers.`,
  invalidPointsCount: (): string =>
    'linear() requires at least two control points (the first and last one).',
  invalidInputProgressValue: (inputProgress: string | number): string =>
    `Invalid input progress value: ${String(inputProgress)}.`,
  invalidStepsNumber: (stepsNumber: number): string =>
    `Invalid steps() count: ${stepsNumber}. Expected a positive integer.`,
};

export const WARN_MESSAGES = {
  inputProgressLessThanPrecedingPoint: (x: number, precedingX: number): string =>
    `linear() input progress ${x} is lower than the preceding point's ${precedingX}.`,
};

/** `cubic-bezier(x1, y1, x2, y2)` timing function. */
export class CubicBezierEasing implements ParametrizedTimingFunction {
  static readonly easingName = 'cubicBezier';

  readonly x1: number;

  readonly y1: number;

  readonly x2: number;

  readonly y2: number;

  constructor(x1: number, y1: number, x2: number, y2: number) {
    this.x1 = x1;
    this.y1 = y1;
    this.x2 = x2;
    this.y2 = y2;
  }

  toString(): string {
    return `cubic-bezier(${this.x1}, ${this.y1}, ${this.x2}, ${this.y2})`;
  }

  normalize(): NormalizedCubicBezierEasing {
    return {
      name: CubicBezierEasing.easingName,
      x1: this.x1,
      y1: this.y1,
      x2: this.x2,
      y2: this.y2,
    };
  }
}

/** CSS `linear(...)` timing function. */
export class LinearEasing implements ParametrizedTimingFunction {
  static readonly easingName = 'linear';

  readonly points: ControlPoint[];

  constructor(points: ControlPoint[]) {
    this.points = points;
  }

  toString(): string {
    return `linear(${this.points.map(formatControlPoint).join(', ')})`;
  }

  normalize(): NormalizedLinearEasing {
    return { name: LinearEasing.easingName, points: this.canonicalize() };
  }

  /** Assigns explicit `x` positions to points written without one. */
  private canonicalize(): Point[] {
    const parsed = this.points.map((point, index) => {
      if (typeof point === 'number') {
        return { y: point, x: null as number | null, index };
      }
      const [y, ...positions] = point;
      const x = positions.length > 0 ? Number.parseFloat(positions[positions.length - 1]) / 100 : null;
      return { y, x, index };
    });
    const lastIndex = parsed.length - 1;
    let previousX = 0;
    const points: Point[] = [];
    for (let i = 0; i < parsed.length; i += 1) {
      const entry = parsed[i];
      const implicit = lastIndex === 0 ? 1 : i / lastIndex;
      let x = entry.x ?? implicit;
      if (i === 0) {
        x = entry.x ?? 0;
      } else if (i === lastIndex) {
        x = entry.x ?? 1;
      }
      if (x < previousX) {
        x = previousX;
      }
      previousX = x;
      points.push({ x, y: entry.y });
    }
    return points;
  }
}

/** CSS `steps(n, modifier)` timing function. */
export class StepsEasing implements ParametrizedTimingFunction {
  static readonly easingName = 'steps';

  readonly stepsNumber: number;

  readonly modifier: StepsModifier;

  constructor(stepsNumber: number, modifier: StepsModifier = 'end') {
    if (!Number.isInteger(stepsNumber) || stepsNumber < 1 || stepsNumber > MAX_STEPS) {
      throw new Error(ERROR_MESSAGES.invalidStepsNumber(stepsNumber));
    }
    this.stepsNumber = stepsNumber;
    this.modifier = modifier;
  }

  toString(): string {
    return `steps(${this.stepsNumber}, ${this.modifier})`;
  }

  normalize(): NormalizedStepsEasing | 'linear' {
    const count = this.stepsNumber;
    const jump = normalizeModifier(this.modifier);
    if (jump === 'none' && count === 1) {
      return 'linear';
    }
    const points: Point[] = [{ x: 0, y: 0 }];
    for (let step = 0; step < count; step += 1) {
      const start = step / count;
      const end = (step + 1) / count;
      const output = nextOutput(jump, step, count);
      points.push({ x: start, y: output });
      if (end < 1) {
        points.push({ x: end, y: output });
      }
    }
    points.push({ x: 1, y: 1 });
    return { name: StepsEasing.easingName, points };
  }
}

function normalizeModifier(
  modifier: StepsModifier
): 'start' | 'end' | 'none' | 'both' {
  switch (modifier) {
    case 'jump-start':
    case 'start':
      return 'start';
    case 'jump-none':
      return 'none';
    case 'jump-both':
      return 'both';
    case 'jump-end':
    case 'end':
      return 'end';
    default:
      return 'end';
  }
}

function nextOutput(jump: 'start' | 'end' | 'none' | 'both', step: number, count: number): number {
  if (jump === 'start') {
    return (step + 1) / count;
  }
  if (jump === 'none') {
    return step / (count - 1);
  }
  if (jump === 'both') {
    return (step + 1) / (count + 1);
  }
  return step / count;
}

function formatControlPoint(point: ControlPoint): string {
  if (typeof point === 'number') {
    return String(point);
  }
  return point.join(' ');
}

/** Builds a CSS `cubic-bezier()` timing function. */
export function cubicBezier(x1: number, y1: number, x2: number, y2: number): CubicBezierEasing {
  return new CubicBezierEasing(x1, y1, x2, y2);
}

/** Builds a CSS `steps()` timing function. */
export function steps(stepsNumber: number, modifier?: StepsModifier): StepsEasing {
  return new StepsEasing(stepsNumber, modifier);
}

/** Builds a CSS `linear()` timing function. */
export function linear(...points: ControlPoint[]): LinearEasing {
  if (points.length < 2) {
    throw new Error(ERROR_MESSAGES.invalidPointsCount());
  }
  return new LinearEasing(points);
}

/* ------------------------------------------------------------------------- */
/* Stylesheets                                                                */
/* ------------------------------------------------------------------------- */

export interface CSSKeyframesRule {
  readonly cssRules: Record<string, unknown>;
  readonly cssText: string;
  readonly length: number;
  readonly name: string;
}

const MAX_KEYFRAMES_RULES = 4096;

let keyframesCount = 0;

function formatKeyframesCss(
  name: string,
  definitions: Record<string, Record<string, unknown>>
): string {
  const blocks = Object.entries(definitions).map(([selector, body]) => {
    const label = selector === 'from' ? '0%' : selector === 'to' ? '100%' : selector;
    const bodyText = Object.entries(body)
      .map(([property, value]) => `  ${toKebabCase(property)}: ${String(value)};`)
      .join('\n');
    return `${label} {\n${bodyText}\n}`;
  });
  return `@keyframes ${name} {\n${blocks.join('\n')}\n}`;
}

function toKebabCase(property: string): string {
  return property.replace(/[A-Z]/g, (character) => `-${character.toLowerCase()}`);
}

/** Declares a CSS keyframes rule (`css.keyframes({...})`). */
function createKeyframesRule(definitions: Record<string, Record<string, unknown>>): CSSKeyframesRule {
  keyframesCount += 1;
  if (keyframesCount > MAX_KEYFRAMES_RULES) {
    throw new Error(
      `[react-native-reanimated] cannot create more than ${MAX_KEYFRAMES_RULES} keyframes rules`
    );
  }
  const name = `r${keyframesCount}`;
  const selectors = Object.keys(definitions);
  const rule: CSSKeyframesRule = {
    cssRules: definitions,
    cssText: formatKeyframesCss(name, definitions),
    get length(): number {
      return selectors.length;
    },
    name,
  };
  return rule;
}

/**
 * `css.create` registers style objects (returning them unchanged) and
 * `css.keyframes` builds a keyframes rule.
 */
export const css: {
  create<T extends Record<string, unknown>>(styles: T): T;
  keyframes: typeof createKeyframesRule;
} = {
  create<T extends Record<string, unknown>>(styles: T): T {
    if (styles === null || typeof styles !== 'object') {
      throw new Error('[react-native-reanimated] css.create() expects an object of styles');
    }
    return styles;
  },
  keyframes: createKeyframesRule,
};

export { createCSSAnimatedComponent };
export { CubicBezierEasing as CSScubicBezier, StepsEasing as CSSStepsEasing };
