/**
 * Color parsing, packing and interpolation helpers.
 *
 * Packed colors are 32-bit unsigned integers in `0xRRGGBBAA` order, matching
 * the public `ParsedColorArray = [r, g, b, a]` contract (channels 0..255, alpha
 * 0..1). `processColor` delegates to the host's `processColor` when available so
 * that native props keep the platform's own byte order.
 */
import { tryRequire } from './internal/runtime';

export type ParsedColorArray = [number, number, number, number];

export interface HSV {
  h: number;
  s: number;
  v: number;
}

const MAX_CHANNEL = 255;
const ALPHA_PRECISION = 3;

/** CSS named colors (public CSS Color Module level 3 keyword table). */
const NAMED_COLORS: Record<string, number> = {
  aliceblue: 0xf0f8ffff,
  antiquewhite: 0xfaebd7ff,
  aqua: 0x00ffffff,
  aquamarine: 0x7fffd4ff,
  azure: 0xf0ffffff,
  beige: 0xf5f5dcff,
  bisque: 0xffe4c4ff,
  black: 0x000000ff,
  blanchedalmond: 0xffebcdff,
  blue: 0x0000ffff,
  blueviolet: 0x8a2be2ff,
  brown: 0xa52a2aff,
  burlywood: 0xdeb887ff,
  cadetblue: 0x5f9ea0ff,
  chartreuse: 0x7fff00ff,
  chocolate: 0xd2691eff,
  coral: 0xff7f50ff,
  cornflowerblue: 0x6495edff,
  cornsilk: 0xfff8dcff,
  crimson: 0xdc143cff,
  cyan: 0x00ffffff,
  darkblue: 0x00008bff,
  darkcyan: 0x008b8bff,
  darkgoldenrod: 0xb8860bff,
  darkgray: 0xa9a9a9ff,
  darkgreen: 0x006400ff,
  darkgrey: 0xa9a9a9ff,
  darkkhaki: 0xbdb76bff,
  darkmagenta: 0x8b008bff,
  darkolivegreen: 0x556b2fff,
  darkorange: 0xff8c00ff,
  darkorchid: 0x9932ccff,
  darkred: 0x8b0000ff,
  darksalmon: 0xe9967aff,
  darkseagreen: 0x8fbc8fff,
  darkslateblue: 0x483d8bff,
  darkslategray: 0x2f4f4fff,
  darkslategrey: 0x2f4f4fff,
  darkturquoise: 0x00ced1ff,
  darkviolet: 0x9400d3ff,
  deeppink: 0xff1493ff,
  deepskyblue: 0x00bfffff,
  dimgray: 0x696969ff,
  dimgrey: 0x696969ff,
  dodgerblue: 0x1e90ffff,
  firebrick: 0xb22222ff,
  floralwhite: 0xfffaf0ff,
  forestgreen: 0x228b22ff,
  fuchsia: 0xff00ffff,
  gainsboro: 0xdcdcdcff,
  ghostwhite: 0xf8f8ffff,
  gold: 0xffd700ff,
  goldenrod: 0xdaa520ff,
  gray: 0x808080ff,
  green: 0x008000ff,
  greenyellow: 0xadff2fff,
  grey: 0x808080ff,
  honeydew: 0xf0fff0ff,
  hotpink: 0xff69b4ff,
  indianred: 0xcd5c5cff,
  indigo: 0x4b0082ff,
  ivory: 0xfffff0ff,
  khaki: 0xf0e68cff,
  lavender: 0xe6e6faff,
  lavenderblush: 0xfff0f5ff,
  lawngreen: 0x7cfc00ff,
  lemonchiffon: 0xfffacdff,
  lightblue: 0xadd8e6ff,
  lightcoral: 0xf08080ff,
  lightcyan: 0xe0ffffff,
  lightgoldenrodyellow: 0xfafad2ff,
  lightgray: 0xd3d3d3ff,
  lightgreen: 0x90ee90ff,
  lightgrey: 0xd3d3d3ff,
  lightpink: 0xffb6c1ff,
  lightsalmon: 0xffa07aff,
  lightseagreen: 0x20b2aaff,
  lightskyblue: 0x87cefaff,
  lightslategray: 0x778899ff,
  lightslategrey: 0x778899ff,
  lightsteelblue: 0xb0c4deff,
  lightyellow: 0xffffe0ff,
  lime: 0x00ff00ff,
  limegreen: 0x32cd32ff,
  linen: 0xfaf0e6ff,
  magenta: 0xff00ffff,
  maroon: 0x800000ff,
  mediumaquamarine: 0x66cdaaff,
  mediumblue: 0x0000cdff,
  mediumorchid: 0xba55d3ff,
  mediumpurple: 0x9370dbff,
  mediumseagreen: 0x3cb371ff,
  mediumslateblue: 0x7b68eeff,
  mediumspringgreen: 0x00fa9aff,
  mediumturquoise: 0x48d1ccff,
  mediumvioletred: 0xc71585ff,
  midnightblue: 0x191970ff,
  mintcream: 0xf5fffaff,
  mistyrose: 0xffe4e1ff,
  moccasin: 0xffe4b5ff,
  navajowhite: 0xffdeadff,
  navy: 0x000080ff,
  oldlace: 0xfdf5e6ff,
  olive: 0x808000ff,
  olivedrab: 0x6b8e23ff,
  orange: 0xffa500ff,
  orangered: 0xff4500ff,
  orchid: 0xda70d6ff,
  palegoldenrod: 0xeee8aaff,
  palegreen: 0x98fb98ff,
  paleturquoise: 0xafeeeeff,
  palevioletred: 0xdb7093ff,
  papayawhip: 0xffefd5ff,
  peachpuff: 0xffdab9ff,
  peru: 0xcd853fff,
  pink: 0xffc0cbff,
  plum: 0xdda0ddff,
  powderblue: 0xb0e0e6ff,
  purple: 0x800080ff,
  rebeccapurple: 0x663399ff,
  red: 0xff0000ff,
  rosybrown: 0xbc8f8fff,
  royalblue: 0x4169e1ff,
  saddlebrown: 0x8b4513ff,
  salmon: 0xfa8072ff,
  sandybrown: 0xf4a460ff,
  seagreen: 0x2e8b57ff,
  seashell: 0xfff5eeff,
  sienna: 0xa0522dff,
  silver: 0xc0c0c0ff,
  skyblue: 0x87ceebff,
  slateblue: 0x6a5acdff,
  slategray: 0x708090ff,
  slategrey: 0x708090ff,
  snow: 0xfffafaff,
  springgreen: 0x00ff7fff,
  steelblue: 0x4682b4ff,
  tan: 0xd2b48cff,
  teal: 0x008080ff,
  thistle: 0xd8bfd8ff,
  tomato: 0xff6347ff,
  turquoise: 0x40e0d0ff,
  violet: 0xee82eeff,
  wheat: 0xf5deb3ff,
  white: 0xffffffff,
  whitesmoke: 0xf5f5f5ff,
  yellow: 0xffff00ff,
  yellowgreen: 0x9acd32ff,
};

