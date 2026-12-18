/**
 * Color interpolation.
 *
 * Colors are interpolated between the two stops that bracket the value, in the
 * requested color space. A stop written with the CSS `transparent` keyword takes
 * the RGB of the other stop in its segment, so fading `transparent` in or out
 * never passes through black.
 */
import {
  type ParsedColorArray,
  HSVtoRGB,
  RGBtoHSV,
  convertToRGBA,
  rgbaArrayToRGBAColor,
  rgbaColor,
  toGammaSpace,
  toLinearSpace,
} from './colors';
import { clamp } from './interpolation';
import { logger } from './logger';

export { Extrapolate } from './interpolation';

export type InterpolationOptions = {
  gamma?: number;
  useCorrectedHSVInterpolation?: boolean;
};

export interface InterpolateRGB {
  r: number[];
  g: number[];
  b: number[];
  a: number[];
}

export interface InterpolateHSV {
  h: number[];
  s: number[];
  v: number[];
  a: number[];
}

export type ColorSpace = 'RGB' | 'HSV' | 'LAB';

const DEFAULT_GAMMA = 2.2;
const MIN_INPUT_RANGE = 2;
const MAX_CHANNEL = 255;

function resolveGamma(gamma: number | undefined): number {
  if (gamma === undefined) {
    return DEFAULT_GAMMA;
  }
  return gamma > 0 ? gamma : DEFAULT_GAMMA;
}

function isTransparentKeyword(color: string | number): boolean {
  return typeof color === 'string' && color.trim().toLowerCase() === 'transparent';
}

/** Index of the nearest stop that is not written as `transparent`. */
function nearestOpaqueStop(transparentFlags: boolean[], index: number): number {
  for (let distance = 1; distance < transparentFlags.length; distance += 1) {
    const after = index + distance;
    if (after < transparentFlags.length && !transparentFlags[after]) {
      return after;
    }
    const before = index - distance;
    if (before >= 0 && !transparentFlags[before]) {
      return before;
    }
  }
  return -1;
}

interface Segment {
  from: ParsedColorArray;
  to: ParsedColorArray;
  progress: number;
}

function findSegmentIndex(inputRange: readonly number[], value: number): number {
  const lastSegment = inputRange.length - 2;
  for (let index = 0; index <= lastSegment; index += 1) {
    if (value <= inputRange[index + 1]) {
      return index;
    }
  }
  return Math.max(0, lastSegment);
}

function buildSegment(
  value: number,
  inputRange: readonly number[],
  colors: ParsedColorArray[],
  transparentFlags: boolean[]
): Segment {
  const index = findSegmentIndex(inputRange, value);
  const lower = inputRange[index];
  const upper = inputRange[index + 1];
  const progress = lower === upper ? 1 : clamp((value - lower) / (upper - lower), 0, 1);
  const from = [...colors[index]] as ParsedColorArray;
  const to = [...colors[Math.min(index + 1, colors.length - 1)]] as ParsedColorArray;

  const fromTransparent = transparentFlags[index] === true;
  const toTransparent = transparentFlags[Math.min(index + 1, transparentFlags.length - 1)] === true;
  if (fromTransparent && !toTransparent) {
    from[0] = to[0];
    from[1] = to[1];
    from[2] = to[2];
  } else if (!fromTransparent && toTransparent) {
    to[0] = from[0];
    to[1] = from[1];
    to[2] = from[2];
  } else if (fromTransparent && toTransparent) {
    const reference = nearestOpaqueStop(transparentFlags, index);
    if (reference >= 0) {
      from[0] = colors[reference][0];
      from[1] = colors[reference][1];
      from[2] = colors[reference][2];
      to[0] = colors[reference][0];
      to[1] = colors[reference][1];
      to[2] = colors[reference][2];
    }
  }
  return { from, to, progress };
}

function lerp(from: number, to: number, progress: number): number {
  return from + (to - from) * progress;
}

function roundChannels(rgba: ParsedColorArray): ParsedColorArray {
  return [
    Math.round(rgba[0] + 1e-12),
    Math.round(rgba[1] + 1e-12),
    Math.round(rgba[2] + 1e-12),
    rgba[3],
  ];
}

function interpolateInRgb(segment: Segment, gamma: number): ParsedColorArray {
  const { from, to, progress } = segment;
  const alpha = lerp(from[3], to[3], progress);
  if (gamma === 1) {
    return [lerp(from[0], to[0], progress), lerp(from[1], to[1], progress), lerp(from[2], to[2], progress), alpha];
  }
  const linearFrom = toLinearSpace(from, gamma);
  const linearTo = toLinearSpace(to, gamma);
  const linear: ParsedColorArray = [
    lerp(linearFrom[0], linearTo[0], progress),
    lerp(linearFrom[1], linearTo[1], progress),
    lerp(linearFrom[2], linearTo[2], progress),
    alpha,
  ];
  return roundChannels(toGammaSpace(linear, gamma));
}

