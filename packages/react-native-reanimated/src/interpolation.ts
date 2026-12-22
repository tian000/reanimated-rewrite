/**
 * Numeric interpolation.
 */
import { logger } from './logger';

export enum Extrapolation {
  IDENTITY = 'identity',
  CLAMP = 'clamp',
  EXTEND = 'extend',
}

/** @deprecated Use {@link Extrapolation} instead. */
export const Extrapolate = Extrapolation;

export interface ExtrapolationConfig {
  extrapolateLeft?: Extrapolation | string;
  extrapolateRight?: Extrapolation | string;
}

export type ExtrapolationType =
  | ExtrapolationConfig
  | Extrapolation
  | 'identity'
  | 'clamp'
  | 'extend'
  | undefined;

interface ResolvedExtrapolation {
  extrapolateLeft: string;
  extrapolateRight: string;
}

function resolveExtrapolation(type: ExtrapolationType): ResolvedExtrapolation {
  if (type === undefined || type === null) {
    return { extrapolateLeft: Extrapolation.EXTEND, extrapolateRight: Extrapolation.EXTEND };
  }
  if (typeof type === 'string' || typeof type === 'number') {
    return { extrapolateLeft: String(type), extrapolateRight: String(type) };
  }
  return {
    extrapolateLeft: String(type.extrapolateLeft ?? Extrapolation.EXTEND),
    extrapolateRight: String(type.extrapolateRight ?? Extrapolation.EXTEND),
  };
}

function validateRange(inputRange: readonly number[], caller: string): void {
  if (inputRange.length < 2) {
    logger.warn(`${caller}(): at least two input range values are required.`);
  }
  for (let index = 1; index < inputRange.length; index += 1) {
    if (inputRange[index] < inputRange[index - 1]) {
      logger.warnOnce(`${caller}(): input range values must be monotonically increasing.`, 1);
      return;
    }
  }
}

/** Finds the segment of `inputRange` that contains `value`. */
function findSegment(inputRange: readonly number[], value: number): number {
  const lastIndex = inputRange.length - 2;
  for (let index = 0; index <= lastIndex; index += 1) {
    const upper = inputRange[index + 1];
    if (value <= upper) {
      return index;
    }
  }
  return Math.max(0, lastIndex);
}

/**
 * Maps `value` from `inputRange` onto `outputRange` linearly.
 */
export function interpolate(
  value: number,
  inputRange: readonly number[],
  outputRange: readonly number[],
  type?: ExtrapolationType
): number {
  'worklet';
  if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET !== true) {
    validateRange(inputRange, 'interpolate');
    if (outputRange.length === 1) {
      logger.warn('interpolate(): outputRange must contain at least two values.');
      return outputRange[0];
    }
  } else if (outputRange.length === 1) {
    return outputRange[0];
  }

  let extrapolateLeft = 'extend';
  let extrapolateRight = 'extend';
  if (type !== undefined && type !== null) {
    if (typeof type === 'string' || typeof type === 'number') {
      extrapolateLeft = String(type);
      extrapolateRight = String(type);
    } else {
      extrapolateLeft = String(type.extrapolateLeft ?? 'extend');
      extrapolateRight = String(type.extrapolateRight ?? 'extend');
    }
  }

  const firstInput = inputRange[0];
  const lastInput = inputRange[inputRange.length - 1];

  if (value < firstInput) {
    if (extrapolateLeft === 'clamp') {
      return outputRange[0];
    }
    if (extrapolateLeft === 'identity') {
      return value;
    }
  } else if (value > lastInput) {
    const lastOutput = outputRange[Math.min(outputRange.length, inputRange.length) - 1];
    if (extrapolateRight === 'clamp') {
      return lastOutput;
    }
    if (extrapolateRight === 'identity') {
      return value;
    }
  }

  const lastIndex = inputRange.length - 2;
  let segment = Math.max(0, lastIndex);
  for (let index = 0; index <= lastIndex; index += 1) {
    if (value <= inputRange[index + 1]) {
      segment = index;
      break;
    }
  }
  const inputMin = inputRange[segment];
  const inputMax = inputRange[segment + 1];
  const outputMin = outputRange[segment];
  const outputMax = outputRange[segment + 1] ?? outputRange[outputRange.length - 1];

  if (inputMin === inputMax) {
    return outputMax;
  }
  const progress = (value - inputMin) / (inputMax - inputMin);
  return outputMin + progress * (outputMax - outputMin);
}

/** Limits `value` to the inclusive `[min, max]` range. */
export function clamp(value: number, min: number, max: number): number {
  'worklet';
  return Math.min(Math.max(value, min), max);
}

/**
 * Maps a string with a numeric prefix/suffix (`"12px"`, `"50%"`) through
 * `interpolate`, preserving the prefix and suffix.
 */
export function interpolateString(
  value: number,
  inputRange: readonly number[],
  outputRange: readonly string[],
  type?: ExtrapolationType
): string {
  const first = outputRange[0] ?? '';
  const match = /^([^\d-]*)(-?[\d.]+)(.*)$/.exec(first);
  if (match === null) {
    return first;
  }
  const prefix = match[1];
  const suffix = match[3];
  const numeric = outputRange.map((entry) => {
    const parsed = Number.parseFloat(entry.replace(prefix, ''));
    return Number.isFinite(parsed) ? parsed : 0;
  });
  const interpolated = interpolate(value, inputRange, numeric, type);
  return `${prefix}${interpolated}${suffix}`;
}