/** Properties that accept a color, used by the style processor. */
export const ColorProperties: string[] = [
  'backgroundColor',
  'borderColor',
  'borderTopColor',
  'borderRightColor',
  'borderBottomColor',
  'borderLeftColor',
  'borderStartColor',
  'borderEndColor',
  'borderBlockColor',
  'borderBlockStartColor',
  'borderBlockEndColor',
  'color',
  'outlineColor',
  'shadowColor',
  'textDecorationColor',
  'tintColor',
  'overlayColor',
  'textShadowColor',
];

export const opacity = (color: number): number => (color & 0x000000ff) / MAX_CHANNEL;
export const red = (color: number): number => (color >>> 24) & 0x000000ff;
export const green = (color: number): number => (color >>> 16) & 0x000000ff;
export const blue = (color: number): number => (color >>> 8) & 0x000000ff;

function clampChannel(value: number): number {
  return Math.min(MAX_CHANNEL, Math.max(0, value));
}

export function clampRGBA(rgba: ParsedColorArray): void {
  rgba[0] = clampChannel(rgba[0]);
  rgba[1] = clampChannel(rgba[1]);
  rgba[2] = clampChannel(rgba[2]);
  rgba[3] = Math.min(1, Math.max(0, rgba[3]));
}

function packRGBA(r: number, g: number, b: number, a: number): number {
  const alpha = Math.round(clampRGBAValue(a) * MAX_CHANNEL);
  return (
    ((clampChannel(r) << 24) | (clampChannel(g) << 16) | (clampChannel(b) << 8) | alpha) >>> 0
  );
}