function rgbToLab(rgba: ParsedColorArray): [number, number, number] {
  const toLinear = (channel: number): number => {
    const normalized = channel / MAX_CHANNEL;
    return normalized <= 0.04045
      ? normalized / 12.92
      : Math.pow((normalized + 0.055) / 1.055, 2.4);
  };
  const r = toLinear(rgba[0]);
  const g = toLinear(rgba[1]);
  const b = toLinear(rgba[2]);
  // D65 reference white.
  const x = (r * 0.4124 + g * 0.3576 + b * 0.1805) / 0.95047;
  const y = r * 0.2126 + g * 0.7152 + b * 0.0722;
  const z = (r * 0.0193 + g * 0.1192 + b * 0.9505) / 1.08883;
  const f = (value: number): number =>
    value > 0.008856 ? Math.cbrt(value) : 7.787 * value + 16 / 116;
  const fx = f(x);
  const fy = f(y);
  const fz = f(z);
  return [116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)];
}

function labToRgb(lab: [number, number, number]): [number, number, number] {
  const [l, a, b] = lab;
  const fy = (l + 16) / 116;
  const fx = fy + a / 500;
  const fz = fy - b / 200;
  const inverse = (value: number): number => {
    const cubed = value * value * value;
    return cubed > 0.008856 ? cubed : (value - 16 / 116) / 7.787;
  };
  const x = inverse(fx) * 0.95047;
  const y = inverse(fy);
  const z = inverse(fz) * 1.08883;
  const r = x * 3.2406 + y * -1.5372 + z * -0.4986;
  const g = x * -0.9689 + y * 1.8758 + z * 0.0415;
  const blue = x * 0.0557 + y * -0.204 + z * 1.057;
  const toSrgb = (channel: number): number => {
    const corrected =
      channel > 0.0031308 ? 1.055 * Math.pow(channel, 1 / 2.4) - 0.055 : 12.92 * channel;
    return clamp(corrected * MAX_CHANNEL, 0, MAX_CHANNEL);
  };
  return [toSrgb(r), toSrgb(g), toSrgb(blue)];
}

function interpolateInLab(segment: Segment): ParsedColorArray {
  const from = rgbToLab(segment.from);
  const to = rgbToLab(segment.to);
  const progress = segment.progress;
  const [r, g, b] = labToRgb([
    lerp(from[0], to[0], progress),
    lerp(from[1], to[1], progress),
    lerp(from[2], to[2], progress),
  ]);
  return [r, g, b, lerp(segment.from[3], segment.to[3], progress)];
}

function interpolateInHsv(segment: Segment, useCorrectedHSVInterpolation: boolean): ParsedColorArray {
  const from = RGBtoHSV(segment.from[0], segment.from[1], segment.from[2]);
  const to = RGBtoHSV(segment.to[0], segment.to[1], segment.to[2]);
  let targetHue = to.h;
  if (useCorrectedHSVInterpolation) {
    if (targetHue - from.h > 0.5) {
      targetHue -= 1;
    } else if (targetHue - from.h < -0.5) {
      targetHue += 1;
    }
  }
  const hue = lerp(from.h, targetHue, segment.progress);
  const saturation = lerp(from.s, to.s, segment.progress);
  const value = lerp(from.v, to.v, segment.progress);
  const alpha = lerp(segment.from[3], segment.to[3], segment.progress);
  const [r, g, b] = HSVtoRGB(hue, saturation, value, alpha);
  return roundChannels([r, g, b, alpha]);
}

function validateInputRange(inputRange: readonly number[]): boolean {
  if (inputRange.length < MIN_INPUT_RANGE) {
    logger.warn('interpolateColor(): input range must contain at least two values.');
    return false;
  }
  return true;
}

/**
 * Maps `value` from `inputRange` onto a range of colors.
 */
export function interpolateColor(
  value: number,
  inputRange: readonly number[],
  outputRange: readonly string[],
  colorSpace?: ColorSpace,
  options?: InterpolationOptions
): string;
export function interpolateColor(
  value: number,
  inputRange: readonly number[],
  outputRange: readonly number[],
  colorSpace?: ColorSpace,
  options?: InterpolationOptions
): number;
export function interpolateColor(
  value: number,
  inputRange: readonly number[],
  outputRange: readonly string[] | readonly number[],
  colorSpace: ColorSpace = 'RGB',
  options?: InterpolationOptions
): string | number {
  if (!validateInputRange(inputRange)) {
    return typeof outputRange[0] === 'number' ? (outputRange[0] as number) : 'rgba(0, 0, 0, 0)';
  }
  if (outputRange.length !== inputRange.length) {
    logger.warnOnce('interpolateColor(): inputRange and outputRange must have the same length.', 1);
  }
  const colors = outputRange.map((color) => convertToRGBA(color));
  const transparentFlags = outputRange.map((color) => isTransparentKeyword(color));
  const segment = buildSegment(value, inputRange, colors, transparentFlags);
  const gamma = resolveGamma(options?.gamma);
  const useCorrectedHSVInterpolation = options?.useCorrectedHSVInterpolation ?? true;

  let result: ParsedColorArray;
  switch (colorSpace) {
    case 'HSV':
      result = interpolateInHsv(segment, useCorrectedHSVInterpolation);
      break;
    case 'LAB':
      result = interpolateInLab(segment);
      break;
    default:
      result = interpolateInRgb(segment, gamma);
      break;
  }

  if (typeof outputRange[0] === 'number') {
    return rgbaColor(result[0], result[1], result[2], result[3]);
  }
  return rgbaArrayToRGBAColor(result);
}