function clampRGBAValue(value: number): number {
  return Math.min(1, Math.max(0, value));
}

/** Packs channels into `0xRRGGBBAA`; alpha may be fractional. */
export const rgbaColor = (r: number, g: number, b: number, alpha = 1): number =>
  packRGBA(r, g, b, alpha);

/** Unpacks a packed color into `[r, g, b, a]`. */
export function unpackColor(color: number): ParsedColorArray {
  return [red(color), green(color), blue(color), opacity(color)];
}

function parseHex(hex: string): number | null {
  const digits = hex.slice(1);
  if (!/^[0-9a-fA-F]+$/.test(digits)) {
    return null;
  }
  if (digits.length === 3 || digits.length === 4) {
    const expanded = digits
      .split('')
      .map((digit) => digit + digit)
      .join('');
    return parseHex(`#${expanded}`);
  }
  if (digits.length === 6) {
    return packRGBA(
      parseInt(digits.slice(0, 2), 16),
      parseInt(digits.slice(2, 4), 16),
      parseInt(digits.slice(4, 6), 16),
      1
    );
  }
  if (digits.length === 8) {
    return packRGBA(
      parseInt(digits.slice(0, 2), 16),
      parseInt(digits.slice(2, 4), 16),
      parseInt(digits.slice(4, 6), 16),
      parseInt(digits.slice(6, 8), 16) / MAX_CHANNEL
    );
  }
  return null;
}

interface ParsedFunctionalColor {
  name: string;
  args: string[];
}

function parseFunction(notation: string): ParsedFunctionalColor | null {
  const open = notation.indexOf('(');
  if (open < 0 || !notation.endsWith(')')) {
    return null;
  }
  const name = notation.slice(0, open).trim().toLowerCase();
  const body = notation.slice(open + 1, -1).trim();
  const rawArgs = body.includes(',') ? body.split(',') : body.replace('/', ' / ').split(/\s+/);
  const args: string[] = [];
  for (const rawArg of rawArgs) {
    const arg = rawArg.trim();
    if (arg.length > 0) {
      args.push(arg);
    }
  }
  return { name, args };
}

function parsePercentOrNumber(value: string, scale: number): number | null {
  if (value.endsWith('%')) {
    const parsed = Number.parseFloat(value.slice(0, -1));
    return Number.isFinite(parsed) ? (parsed / 100) * scale : null;
  }
  const parsed = Number.parseFloat(value);
  return Number.isFinite(parsed) ? parsed : null;
}

function parseAlpha(value: string | undefined, fallback: number): number {
  if (value === undefined) {
    return fallback;
  }
  const parsed = parsePercentOrNumber(value, 1);
  return parsed === null ? fallback : clampRGBAValue(parsed);
}

function hueToChannel(p: number, q: number, t: number): number {
  let hue = t;
  if (hue < 0) {
    hue += 1;
  }
  if (hue > 1) {
    hue -= 1;
  }
  if (hue < 1 / 6) {
    return p + (q - p) * 6 * hue;
  }
  if (hue < 1 / 2) {
    return q;
  }
  if (hue < 2 / 3) {
    return p + (q - p) * (2 / 3 - hue) * 6;
  }
  return p;
}

/** Converts HSL (h in turns, s/l in 0..1) to 0..255 channels. */
function hslToRGB(h: number, s: number, l: number): [number, number, number] {
  if (s === 0) {
    const gray = l * MAX_CHANNEL;
    return [gray, gray, gray];
  }
  const q = l < 0.5 ? l * (1 + s) : l + s - l * s;
  const p = 2 * l - q;
  return [
    hueToChannel(p, q, h + 1 / 3) * MAX_CHANNEL,
    hueToChannel(p, q, h) * MAX_CHANNEL,
    hueToChannel(p, q, h - 1 / 3) * MAX_CHANNEL,
  ];
}

/** Converts HWB (h in turns, w/b in 0..1) to 0..255 channels. */
function hwbToRGB(h: number, w: number, b: number): [number, number, number] {
  if (w + b >= 1) {
    const gray = (w / (w + b)) * MAX_CHANNEL;
    return [gray, gray, gray];
  }
  const [r, g, blue] = hslToRGB(h, 1, 0.5);
  const scale = 1 - w - b;
  return [r * scale + w * MAX_CHANNEL, g * scale + w * MAX_CHANNEL, blue * scale + w * MAX_CHANNEL];
}

function parseFunctionalColor(parsed: ParsedFunctionalColor): number | null {
  const { name, args } = parsed;
  const alphaSeparatorIndex = args.indexOf('/');
  const channelArgs =
    alphaSeparatorIndex >= 0 ? args.slice(0, alphaSeparatorIndex) : args.slice(0, 3);
  const alphaArg =
    alphaSeparatorIndex >= 0 ? args[alphaSeparatorIndex + 1] : args.length > 3 ? args[3] : undefined;
  if (channelArgs.length < 3) {
    return null;
  }
  if (name === 'rgb' || name === 'rgba') {
    const channels = channelArgs.map((arg) => parsePercentOrNumber(arg, MAX_CHANNEL));
    if (channels.some((channel) => channel === null)) {
      return null;
    }
    const [r, g, b] = channels as number[];
    return packRGBA(r, g, b, parseAlpha(alphaArg, 1));
  }
  if (name === 'hsl' || name === 'hsla') {
    const hue = parsePercentOrNumber(channelArgs[0], 360);
    const saturation = parsePercentOrNumber(channelArgs[1], 1);
    const lightness = parsePercentOrNumber(channelArgs[2], 1);
    if (hue === null || saturation === null || lightness === null) {
      return null;
    }
    const [r, g, b] = hslToRGB(((hue % 360) + 360) % 360 / 360, saturation, lightness);
    return packRGBA(r, g, b, parseAlpha(alphaArg, 1));
  }
  if (name === 'hwb') {
    const hue = parsePercentOrNumber(channelArgs[0], 360);
    const whiteness = parsePercentOrNumber(channelArgs[1], 1);
    const blackness = parsePercentOrNumber(channelArgs[2], 1);
    if (hue === null || whiteness === null || blackness === null) {
      return null;
    }
    const [r, g, b] = hwbToRGB((((hue % 360) + 360) % 360) / 360, whiteness, blackness);
    return packRGBA(r, g, b, parseAlpha(alphaArg, 1));
  }
  return null;
}

function isColorObject(value: unknown): boolean {
  return (
    value !== null &&
    typeof value === 'object' &&
    ('dynamic' in (value as Record<string, unknown>) ||
      'semantic' in (value as Record<string, unknown>) ||
      'resource_path' in (value as Record<string, unknown>))
  );
}

/**
 * Normalizes any supported color notation to a packed `0xRRGGBBAA` integer.
 * Returns `null` for values that are not colors.
 */
export function normalizeColor(color: unknown): number | null {
  if (typeof color === 'number') {
    return Number.isFinite(color) ? color >>> 0 : null;
  }
  if (typeof color !== 'string') {
    return null;
  }
  const notation = color.trim().toLowerCase();
  if (notation.length === 0) {
    return null;
  }
  if (notation === 'transparent') {
    return 0x00000000;
  }
  if (notation.startsWith('#')) {
    return parseHex(notation);
  }
  const named = NAMED_COLORS[notation];
  if (named !== undefined) {
    return named;
  }
  const functional = parseFunction(notation);
  if (functional === null) {
    return null;
  }
  return parseFunctionalColor(functional);
}

/** True when `value` is a string that denotes a color. */
export function isColor(value: unknown): value is string {
  if (typeof value !== 'string') {
    return false;
  }
  return normalizeColor(value) !== null || value.trim().toLowerCase() === 'transparent';
}

/** Alias kept for the style processor's historical name. */
export function processColorInitially(color: unknown): number | null {
  return normalizeColor(color);
}

/** Splits a packed color into `[r, g, b, a]` with channels in 0..255. */
export function convertToRGBA(color: unknown): ParsedColorArray {
  const packed = normalizeColor(color);
  if (packed === null) {
    return [0, 0, 0, 0];
  }
  return unpackColor(packed);
}

function formatChannel(channel: number): string {
  return String(Math.round(channel * 1000) / 1000);
}

function formatAlpha(alpha: number): string {
  return String(Math.round(clampRGBAValue(alpha) * 10 ** ALPHA_PRECISION) / 10 ** ALPHA_PRECISION);
}

/** Formats `[r, g, b, a]` as a CSS `rgba()` string. */
export function rgbaArrayToRGBAColor(rgba: ParsedColorArray): string {
  return `rgba(${formatChannel(rgba[0])}, ${formatChannel(rgba[1])}, ${formatChannel(
    rgba[2]
  )}, ${formatAlpha(rgba[3])})`;
}

/** Converts `[r, g, b, a]` (0..255 channels) to an HSV triple (h in 0..1). */
export function RGBtoHSV(r: number, g: number, b: number): HSV {
  const max = Math.max(r, g, b);
  const min = Math.min(r, g, b);
  const delta = max - min;
  const v = max / MAX_CHANNEL;
  const s = max === 0 ? 0 : delta / max;
  let h = 0;
  if (delta !== 0) {
    if (max === r) {
      h = ((g - b) / delta) % 6;
    } else if (max === g) {
      h = (b - r) / delta + 2;
    } else {
      h = (r - g) / delta + 4;
    }
    h /= 6;
  }
  return { h: h < 0 ? h + 1 : h, s, v };
}

/** Converts an HSV triple (h in 0..1) to `[r, g, b, a]` channels. */
export function HSVtoRGB(h: number, s: number, v: number, alpha: number): ParsedColorArray {
  const hue = ((h % 1) + 1) % 1;
  const chroma = v * s;
  const secondary = chroma * (1 - Math.abs(((hue * 6) % 2) - 1));
  const match = v - chroma;
  const sector = Math.floor(hue * 6) % 6;
  let rgb: [number, number, number];
  switch (sector) {
    case 0:
      rgb = [chroma, secondary, 0];
      break;
    case 1:
      rgb = [secondary, chroma, 0];
      break;
    case 2:
      rgb = [0, chroma, secondary];
      break;
    case 3:
      rgb = [0, secondary, chroma];
      break;
    case 4:
      rgb = [secondary, 0, chroma];
      break;
    default:
      rgb = [chroma, 0, secondary];
      break;
  }
  return [
    (rgb[0] + match) * MAX_CHANNEL,
    (rgb[1] + match) * MAX_CHANNEL,
    (rgb[2] + match) * MAX_CHANNEL,
    alpha,
  ];
}

/** Packs HSV back into a packed color. */
export const hsvToColor = (h: number, s: number, v: number, a: number): number => {
  const [r, g, b] = HSVtoRGB(h, s, v, a);
  return packRGBA(r, g, b, a);
};

/** Converts sRGB channels to linear-light space. */
export function toLinearSpace(rgba: ParsedColorArray, gamma = 2.2): ParsedColorArray {
  return [
    Math.pow(rgba[0] / MAX_CHANNEL, gamma) * MAX_CHANNEL,
    Math.pow(rgba[1] / MAX_CHANNEL, gamma) * MAX_CHANNEL,
    Math.pow(rgba[2] / MAX_CHANNEL, gamma) * MAX_CHANNEL,
    rgba[3],
  ];
}

/** Converts linear-light channels back to sRGB space. */
export function toGammaSpace(rgba: ParsedColorArray, gamma = 2.2): ParsedColorArray {
  return [
    Math.pow(rgba[0] / MAX_CHANNEL, 1 / gamma) * MAX_CHANNEL,
    Math.pow(rgba[1] / MAX_CHANNEL, 1 / gamma) * MAX_CHANNEL,
    Math.pow(rgba[2] / MAX_CHANNEL, 1 / gamma) * MAX_CHANNEL,
    rgba[3],
  ];
}

const WHITE_LUMINANCE = 1;
const BLACK_LUMINANCE = 0;

function relativeLuminance(rgba: ParsedColorArray): number {
  const channel = (value: number): number => {
    const normalized = value / MAX_CHANNEL;
    return normalized <= 0.03928
      ? normalized / 12.92
      : Math.pow((normalized + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(rgba[0]) + 0.7152 * channel(rgba[1]) + 0.0722 * channel(rgba[2]);
}

function contrastRatio(luminanceA: number, luminanceB: number): number {
  const lighter = Math.max(luminanceA, luminanceB);
  const darker = Math.min(luminanceA, luminanceB);
  return (lighter + 0.05) / (darker + 0.05);
}

/** Picks `'white'` or `'black'`, whichever contrasts more with `color`. */
export function contrastColor(color: string | number): 'white' | 'black' {
  const rgba = convertToRGBA(color);
  const luminance = relativeLuminance(rgba);
  const onWhite = contrastRatio(WHITE_LUMINANCE, luminance);
  const onBlack = contrastRatio(BLACK_LUMINANCE, luminance);
  return onWhite >= onBlack ? 'white' : 'black';
}

/** `DynamicColorIOS` payload, resolved per interface style by the host. */
export type DynamicColorPayload = {
  dynamic: {
    light: unknown;
    dark: unknown;
    highContrastLight: unknown;
    highContrastDark: unknown;
  };
};

export interface DynamicColorIOSConfig {
  light: unknown;
  dark: unknown;
  highContrastLight?: unknown;
  highContrastDark?: unknown;
}

/** Declares a color that adapts to the iOS interface style. */
export function DynamicColorIOS({
  light,
  dark,
  highContrastLight,
  highContrastDark,
}: DynamicColorIOSConfig): DynamicColorPayload {
  return {
    dynamic: {
      light: processColor(light),
      dark: processColor(dark),
      highContrastLight: processColor(highContrastLight),
      highContrastDark: processColor(highContrastDark),
    },
  };
}

export type PlatformColorPayload = { semantic: string[] };

/** Declares a color resolved from a platform semantic color name. */
export function PlatformColor(...names: string[]): PlatformColorPayload {
  return { semantic: names };
}

/**
 * Converts a color to the platform's native color representation.
 *
 * Uses `react-native`'s `processColor` when the host provides it (native props
 * expect the platform byte order); otherwise falls back to our packed RGBA.
 */
export function processColor(color: unknown): unknown {
  if (color === undefined || color === null) {
    return color;
  }
  if (isColorObject(color)) {
    const payload = color as DynamicColorPayload & PlatformColorPayload;
    if ('dynamic' in payload && payload.dynamic !== undefined) {
      return {
        dynamic: {
          light: processColor(payload.dynamic.light),
          dark: processColor(payload.dynamic.dark),
          highContrastLight: processColor(payload.dynamic.highContrastLight),
          highContrastDark: processColor(payload.dynamic.highContrastDark),
        },
      };
    }
    return color;
  }
  const native = tryRequire<{ processColor?: (value: unknown) => number | null }>('react-native');
  const nativeProcessor = native?.processColor;
  if (typeof nativeProcessor === 'function') {
    const processed = nativeProcessor(color);
    if (processed !== null && processed !== undefined) {
      return processed;
    }
  }
  return normalizeColor(color);
}

/** Convenience used by the style processor: keeps non-colors untouched. */
export function processColorIfRequired(propName: string, value: unknown): unknown {
  return ColorProperties.includes(propName) ? processColor(value) : value;
}
