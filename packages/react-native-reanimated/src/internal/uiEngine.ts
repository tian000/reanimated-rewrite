/**
 * Self-contained UI Hermes Runtime Animation & Mapper Engine.
 *
 * Installed once onto the UI runtime's `globalThis.__reanimatedUi` via a single
 * closure-free worklet. Once installed:
 *   - All animation drivers (withTiming, withSpring, withDecay, withSequence,
 *     withDelay, withRepeat, withClamp, withStyleAnimation) run wholly on UI.
 *   - The animation frame loop is driven directly by UI Choreographer vsync
 *     (`__nativeRequestAnimationFrame` / `requestAnimationFrame`) with zero
 *     RN-thread round-trips per frame, so blocking the RN JS thread never stalls
 *     running UI animations.
 *   - SharedValue mutations, useDerivedValue, useAnimatedReaction, and reactive
 *     useAnimatedStyle / useAnimatedProps mappers execute natively on UI and
 *     flush view updates through `packages/core/Reanimated/` (`MapperRegistry`
 *     + `ViewOverlayStore` via `__reanimatedModuleProxy`).
 */

export interface UiEasingSpec {
  readonly kind:
    | 'linear'
    | 'quad'
    | 'cubic'
    | 'poly'
    | 'sin'
    | 'circle'
    | 'exp'
    | 'elastic'
    | 'back'
    | 'bounce'
    | 'bezier'
    | 'steps'
    | 'in'
    | 'out'
    | 'inOut';
  readonly n?: number;
  readonly x1?: number;
  readonly y1?: number;
  readonly x2?: number;
  readonly y2?: number;
  readonly roundToNextStep?: boolean;
  readonly inner?: UiEasingSpec;
}

export interface UiAnimDescriptor {
  readonly __uiAnimDesc: true;
  readonly type: 'timing' | 'spring' | 'decay' | 'sequence' | 'delay' | 'repeat' | 'clamp';
  readonly toValue?: unknown;
  readonly config?: Record<string, unknown>;
  readonly easingSpec?: UiEasingSpec;
  readonly easingFn?: unknown;
  readonly callback?: unknown;
  readonly reduceMotion?: boolean;
  readonly animations?: UiAnimDescriptor[];
  readonly delayMs?: number;
  readonly inner?: UiAnimDescriptor;
  readonly numberOfReps?: number;
  readonly reverse?: boolean;
  readonly min?: number | string;
  readonly max?: number | string;
}

export interface UiMutableBridge {
  __sync?: {
    getBlocking: () => unknown;
    setBlocking: (v: unknown) => void;
  };
  __mutableId?: number;
}

export interface UiRuntimeApi {
  readonly version: number;
  frameCount: number;
  lastFrameTs: number;
  getFrameStats: () => { frameCount: number; lastFrameTs: number; activeAnimations: number };
  registerMutable: (
    id: number,
    sync: { getBlocking: () => unknown; setBlocking: (v: unknown) => void },
    initial: unknown,
    onWriteRn?: ((id: number) => void) | null
  ) => void;
  getMutableValue: (id: number) => unknown;
  setMutableValue: (
    id: number,
    next: unknown,
    collectSettled?: boolean
  ) => Array<{ mapperId: number; style: Record<string, unknown> }> | undefined;
  cancelMutableAnimation: (id: number, silent?: boolean) => void;
  addMutableListener: (id: number, listenerId: number, fn: (val: unknown) => void) => void;
  removeMutableListener: (id: number, listenerId: number) => void;
  bindInlineMutable: (mutableId: number, viewTag: number, propKey: string) => number;
  unbindInlineMutable: (bindingId: number) => void;
  startMapper: (
    worklet: () => unknown,
    initialDeps: number[],
    viewTags: number[],
    isStyle: boolean,
    initialStyle: Record<string, unknown> | null,
    onSettleRn: ((style: Record<string, unknown>) => void) | null,
    runImmediately: boolean
  ) => number;
  updateMapperTags: (mapperId: number, viewTags: number[]) => void;
  stopMapper: (mapperId: number) => void;
  runInBatch: (fn: () => void) => void;
  withTiming: (toValue: unknown, config?: Record<string, unknown>, cb?: unknown) => unknown;
  withSpring: (toValue: unknown, config?: Record<string, unknown>, cb?: unknown) => unknown;
  withDecay: (config?: Record<string, unknown>, cb?: unknown) => unknown;
  withSequence: (...args: unknown[]) => unknown;
  withDelay: (delayMs: number, anim: unknown, reduceMotion?: unknown) => unknown;
  withRepeat: (
    anim: unknown,
    reps?: number,
    reverse?: boolean,
    cb?: unknown,
    reduceMotion?: unknown
  ) => unknown;
  withClamp: (config: Record<string, unknown>, anim: unknown) => unknown;
  cancelAnimation: (sv: unknown) => void;
  hydrateDescriptor: (desc: unknown) => unknown;
}

/**
 * Installs `globalThis.__reanimatedUi` on the UI Hermes runtime.
 * Closure-free worklet: captures zero outer variables.
 */
export function installUiReanimatedEngine(): boolean {
  'worklet';
  const g = globalThis as unknown as {
    __reanimatedUi?: UiRuntimeApi;
    __nativeRequestAnimationFrame?: (cb: (ts: number) => void) => number;
    requestAnimationFrame?: (cb: (ts: number) => void) => number;
    _getAnimationTimestamp?: () => number;
    _updateProps?: (
      operations: Array<{
        tag: number;
        shadowNodeWrapper: { tag: number };
        updates: Record<string, unknown>;
      }>
    ) => void;
    _notifyAboutProgress?: (tag: number, value: Record<string, unknown>) => void;
    __reanimatedModuleProxy?: {
      setViewStyle?: (tag: number, style: Record<string, unknown>) => void;
      onFrameTick?: (nowMs: number) => number;
      registerUiMapper?: (scopeId: number, priority: number) => number;
      markUiMapperDirty?: (mapperId: number) => boolean;
      unregisterUiMapper?: (mapperId: number) => boolean;
      runUiFrameTick?: (nowMs: number, dispatcher: (id: number) => void) => number;
      flushViewOverlay?: () => number;
    };
    __workletsModuleProxy?: {
      scheduleOnRNDirect?: (fn: unknown, a0?: unknown) => void;
    };
    __reanimatedUiFrameLog?: number[];
  };

  if (g.__reanimatedUi !== undefined) {
    return true;
  }

  if (
    typeof g.__nativeRequestAnimationFrame !== 'function' &&
    typeof g.requestAnimationFrame === 'function'
  ) {
    g.__nativeRequestAnimationFrame = g.requestAnimationFrame;
  }

  // --- Color helpers -------------------------------------------------------
  const NAMED_COLORS: Record<string, number> = {
    transparent: 0x00000000,
    black: 0x000000ff,
    white: 0xffffffff,
    red: 0xff0000ff,
    green: 0x008000ff,
    blue: 0x0000ffff,
    yellow: 0xffff00ff,
    cyan: 0x00ffffff,
    aqua: 0x00ffffff,
    magenta: 0xff00ffff,
    fuchsia: 0xff00ffff,
    gray: 0x808080ff,
    grey: 0x808080ff,
    orange: 0xffa500ff,
    darkorange: 0xff8c00ff,
    peru: 0xcd853fff,
    teal: 0x008080ff,
    purple: 0x800080ff,
    pink: 0xffc0cbff,
    brown: 0xa52a2aff,
    navy: 0x000080ff,
    lime: 0x00ff00ff,
    maroon: 0x800000ff,
    olive: 0x808000ff,
    silver: 0xc0c0c0ff,
    gold: 0xffd700ff,
    coral: 0xff7f50ff,
    crimson: 0xdc143cff,
    indigo: 0x4b0082ff,
    violet: 0xee82eeff,
    turquoise: 0x40e0d0ff,
    tomato: 0xff6347ff,
    salmon: 0xfa8072ff,
    khaki: 0xf0e68cff,
    plum: 0xdda0ddff,
    orchid: 0xda70d6ff,
    sienna: 0xa0522dff,
    tan: 0xd2b48cff,
    wheat: 0xf5deb3ff,
    ivory: 0xfffff0ff,
    beige: 0xf5f5dcff,
    lavender: 0xe6e6faff,
    linen: 0xfaf0e6ff,
    mintcream: 0xf5fffaff,
    mistyrose: 0xffe4e1ff,
    moccasin: 0xffe4b5ff,
    oldlace: 0xfdf5e6ff,
    papayawhip: 0xffefd5ff,
    peachpuff: 0xffdab9ff,
    seashell: 0xfff5eeff,
    snow: 0xfffafaff,
    thistle: 0xd8bfd8ff,
    cornflowerblue: 0x6495edff,
    dodgerblue: 0x1e90ffff,
    deepskyblue: 0x00bfffff,
    skyblue: 0x87ceebff,
    lightblue: 0xadd8e6ff,
    steelblue: 0x4682b4ff,
    royalblue: 0x4169e1ff,
    midnightblue: 0x191970ff,
    darkblue: 0x00008bff,
    mediumblue: 0x0000cdff,
    darkgreen: 0x006400ff,
    forestgreen: 0x228b22ff,
    seagreen: 0x2e8b57ff,
    lightgreen: 0x90ee90ff,
    palegreen: 0x98fb98ff,
    springgreen: 0x00ff7fff,
    darkred: 0x8b0000ff,
    firebrick: 0xb22222ff,
    indianred: 0xcd5c5cff,
    lightcoral: 0xf08080ff,
    darkgray: 0xa9a9a9ff,
    darkgrey: 0xa9a9a9ff,
    lightgray: 0xd3d3d3ff,
    lightgrey: 0xd3d3d3ff,
    dimgray: 0x696969ff,
    dimgrey: 0x696969ff,
    slategray: 0x708090ff,
    slategrey: 0x708090ff,
    gainsboro: 0xdcdcdcff,
    whitesmoke: 0xf5f5f5ff,
    rebeccapurple: 0x663399ff,
  };

  const clamp255 = (v: number): number => Math.max(0, Math.min(255, Math.round(v)));

  const hslToRgba = (h: number, s: number, l: number, a: number): [number, number, number, number] => {
    const hn = (((h % 360) + 360) % 360) / 360;
    const sn = Math.max(0, Math.min(1, s));
    const ln = Math.max(0, Math.min(1, l));
    if (sn === 0) {
      const gray = clamp255(ln * 255);
      return [gray, gray, gray, Math.max(0, Math.min(1, a))];
    }
    const q = ln < 0.5 ? ln * (1 + sn) : ln + sn - ln * sn;
    const p = 2 * ln - q;
    const hue2rgb = (t0: number): number => {
      let t = t0;
      if (t < 0) t += 1;
      if (t > 1) t -= 1;
      if (t < 1 / 6) return p + (q - p) * 6 * t;
      if (t < 1 / 2) return q;
      if (t < 2 / 3) return p + (q - p) * (2 / 3 - t) * 6;
      return p;
    };
    return [
      clamp255(hue2rgb(hn + 1 / 3) * 255),
      clamp255(hue2rgb(hn) * 255),
      clamp255(hue2rgb(hn - 1 / 3) * 255),
      Math.max(0, Math.min(1, a)),
    ];
  };

  const parseColorRgba = (value: unknown): [number, number, number, number] | null => {
    if (typeof value !== 'string') {
      return null;
    }
    const s = value.trim().toLowerCase();
    if (s.length === 0) {
      return null;
    }
    const named = NAMED_COLORS[s];
    if (named !== undefined) {
      return [(named >>> 24) & 0xff, (named >>> 16) & 0xff, (named >>> 8) & 0xff, (named & 0xff) / 255];
    }
    if (s[0] === '#') {
      const hex = s.slice(1);
      if (hex.length === 3 || hex.length === 4) {
        const r = parseInt(hex[0]! + hex[0]!, 16);
        const gC = parseInt(hex[1]! + hex[1]!, 16);
        const b = parseInt(hex[2]! + hex[2]!, 16);
        const a = hex.length === 4 ? parseInt(hex[3]! + hex[3]!, 16) / 255 : 1;
        if (!Number.isNaN(r) && !Number.isNaN(gC) && !Number.isNaN(b) && !Number.isNaN(a)) {
          return [r, gC, b, a];
        }
      } else if (hex.length === 6 || hex.length === 8) {
        const r = parseInt(hex.slice(0, 2), 16);
        const gC = parseInt(hex.slice(2, 4), 16);
        const b = parseInt(hex.slice(4, 6), 16);
        const a = hex.length === 8 ? parseInt(hex.slice(6, 8), 16) / 255 : 1;
        if (!Number.isNaN(r) && !Number.isNaN(gC) && !Number.isNaN(b) && !Number.isNaN(a)) {
          return [r, gC, b, a];
        }
      }
      return null;
    }
    if (s.startsWith('rgb(') || s.startsWith('rgba(')) {
      const inner = s.slice(s.indexOf('(') + 1, s.lastIndexOf(')'));
      const parts = inner.split(',').map((p) => p.trim());
      if (parts.length === 3 || parts.length === 4) {
        const r = Number(parts[0]);
        const gC = Number(parts[1]);
        const b = Number(parts[2]);
        const a = parts.length === 4 ? Number(parts[3]) : 1;
        if (Number.isFinite(r) && Number.isFinite(gC) && Number.isFinite(b) && Number.isFinite(a)) {
          return [clamp255(r), clamp255(gC), clamp255(b), Math.max(0, Math.min(1, a))];
        }
      }
      return null;
    }
    if (s.startsWith('hsl(') || s.startsWith('hsla(')) {
      const inner = s.slice(s.indexOf('(') + 1, s.lastIndexOf(')'));
      const parts = inner.split(',').map((p) => p.trim());
      if (parts.length === 3 || parts.length === 4) {
        const h = Number(parts[0]);
        const sat = Number(parts[1]!.replace('%', '')) / 100;
        const light = Number(parts[2]!.replace('%', '')) / 100;
        const a = parts.length === 4 ? Number(parts[3]) : 1;
        if (Number.isFinite(h) && Number.isFinite(sat) && Number.isFinite(light) && Number.isFinite(a)) {
          return hslToRgba(h, sat, light, a);
        }
      }
      return null;
    }
    if (s.startsWith('hwb(')) {
      const inner = s.slice(s.indexOf('(') + 1, s.lastIndexOf(')'));
      const parts = inner.split(',').map((p) => p.trim());
      if (parts.length === 3 || parts.length === 4) {
        const h = Number(parts[0]);
        const w = Number(parts[1]!.replace('%', '')) / 100;
        const bl = Number(parts[2]!.replace('%', '')) / 100;
        const a = parts.length === 4 ? Number(parts[3]) : 1;
        if (Number.isFinite(h) && Number.isFinite(w) && Number.isFinite(bl) && Number.isFinite(a)) {
          if (w + bl >= 1) {
            const gray = clamp255((w / (w + bl)) * 255);
            return [gray, gray, gray, Math.max(0, Math.min(1, a))];
          }
          const rgb = hslToRgba(h, 1, 0.5, a);
          const scale = 1 - w - bl;
          return [
            clamp255(rgb[0] * scale + w * 255),
            clamp255(rgb[1] * scale + w * 255),
            clamp255(rgb[2] * scale + w * 255),
            rgb[3],
          ];
        }
      }
      return null;
    }
    return null;
  };

  const lerpColor = (
    c1: [number, number, number, number],
    c2: [number, number, number, number],
    t: number
  ): string => {
    const r = clamp255(c1[0] + (c2[0] - c1[0]) * t);
    const gC = clamp255(c1[1] + (c2[1] - c1[1]) * t);
    const b = clamp255(c1[2] + (c2[2] - c1[2]) * t);
    const a = Math.max(0, Math.min(1, c1[3] + (c2[3] - c1[3]) * t));
    return `rgba(${r}, ${gC}, ${b}, ${a})`;
  };

  // --- Easing resolver -----------------------------------------------------
  const bezierFn = (x1: number, y1: number, x2: number, y2: number): ((t: number) => number) => {
    const cx = 3 * x1;
    const bx = 3 * (x2 - x1) - cx;
    const ax = 1 - cx - bx;
    const cy = 3 * y1;
    const by = 3 * (y2 - y1) - cy;
    const ay = 1 - cy - by;
    const sampleX = (u: number): number => ((ax * u + bx) * u + cx) * u;
    const sampleY = (u: number): number => ((ay * u + by) * u + cy) * u;
    const sampleDX = (u: number): number => (3 * ax * u + 2 * bx) * u + cx;
    return (t: number): number => {
      if (t <= 0) return 0;
      if (t >= 1) return 1;
      let u = t;
      for (let i = 0; i < 8; i += 1) {
        const err = sampleX(u) - t;
        if (Math.abs(err) < 1e-6) break;
        const d = sampleDX(u);
        if (Math.abs(d) < 1e-6) break;
        u -= err / d;
      }
      if (u < 0 || u > 1 || Number.isNaN(u)) {
        let lo = 0;
        let hi = 1;
        u = t;
        for (let i = 0; i < 16; i += 1) {
          const x = sampleX(u);
          if (Math.abs(x - t) < 1e-6) break;
          if (t > x) lo = u;
          else hi = u;
          u = 0.5 * (lo + hi);
        }
      }
      return sampleY(u);
    };
  };

  const resolveEasingSpec = (spec?: UiEasingSpec): ((t: number) => number) => {
    if (spec === undefined || spec === null) {
      // Default: Easing.inOut(Easing.quad)
      return (t: number): number => (t < 0.5 ? 2 * t * t : 1 - Math.pow(-2 * t + 2, 2) / 2);
    }
    switch (spec.kind) {
      case 'linear':
        return (t: number): number => t;
      case 'quad':
        return (t: number): number => t * t;
      case 'cubic':
        return (t: number): number => t * t * t;
      case 'poly': {
        const n = spec.n ?? 4;
        return (t: number): number => Math.pow(t, n);
      }
      case 'sin':
        return (t: number): number => 1 - Math.cos((t * Math.PI) / 2);
      case 'circle':
        return (t: number): number => 1 - Math.sqrt(Math.max(0, 1 - t * t));
      case 'exp':
        return (t: number): number => (t <= 0 ? 0 : Math.pow(2, 10 * (t - 1)));
      case 'elastic': {
        const b = (spec.n ?? 1) * Math.PI;
        return (t: number): number =>
          1 - Math.pow(Math.cos((t * Math.PI) / 2), 3) * Math.cos(t * b);
      }
      case 'back': {
        const s = spec.n ?? 1.70158;
        return (t: number): number => t * t * ((s + 1) * t - s);
      }
      case 'bounce':
        return (t: number): number => {
          if (t < 1 / 2.75) return 7.5625 * t * t;
          if (t < 2 / 2.75) {
            const u = t - 1.5 / 2.75;
            return 7.5625 * u * u + 0.75;
          }
          if (t < 2.5 / 2.75) {
            const u = t - 2.25 / 2.75;
            return 7.5625 * u * u + 0.9375;
          }
          const u = t - 2.625 / 2.75;
          return 7.5625 * u * u + 0.984375;
        };
      case 'bezier':
        return bezierFn(spec.x1 ?? 0.25, spec.y1 ?? 0.1, spec.x2 ?? 0.25, spec.y2 ?? 1);
      case 'steps': {
        const n = Math.max(1, spec.n ?? 10);
        const next = Boolean(spec.roundToNextStep);
        return (t: number): number => {
          const clamped = Math.max(0, Math.min(1, t));
          return (next ? Math.ceil(clamped * n) : Math.floor(clamped * n)) / n;
        };
      }
      case 'in': {
        const inner = resolveEasingSpec(spec.inner);
        return (t: number): number => inner(t);
      }
      case 'out': {
        const inner = resolveEasingSpec(spec.inner);
        return (t: number): number => 1 - inner(1 - t);
      }
      case 'inOut': {
        const inner = resolveEasingSpec(spec.inner);
        return (t: number): number =>
          t < 0.5 ? inner(t * 2) / 2 : 1 - inner((1 - t) * 2) / 2;
      }
    }
    return (t: number): number => (t < 0.5 ? 2 * t * t : 1 - Math.pow(-2 * t + 2, 2) / 2);
  };

  // --- Animation helpers ---------------------------------------------------
  interface UiAnimObj {
    __isUiAnim?: true;
    type?: string;
    current: unknown;
    toValue?: unknown;
    finished?: boolean;
    cancelled?: boolean;
    reduceMotion?: boolean;
    isHigherOrder?: boolean;
    callback?: (finished?: boolean, current?: unknown) => void;
    onStart: (anim: UiAnimObj, current: unknown, ts: number, prev: UiAnimObj | null) => void;
    onFrame: (anim: UiAnimObj, ts: number) => boolean;
    [key: string]: unknown;
  }

  const isAnim = (v: unknown): v is UiAnimObj =>
    v !== null &&
    typeof v === 'object' &&
    typeof (v as UiAnimObj).onFrame === 'function' &&
    typeof (v as UiAnimObj).onStart === 'function';

  const parseUnit = (s: string): { num: number; unit: string } | null => {
    const trimmed = s.trim();
    const match = /^(-?\d+(?:\.\d+)?)([a-z%]+)$/i.exec(trimmed);
    if (!match) return null;
    const num = Number(match[1]);
    if (!Number.isFinite(num)) return null;
    return { num, unit: match[2]! };
  };

  const makeTiming = (
    toValue: unknown,
    config?: Record<string, unknown>,
    cb?: unknown,
    easingSpec?: UiEasingSpec,
    easingFnOverride?: unknown
  ): UiAnimObj => {
    const duration =
      typeof config?.duration === 'number' && Number.isFinite(config.duration)
        ? config.duration
        : 300;
    const easing: (t: number) => number =
      typeof easingFnOverride === 'function'
        ? (easingFnOverride as (t: number) => number)
        : typeof config?.easing === 'function'
          ? (config.easing as (t: number) => number)
          : resolveEasingSpec(easingSpec);
    const callback = typeof cb === 'function' ? (cb as (f?: boolean, c?: unknown) => void) : undefined;
    const reduceMotion = config?.reduceMotion === true || config?.reduceMotion === 'always';

    let mode: 'number' | 'color' | 'unit' | 'array' | 'object' | 'hold' = 'number';
    let startNum = 0;
    let endNum = 0;
    let unitStr = '';
    let startRgba: [number, number, number, number] = [0, 0, 0, 1];
    let endRgba: [number, number, number, number] = [0, 0, 0, 1];
    let startArr: number[] = [];
    let endArr: number[] = [];
    let startObj: Record<string, number> = {};
    let endObj: Record<string, number> = {};
    let startObjColors: Record<string, [number, number, number, number]> = {};
    let endObjColors: Record<string, [number, number, number, number]> = {};
    let holdValue: unknown = toValue;

    const anim: UiAnimObj = {
      __isUiAnim: true,
      type: 'timing',
      current: toValue,
      toValue,
      startTime: 0,
      progress: 0,
      callback,
      reduceMotion,
      onStart(self, current, ts, prev) {
        if (
          prev !== null &&
          prev !== undefined &&
          prev.type === 'timing' &&
          prev.toValue === self.toValue &&
          typeof prev.startTime === 'number' &&
          prev.startTime !== 0
        ) {
          self.startTime = prev.startTime;
          self.progress = prev.progress;
          return;
        }
        self.startTime = ts;
        self.progress = 0;
        const targetVal = self.toValue;
        const resolved = current !== undefined ? current : targetVal;
        self.current = resolved;

        if (typeof targetVal === 'number') {
          if (typeof resolved === 'string' && resolved.trim().endsWith('%')) {
            mode = 'hold';
            holdValue = resolved;
            return;
          }
          if (typeof resolved === 'string' && parseColorRgba(resolved) !== null) {
            mode = 'hold';
            holdValue = resolved;
            return;
          }
          mode = 'number';
          startNum = typeof resolved === 'number' ? resolved : Number(resolved);
          if (!Number.isFinite(startNum)) startNum = 0;
          endNum = targetVal;
          return;
        }
        if (typeof targetVal === 'string') {
          const cEnd = parseColorRgba(targetVal);
          if (cEnd !== null) {
            mode = 'color';
            startRgba = parseColorRgba(resolved) ?? [0, 0, 0, 0];
            endRgba = cEnd;
            return;
          }
          const uEnd = parseUnit(targetVal);
          if (uEnd !== null) {
            mode = 'unit';
            unitStr = uEnd.unit;
            endNum = uEnd.num;
            if (typeof resolved === 'string') {
              const uStart = parseUnit(resolved);
              startNum = uStart !== null ? uStart.num : 0;
            } else if (typeof resolved === 'number') {
              startNum = resolved;
            } else {
              startNum = 0;
            }
            return;
          }
          mode = 'hold';
          holdValue = targetVal;
          return;
        }
        if (Array.isArray(targetVal)) {
          mode = 'array';
          endArr = targetVal.map((x) => (typeof x === 'number' ? x : Number(x) || 0));
          const curArr = Array.isArray(resolved) ? resolved : endArr;
          startArr = endArr.map((_, i) => {
            const v = curArr[i];
            return typeof v === 'number' ? v : Number(v) || 0;
          });
          return;
        }
        if (targetVal !== null && typeof targetVal === 'object') {
          mode = 'object';
          endObj = {};
          startObj = {};
          startObjColors = {};
          endObjColors = {};
          const endRec = targetVal as Record<string, unknown>;
          const curRec =
            resolved !== null && typeof resolved === 'object'
              ? (resolved as Record<string, unknown>)
              : {};
          const keys = Object.keys(endRec);
          for (let i = 0; i < keys.length; i += 1) {
            const k = keys[i]!;
            const endColor = parseColorRgba(endRec[k]);
            if (endColor !== null) {
              endObjColors[k] = endColor;
              startObjColors[k] = parseColorRgba(curRec[k]) ?? [0, 0, 0, 0];
            } else {
              endObj[k] = Number(endRec[k]) || 0;
              startObj[k] = Number(curRec[k]) || 0;
            }
          }
          return;
        }
        mode = 'hold';
        holdValue = targetVal;
      },
      onFrame(self, ts) {
        if (duration <= 0) {
          self.current = mode === 'hold' ? holdValue : self.toValue;
          self.progress = 1;
          self.startTime = 0;
          return true;
        }
        const st = self.startTime as number;
        if (ts < st) {
          self.startTime = ts;
          self.progress = 0;
          return false;
        }
        const progress = Math.min((ts - st) / duration, 1);
        self.progress = progress;
        const done = progress >= 1;
        const eased = done ? 1 : easing(progress);
        if (mode === 'number') {
          self.current = done ? endNum : startNum + (endNum - startNum) * eased;
        } else if (mode === 'color') {
          self.current = lerpColor(startRgba, endRgba, eased);
        } else if (mode === 'unit') {
          const val = done ? endNum : startNum + (endNum - startNum) * eased;
          self.current = `${val}${unitStr}`;
        } else if (mode === 'array') {
          const out: number[] = [];
          for (let i = 0; i < endArr.length; i += 1) {
            out.push(done ? endArr[i]! : startArr[i]! + (endArr[i]! - startArr[i]!) * eased);
          }
          self.current = out;
        } else if (mode === 'object') {
          const out: Record<string, number | string> = {};
          const keys = Object.keys(endObj);
          for (let i = 0; i < keys.length; i += 1) {
            const k = keys[i]!;
            out[k] = done ? endObj[k]! : startObj[k]! + (endObj[k]! - startObj[k]!) * eased;
          }
          const cKeys = Object.keys(endObjColors);
          for (let i = 0; i < cKeys.length; i += 1) {
            const k = cKeys[i]!;
            out[k] = lerpColor(startObjColors[k]!, endObjColors[k]!, eased);
          }
          self.current = out;
        } else {
          self.current = holdValue;
        }
        if (done) {
          self.startTime = 0;
        }
        return done;
      },
    };
    return anim;
  };

  const makeSpring = (
    toValue: unknown,
    config?: Record<string, unknown>,
    cb?: unknown
  ): UiAnimObj => {
    if (Array.isArray(toValue)) {
      const targets = toValue.map((x) => (typeof x === 'number' ? x : Number(x) || 0));
      const children = targets.map((t) => makeSpring(t, config));
      const callback =
        typeof cb === 'function' ? (cb as (f?: boolean, c?: unknown) => void) : undefined;
      const reduceMotion = config?.reduceMotion === true || config?.reduceMotion === 'always';
      return {
        __isUiAnim: true,
        type: 'spring',
        current: targets.slice(),
        toValue: targets.slice(),
        callback,
        reduceMotion,
        onStart(self, current, ts, prev) {
          const curArr = Array.isArray(current) ? current : targets;
          const out: number[] = [];
          for (let i = 0; i < children.length; i += 1) {
            const c = children[i]!;
            c.onStart(c, curArr[i] ?? targets[i], ts, prev);
            out.push(Number(c.current) || 0);
          }
          self.current = out;
        },
        onFrame(self, ts) {
          let allDone = true;
          const out: number[] = [];
          for (let i = 0; i < children.length; i += 1) {
            const c = children[i]!;
            if (!c.finished) {
              const d = c.onFrame(c, ts);
              if (d) c.finished = true;
              else allDone = false;
            }
            out.push(Number(c.current) || 0);
          }
          self.current = out;
          return allDone;
        },
      };
    }
    const mass = typeof config?.mass === 'number' ? config.mass : 4;
    const overshootClamping = Boolean(config?.overshootClamping);
    const energyThreshold =
      typeof config?.energyThreshold === 'number' ? config.energyThreshold : 6e-9;
    const initVel = typeof config?.velocity === 'number' ? config.velocity : 0;
    const clampCfg = config?.clamp as { min?: number; max?: number } | undefined;
    const reduceMotion = config?.reduceMotion === true || config?.reduceMotion === 'always';
    const callback = typeof cb === 'function' ? (cb as (f?: boolean, c?: unknown) => void) : undefined;

    let stiffness = typeof config?.stiffness === 'number' ? config.stiffness : 900;
    let damping = typeof config?.damping === 'number' ? config.damping : 120;
    if (config?.duration !== undefined || config?.dampingRatio !== undefined) {
      const duration = typeof config?.duration === 'number' ? config.duration : 550;
      const dampingRatio = typeof config?.dampingRatio === 'number' ? config.dampingRatio : 1;
      const zetaCfg = Math.min(1, dampingRatio);
      const uEnergy = 12.367809965767101;
      const durationScale = dampingRatio > 1 ? Math.pow(dampingRatio, 0.9461) : 1;
      const effectiveSeconds = Math.max(1e-6, ((duration * 1.5) / 1000) * durationScale);
      const w0 = uEnergy / effectiveSeconds;
      stiffness = mass * w0 * w0;
      damping = 2 * zetaCfg * Math.sqrt(mass * stiffness);
    }
    const zeta = damping / (2 * Math.sqrt(mass * stiffness));
    const omega0 = Math.sqrt(stiffness / mass);
    const omega1 = omega0 * Math.sqrt(Math.max(0, 1 - zeta * zeta));
    const target = typeof toValue === 'number' ? toValue : Number(toValue) || 0;

    let startValue = target;
    let startTs = 0;
    let lastTs = 0;
    let vel = initVel;
    let initialEnergy = 0;

    const springEnergy = (x: number, v: number): number =>
      0.5 * stiffness * x * x + 0.5 * mass * v * v;

    return {
      __isUiAnim: true,
      type: 'spring',
      current: target,
      toValue: target,
      callback,
      reduceMotion,
      onStart(self, current, ts) {
        startValue = typeof current === 'number' ? current : Number(current) || 0;
        self.current = startValue;
        startTs = ts;
        lastTs = ts;
        vel = initVel;
        initialEnergy = springEnergy(startValue - target, vel);
      },
      onFrame(self, ts) {
        if (ts < startTs) {
          self.current = startValue;
          return false;
        }
        const delta = Math.max(0, (ts - lastTs) / 1000);
        lastTs = ts;
        const x0 = (typeof self.current === 'number' ? self.current : Number(self.current)) - target;
        const v0 = vel;
        let position: number;
        let velocity: number;
        if (Math.abs(zeta - 1) < 1e-6) {
          const decay = Math.exp(-omega0 * delta);
          position = (x0 + (v0 + omega0 * x0) * delta) * decay;
          velocity = (v0 - omega0 * (v0 + omega0 * x0) * delta) * decay;
        } else if (zeta < 1) {
          const env = Math.exp(-zeta * omega0 * delta);
          const cos = Math.cos(omega1 * delta);
          const sin = Math.sin(omega1 * delta);
          const c2 = (v0 + zeta * omega0 * x0) / omega1;
          position = env * (x0 * cos + c2 * sin);
          velocity =
            -zeta * omega0 * position + env * (-x0 * omega1 * sin + c2 * omega1 * cos);
        } else {
          const root = omega0 * Math.sqrt(zeta * zeta - 1);
          const env = Math.exp(-zeta * omega0 * delta);
          const cosh = Math.cosh(root * delta);
          const sinh = Math.sinh(root * delta);
          const c2 = (v0 + zeta * omega0 * x0) / root;
          position = env * (x0 * cosh + c2 * sinh);
          velocity = -zeta * omega0 * position + env * root * (x0 * sinh + c2 * cosh);
        }
        vel = velocity;
        let cur = target + position;
        if (clampCfg !== undefined) {
          if (typeof clampCfg.min === 'number') cur = Math.max(cur, clampCfg.min);
          if (typeof clampCfg.max === 'number') cur = Math.min(cur, clampCfg.max);
        }
        if (overshootClamping && (cur - target) * (startValue - target) < 0) {
          cur = target;
        }
        self.current = cur;
        const energy = springEnergy(cur - target, vel);
        const settled =
          initialEnergy === 0 ||
          energy / initialEnergy <= energyThreshold ||
          (overshootClamping && cur === target);
        if (settled) {
          self.current = target;
          vel = 0;
          return true;
        }
        return false;
      },
    };
  };

  const makeDecay = (config?: Record<string, unknown>, cb?: unknown): UiAnimObj => {
    const deceleration = typeof config?.deceleration === 'number' ? config.deceleration : 0.998;
    const velocityFactor = typeof config?.velocityFactor === 'number' ? config.velocityFactor : 1;
    const rubberBandEffect = Boolean(config?.rubberBandEffect);
    const rubberBandFactor =
      typeof config?.rubberBandFactor === 'number' ? config.rubberBandFactor : 0.6;
    const clampArr = Array.isArray(config?.clamp) ? (config!.clamp as [number, number]) : undefined;
    const initVel = typeof config?.velocity === 'number' ? config.velocity : 0;
    const reduceMotion = config?.reduceMotion === true || config?.reduceMotion === 'always';
    const callback = typeof cb === 'function' ? (cb as (f?: boolean, c?: unknown) => void) : undefined;

    let startTs = 0;
    let lastTs = 0;
    let vel = initVel;
    let rbBound: number | undefined;

    return {
      __isUiAnim: true,
      type: 'decay',
      current: 0,
      toValue: 0,
      callback,
      reduceMotion,
      onStart(self, current, ts) {
        self.current = typeof current === 'number' ? current : Number(current) || 0;
        startTs = ts;
        lastTs = ts;
        vel = initVel;
        rbBound = undefined;
      },
      onFrame(self, ts) {
        const elapsed = ts - startTs;
        const dt = Math.max(0, ts - lastTs);
        lastTs = ts;
        if (elapsed < 0) {
          return false;
        }
        const prevPos = typeof self.current === 'number' ? self.current : Number(self.current) || 0;
        if (clampArr !== undefined && clampArr.length === 2 && rubberBandEffect && rbBound !== undefined) {
          if (prevPos >= clampArr[0] && prevPos <= clampArr[1]) {
            self.current = rbBound;
            vel = 0;
            return true;
          }
        }
        let springAccel = 0;
        if (clampArr !== undefined && clampArr.length === 2 && rubberBandEffect) {
          if (prevPos < clampArr[0]) {
            springAccel = (clampArr[0] - prevPos) * rubberBandFactor;
            rbBound = clampArr[0];
          } else if (prevPos > clampArr[1]) {
            springAccel = (clampArr[1] - prevPos) * rubberBandFactor;
            rbBound = clampArr[1];
          }
        }
        const kv = Math.exp(-(1 - deceleration) * (elapsed / 10));
        const currentVelocity = vel * kv + springAccel;
        const position = prevPos + (currentVelocity * velocityFactor * dt) / 1000;
        if (clampArr !== undefined && clampArr.length === 2) {
          if (!rubberBandEffect) {
            if (position < clampArr[0]) {
              self.current = clampArr[0];
              vel = 0;
              return true;
            }
            if (position > clampArr[1]) {
              self.current = clampArr[1];
              vel = 0;
              return true;
            }
          } else {
            if (position < clampArr[0]) rbBound = clampArr[0];
            else if (position > clampArr[1]) rbBound = clampArr[1];
          }
        }
        vel = currentVelocity;
        self.current = position;
        let curOvershoot = 0;
        if (clampArr !== undefined && clampArr.length === 2 && rubberBandEffect) {
          if (position < clampArr[0]) curOvershoot = clampArr[0] - position;
          else if (position > clampArr[1]) curOvershoot = position - clampArr[1];
        }
        if (!Number.isFinite(vel) || (Math.abs(vel) < 1 && Math.abs(curOvershoot) < 0.5)) {
          vel = 0;
          return true;
        }
        return false;
      },
    };
  };

  const makeDelay = (delayMs: number, inner: UiAnimObj, reduceMotion?: unknown): UiAnimObj => {
    let startTs = 0;
    let started = false;
    let prevAnim: UiAnimObj | null = null;
    return {
      __isUiAnim: true,
      type: 'delay',
      isHigherOrder: true,
      current: inner.current,
      toValue: inner.toValue,
      callback: inner.callback,
      reduceMotion:
        reduceMotion === true || reduceMotion === 'always' ? true : inner.reduceMotion,
      onStart(self, current, ts, prev) {
        startTs = ts;
        started = false;
        self.current = current !== undefined ? current : inner.toValue;
        prevAnim = prev;
      },
      onFrame(self, ts) {
        if (!started) {
          if (ts - startTs < delayMs) {
            return false;
          }
          started = true;
          inner.onStart(inner, self.current, startTs + delayMs, prevAnim);
        }
        const done = inner.onFrame(inner, ts);
        self.current = inner.current;
        if (inner.__stepCompleted) {
          self.__stepCompleted = true;
          inner.__stepCompleted = false;
        }
        return done;
      },
    };
  };

  const makeRepeat = (
    inner: UiAnimObj,
    numberOfReps = 2,
    reverse = false,
    cb?: unknown,
    reduceMotion?: unknown
  ): UiAnimObj => {
    const infinite = numberOfReps === -1 || !Number.isFinite(numberOfReps);
    const callback = typeof cb === 'function' ? (cb as (f?: boolean, c?: unknown) => void) : undefined;
    let reps = 0;
    let startVal: unknown = inner.current;
    let origTarget: unknown = inner.toValue;
    return {
      __isUiAnim: true,
      type: 'repeat',
      isHigherOrder: true,
      current: inner.current,
      toValue: inner.toValue,
      callback,
      reduceMotion:
        reduceMotion === true || reduceMotion === 'always' ? true : inner.reduceMotion,
      onStart(self, current, ts, prev) {
        reps = 0;
        startVal = current;
        origTarget = inner.toValue;
        inner.onStart(inner, current, ts, prev);
        self.current = inner.current;
      },
      onFrame(self, ts) {
        const done = inner.onFrame(inner, ts);
        self.current = inner.current;
        if (!done) return false;
        if (typeof inner.callback === 'function') {
          inner.callback(true, inner.current);
        }
        reps += 1;
        if (!infinite && reps >= numberOfReps) {
          return true;
        }
        const rev = reverse && reps % 2 === 1;
        const nextStart = rev ? origTarget : startVal;
        const nextTarget = rev ? startVal : origTarget;
        inner.toValue = nextTarget;
        inner.onStart(inner, nextStart, ts, null);
        self.current = inner.current;
        return false;
      },
    };
  };

  const makeSequence = (anims: UiAnimObj[], reduceMotion?: unknown): UiAnimObj => {
    let idx = 0;
    const first = anims[0];
    return {
      __isUiAnim: true,
      type: 'sequence',
      isHigherOrder: true,
      current: first?.current,
      toValue: first?.toValue,
      reduceMotion:
        reduceMotion === true || reduceMotion === 'always' ? true : first?.reduceMotion,
      callback(finished, current) {
        if (finished) return;
        for (let i = idx; i < anims.length; i += 1) {
          const step = anims[i];
          if (step !== undefined && typeof step.callback === 'function') {
            step.callback(false, current);
          }
        }
      },
      onStart(self, current, ts, prev) {
        idx = 0;
        if (first !== undefined) {
          first.onStart(first, current, ts, prev);
          self.current = first.current;
        }
      },
      onFrame(self, ts) {
        const active = anims[idx];
        if (active === undefined) return true;
        const done = active.onFrame(active, ts);
        self.current = active.current;
        if (!done) return false;
        active.finished = true;
        self.__stepCompleted = true;
        const stepCb = active.callback;
        const stepVal = active.current;
        if (typeof stepCb === 'function') {
          afterTickCallbacks.push(() => {
            stepCb(true, stepVal);
          });
        }
        idx += 1;
        const next = anims[idx];
        if (next === undefined) return true;
        next.onStart(next, active.current, ts, null);
        self.current = next.current;
        return false;
      },
    };
  };

  const makeClamp = (config: Record<string, unknown>, inner: UiAnimObj): UiAnimObj => {
    const minV = typeof config?.min === 'number' ? config.min : undefined;
    const maxV = typeof config?.max === 'number' ? config.max : undefined;
    const clampVal = (v: unknown): unknown => {
      if (typeof v !== 'number') return v;
      let c = v;
      if (minV !== undefined) c = Math.max(c, minV);
      if (maxV !== undefined) c = Math.min(c, maxV);
      return c;
    };
    return {
      __isUiAnim: true,
      type: 'clamp',
      isHigherOrder: true,
      current: clampVal(inner.current),
      toValue: inner.toValue,
      callback: inner.callback,
      reduceMotion: inner.reduceMotion,
      onStart(self, current, ts, prev) {
        inner.onStart(inner, current, ts, prev);
        self.current = clampVal(inner.current);
      },
      onFrame(self, ts) {
        const done = inner.onFrame(inner, ts);
        self.current = clampVal(inner.current);
        return done;
      },
    };
  };

  const hydrateDescriptor = (raw: unknown): unknown => {
    if (isAnim(raw)) return raw;
    if (raw === null || typeof raw !== 'object') return raw;
    const d = raw as UiAnimDescriptor;
    if (d.__uiAnimDesc !== true) return raw;
    switch (d.type) {
      case 'timing':
        return makeTiming(d.toValue, d.config, d.callback, d.easingSpec, d.easingFn);
      case 'spring':
        return makeSpring(d.toValue, d.config, d.callback);
      case 'decay':
        return makeDecay(d.config, d.callback);
      case 'delay':
        return makeDelay(d.delayMs ?? 0, hydrateDescriptor(d.inner) as UiAnimObj, d.reduceMotion);
      case 'repeat':
        return makeRepeat(
          hydrateDescriptor(d.inner) as UiAnimObj,
          d.numberOfReps ?? 2,
          Boolean(d.reverse),
          d.callback,
          d.reduceMotion
        );
      case 'sequence': {
        const list = Array.isArray(d.animations)
          ? d.animations.map((a) => hydrateDescriptor(a) as UiAnimObj)
          : [];
        return makeSequence(list, d.reduceMotion);
      }
      case 'clamp':
        return makeClamp(
          { min: d.min, max: d.max },
          hydrateDescriptor(d.inner) as UiAnimObj
        );
    }
    return raw;
  };

  // --- UI Mutables, Mappers & Frame Loop -----------------------------------
  interface UiMutableEntry {
    id: number;
    sync: { getBlocking: () => unknown; setBlocking: (v: unknown) => void };
    value: unknown;
    animation: UiAnimObj | null;
    pendingStart: { animation: UiAnimObj; previous: UiAnimObj | null } | null;
    listeners: Record<number, (val: unknown) => void>;
    onWriteRn: ((id: number) => void) | null;
  }

  interface UiMapperEntry {
    id: number;
    coreId: number;
    worklet: () => unknown;
    viewTags: number[];
    isStyle: boolean;
    deps: Record<number, true>;
    lastStyle: Record<string, unknown> | null;
    styleAnims: Record<string, { anim: UiAnimObj; pendingStart: boolean }> | null;
    onSettleRn: ((style: Record<string, unknown>) => void) | null;
    dirty: boolean;
    disposed: boolean;
  }

  const mutables: Record<number, UiMutableEntry> = {};
  const mutableMappers: Record<number, Record<number, true>> = {};
  const inlineBindings: Record<number, { mutableId: number; viewTag: number; propKey: string }> = {};
  let nextInlineBindingId = 1;
  const mappers: Record<number, UiMapperEntry> = {};
  const coreIdToMapperId: Record<number, number> = {};
  let nextUiMapperId = 1;
  let activeMapperId = 0;
  let activeTickTs: number | null = null;
  let loopArmed = false;
  let flushPending = false;
  const afterTickCallbacks: Array<() => void> = [];

  const scheduleRn = (fn: ((v: Record<string, unknown>) => void) | null, arg: Record<string, unknown>): void => {
    if (fn === null) return;
    if (
      g.__workletsModuleProxy !== undefined &&
      typeof g.__workletsModuleProxy.scheduleOnRNDirect === 'function'
    ) {
      g.__workletsModuleProxy.scheduleOnRNDirect(fn, arg);
    }
  };

  let syncSettledOut: Array<{ mapperId: number; style: Record<string, unknown> }> | null = null;

  const publishStyleOnUi = (
    mapperId: number,
    tags: number[],
    style: Record<string, unknown>,
    onSettleRn: ((s: Record<string, unknown>) => void) | null,
    settled: boolean
  ): void => {
    const proxy = g.__reanimatedModuleProxy;
    for (let i = 0; i < tags.length; i += 1) {
      const tag = tags[i]!;
      if (proxy !== undefined && typeof proxy.setViewStyle === 'function') {
        proxy.setViewStyle(tag, style);
      }
    }
    if (
      proxy !== undefined &&
      typeof proxy.flushViewOverlay === 'function' &&
      tags.length > 0 &&
      (activeTickTs === null ||
        (g as unknown as { originalUpdateProps?: unknown }).originalUpdateProps !== undefined)
    ) {
      proxy.flushViewOverlay();
    }
    if (typeof g._updateProps === 'function' && tags.length > 0) {
      const ops: Array<{
        tag: number;
        shadowNodeWrapper: { tag: number };
        updates: Record<string, unknown>;
      }> = [];
      for (let i = 0; i < tags.length; i += 1) {
        const tag = tags[i]!;
        ops.push({ tag, shadowNodeWrapper: { tag }, updates: style });
      }
      g._updateProps(ops);
    }
    if (settled) {
      if (syncSettledOut !== null) {
        syncSettledOut.push({ mapperId, style: { ...style } });
      } else if (onSettleRn !== null) {
        scheduleRn(onSettleRn, style);
      }
    }
  };

  const hasActiveAnimations = (): boolean => {
    const mKeys = Object.keys(mutables);
    for (let i = 0; i < mKeys.length; i += 1) {
      if (mutables[Number(mKeys[i])]!.animation !== null) return true;
    }
    const mpKeys = Object.keys(mappers);
    for (let i = 0; i < mpKeys.length; i += 1) {
      const mp = mappers[Number(mpKeys[i])]!;
      if (!mp.disposed && mp.styleAnims !== null) return true;
    }
    return false;
  };

  const runSingleMapper = (mapper: UiMapperEntry): void => {
    if (mapper.disposed) return;
    mapper.dirty = false;
    const prevMapper = activeMapperId;
    activeMapperId = mapper.id;
    let result: unknown;
    try {
      result = mapper.worklet();
    } catch (err) {
      console.log('[reanimated-ui-mapper-err]', String(err));
      return;
    } finally {
      activeMapperId = prevMapper;
    }
    if (!mapper.isStyle || result === null || typeof result !== 'object') {
      return;
    }
    const styleObj = result as Record<string, unknown>;
    const keys = Object.keys(styleObj);
    let hasAnims = false;
    for (let i = 0; i < keys.length; i += 1) {
      if (isAnim(styleObj[keys[i]!])) {
        hasAnims = true;
        break;
      }
    }
    if (!hasAnims) {
      mapper.styleAnims = null;
      mapper.lastStyle = { ...styleObj };
      publishStyleOnUi(
        mapper.id,
        mapper.viewTags,
        styleObj,
        mapper.onSettleRn,
        tickHasSettlingStep || !hasActiveAnimations()
      );
      return;
    }
    const nextAnims: Record<string, { anim: UiAnimObj; pendingStart: boolean }> = {};
    const resolved: Record<string, unknown> = {};
    for (let i = 0; i < keys.length; i += 1) {
      const k = keys[i]!;
      const v = styleObj[k];
      if (isAnim(v)) {
        const startVal = mapper.lastStyle !== null ? mapper.lastStyle[k] : undefined;
        if (activeTickTs !== null) {
          v.onStart(v, startVal, activeTickTs, null);
          nextAnims[k] = { anim: v, pendingStart: false };
          resolved[k] = v.current;
        } else {
          nextAnims[k] = { anim: v, pendingStart: true };
          resolved[k] = startVal !== undefined ? startVal : v.toValue;
        }
      } else {
        resolved[k] = v;
      }
    }
    mapper.styleAnims = nextAnims;
    mapper.lastStyle = resolved;
    ensureUiLoop();
  };

  const dispatchCoreMapper = (coreId: number): void => {
    const mapperId = coreIdToMapperId[coreId];
    if (mapperId === undefined) return;
    const mapper = mappers[mapperId];
    if (mapper !== undefined && !mapper.disposed && mapper.dirty) {
      runSingleMapper(mapper);
    }
  };

  let tickHasSettlingStep = false;
  let isFlushingMappers = false;
  let batchDepth = 0;
  let dirtyIds: number[] = [];

  const enqueueDirtyMapper = (mp: UiMapperEntry): void => {
    if (!mp.dirty) {
      mp.dirty = true;
      dirtyIds.push(mp.id);
    }
  };

  const hasDirtyUiMappers = (): boolean => dirtyIds.length > 0;

  const flushDirtyMappers = (nowMs: number): void => {
    if (isFlushingMappers || dirtyIds.length === 0) return;
    isFlushingMappers = true;
    flushPending = false;
    const ranThisFlush: Record<number, true> = {};
    try {
      const proxy = g.__reanimatedModuleProxy;
      for (let pass = 0; pass < 16 && dirtyIds.length > 0; pass += 1) {
        const batch = dirtyIds;
        dirtyIds = [];
        let anyEligible = false;
        const eligible: UiMapperEntry[] = [];
        for (let i = 0; i < batch.length; i += 1) {
          const mp = mappers[batch[i]!];
          if (mp === undefined || mp.disposed || !mp.dirty) {
            continue;
          }
          if (ranThisFlush[mp.id]) {
            mp.dirty = false;
          } else {
            ranThisFlush[mp.id] = true;
            anyEligible = true;
            eligible.push(mp);
            if (proxy !== undefined && mp.coreId > 0) {
              proxy.markUiMapperDirty?.(mp.coreId);
            }
          }
        }
        if (!anyEligible) break;
        if (proxy !== undefined && typeof proxy.runUiFrameTick === 'function') {
          proxy.runUiFrameTick(nowMs, dispatchCoreMapper);
        } else {
          for (let i = 0; i < eligible.length; i += 1) {
            const mp = eligible[i]!;
            if (!mp.disposed && mp.dirty) {
              runSingleMapper(mp);
            }
          }
        }
      }
    } finally {
      isFlushingMappers = false;
    }
  };

  const markDependentMappersDirty = (mutable: UiMutableEntry): void => {
    const depMap = mutableMappers[mutable.id];
    if (depMap === undefined) return;
    const depKeys = Object.keys(depMap);
    const proxy = g.__reanimatedModuleProxy;
    let anyDirty = false;
    for (let i = 0; i < depKeys.length; i += 1) {
      const mp = mappers[Number(depKeys[i])];
      if (mp !== undefined && !mp.disposed && mp.id !== activeMapperId) {
        enqueueDirtyMapper(mp);
        anyDirty = true;
        if (proxy !== undefined && typeof proxy.markUiMapperDirty === 'function' && mp.coreId > 0) {
          proxy.markUiMapperDirty(mp.coreId);
        }
      }
    }
    if (anyDirty && activeTickTs === null && batchDepth === 0 && !isFlushingMappers) {
      flushDirtyMappers(api.lastFrameTs);
    }
  };

  const stepUiFrame = (rawTs: number): void => {
    loopArmed = false;
    let ts = rawTs;
    if (typeof g._getAnimationTimestamp === 'function') {
      try {
        ts = g._getAnimationTimestamp();
      } catch {
        ts = rawTs;
      }
    }
    api.frameCount += 1;
    api.lastFrameTs = ts;
    if (Array.isArray(g.__reanimatedUiFrameLog)) {
      g.__reanimatedUiFrameLog.push(ts);
    }
    activeTickTs = ts;
    tickHasSettlingStep = false;
    try {
      // 1. Step all active SharedValue animations
      const mKeys = Object.keys(mutables);
      for (let i = 0; i < mKeys.length; i += 1) {
        const m = mutables[Number(mKeys[i])]!;
        const anim = m.animation;
        if (anim === null) continue;
        let startedThisTick = false;
        if (m.pendingStart !== null && m.pendingStart.animation === anim) {
          anim.onStart(anim, m.value, ts, m.pendingStart.previous);
          m.pendingStart = null;
          startedThisTick = true;
        }
        const prevVal = m.value;
        anim.__stepCompleted = false;
        const done = anim.onFrame(anim, ts);
        const stepCompleted = Boolean(anim.__stepCompleted);
        anim.__stepCompleted = false;
        if (done || stepCompleted) {
          tickHasSettlingStep = true;
        }
        m.value = anim.current;
        m.sync.setBlocking(m.value);
        if (done) {
          m.animation = null;
          anim.finished = true;
        }
        if (
          done ||
          stepCompleted ||
          !Object.is(prevVal, m.value) ||
          (typeof m.value === 'object' && m.value !== null)
        ) {
          const lKeys = Object.keys(m.listeners);
          for (let j = 0; j < lKeys.length; j += 1) {
            const l = m.listeners[Number(lKeys[j])];
            if (typeof l === 'function') l(m.value);
          }
          const ibKeys = Object.keys(inlineBindings);
          for (let j = 0; j < ibKeys.length; j += 1) {
            const b = inlineBindings[Number(ibKeys[j])]!;
            if (b.mutableId === m.id) {
              const stylePatch: Record<string, unknown> = {};
              stylePatch[b.propKey] = m.value;
              publishStyleOnUi(0, [b.viewTag], stylePatch, null, false);
            }
          }
          markDependentMappersDirty(m);
        }
        if (done && m.onWriteRn !== null) {
          const depMap = mutableMappers[m.id];
          if (depMap === undefined || Object.keys(depMap).length === 0) {
            g.__workletsModuleProxy?.scheduleOnRNDirect?.(m.onWriteRn, m.id);
          }
        }
        if (done && typeof anim.callback === 'function') {
          const cb = anim.callback;
          const finalVal = anim.current;
          afterTickCallbacks.push(() => {
            cb(true, finalVal);
          });
        }
      }

      // 2. Step all active inline style animations
      const mpKeys = Object.keys(mappers);
      for (let i = 0; i < mpKeys.length; i += 1) {
        const mp = mappers[Number(mpKeys[i])]!;
        if (mp.disposed || mp.styleAnims === null) continue;
        const sKeys = Object.keys(mp.styleAnims);
        const outStyle: Record<string, unknown> = mp.lastStyle !== null ? { ...mp.lastStyle } : {};
        let allDone = true;
        let anyStepCompleted = false;
        for (let j = 0; j < sKeys.length; j += 1) {
          const k = sKeys[j]!;
          const entry = mp.styleAnims[k]!;
          if (entry.pendingStart) {
            entry.anim.onStart(entry.anim, outStyle[k], ts, null);
            entry.pendingStart = false;
          }
          if (!entry.anim.finished) {
            entry.anim.__stepCompleted = false;
            const done = entry.anim.onFrame(entry.anim, ts);
            if (entry.anim.__stepCompleted) {
              anyStepCompleted = true;
              entry.anim.__stepCompleted = false;
            }
            outStyle[k] = entry.anim.current;
            if (done) {
              entry.anim.finished = true;
              if (typeof entry.anim.callback === 'function') {
                const cb = entry.anim.callback;
                const val = entry.anim.current;
                afterTickCallbacks.push(() => {
                  cb(true, val);
                });
              }
            } else {
              allDone = false;
            }
          } else {
            outStyle[k] = entry.anim.current;
          }
        }
        mp.lastStyle = outStyle;
        if (allDone) {
          mp.styleAnims = null;
        }
        publishStyleOnUi(mp.id, mp.viewTags, outStyle, mp.onSettleRn, allDone || anyStepCompleted);
      }

      // 3. Flush all dirty UI mappers + ViewOverlayStore BEFORE step/completion
      // callbacks fire so views and settled React updates precede notifications.
      flushDirtyMappers(ts);

      // 4. Run after-tick callbacks (e.g. withSequence step callbacks starting sibling animations)
      while (afterTickCallbacks.length > 0) {
        const cb = afterTickCallbacks.shift()!;
        cb();
      }

      // 5. Flush any mappers dirtied by after-tick callbacks.
      if (hasDirtyUiMappers()) {
        flushDirtyMappers(ts);
      }
    } finally {
      afterTickCallbacks.length = 0;
      activeTickTs = null;
    }

    if (hasActiveAnimations()) {
      ensureUiLoop();
    }
  };

  const ensureUiLoop = (): void => {
    if (loopArmed) return;
    const raf =
      typeof g.__nativeRequestAnimationFrame === 'function'
        ? g.__nativeRequestAnimationFrame
        : g.requestAnimationFrame;
    if (typeof raf === 'function') {
      loopArmed = true;
      raf(stepUiFrame);
    }
  };

  const api: UiRuntimeApi = {
    version: 1,
    frameCount: 0,
    lastFrameTs: 0,
    getFrameStats() {
      let active = 0;
      const mKeys = Object.keys(mutables);
      for (let i = 0; i < mKeys.length; i += 1) {
        if (mutables[Number(mKeys[i])]!.animation !== null) active += 1;
      }
      return { frameCount: api.frameCount, lastFrameTs: api.lastFrameTs, activeAnimations: active };
    },
    registerMutable(id, sync, initial, onWriteRn) {
      if (mutables[id] === undefined) {
        mutables[id] = {
          id,
          sync,
          value: initial,
          animation: null,
          pendingStart: null,
          listeners: {},
          onWriteRn: typeof onWriteRn === 'function' ? onWriteRn : null,
        };
      } else if (typeof onWriteRn === 'function' && mutables[id]!.onWriteRn === null) {
        mutables[id]!.onWriteRn = onWriteRn;
      }
    },
    getMutableValue(id) {
      const m = mutables[id];
      if (m === undefined) return undefined;
      if (activeMapperId > 0) {
        if (mutableMappers[id] === undefined) {
          mutableMappers[id] = {};
        }
        mutableMappers[id]![activeMapperId] = true;
        const mp = mappers[activeMapperId];
        if (mp !== undefined) mp.deps[id] = true;
      }
      const synced = m.sync.getBlocking();
      m.value = synced;
      return synced;
    },
    setMutableValue(id, next, collectSettled?: boolean) {
      const m = mutables[id];
      if (m === undefined) return undefined;
      const hydrated = hydrateDescriptor(next);
      if (isAnim(hydrated)) {
        if (hydrated.reduceMotion === true) {
          if (m.animation !== null) {
            const prev = m.animation;
            m.animation = null;
            m.pendingStart = null;
            prev.cancelled = true;
            if (typeof prev.callback === 'function') prev.callback(false, m.value);
          }
          m.value = hydrated.toValue !== undefined ? hydrated.toValue : hydrated.current;
          m.sync.setBlocking(m.value);
          markDependentMappersDirty(m);
          if (typeof hydrated.callback === 'function') hydrated.callback(true, m.value);
          return undefined;
        }
        const prev = m.animation;
        m.animation = null;
        m.pendingStart = null;
        if (prev !== null && prev !== hydrated) {
          prev.cancelled = true;
          if (typeof prev.callback === 'function') prev.callback(false, m.value);
        }
        if (m.animation !== null && m.animation !== hydrated) {
          (m.animation as UiAnimObj).cancelled = true;
        }
        m.animation = hydrated;
        if (activeTickTs !== null) {
          hydrated.onStart(hydrated, m.value, activeTickTs, prev);
          m.pendingStart = null;
        } else {
          m.pendingStart = { animation: hydrated, previous: prev };
        }
        ensureUiLoop();
        return undefined;
      }
      if (m.animation !== null) {
        const prev = m.animation;
        m.animation = null;
        m.pendingStart = null;
        prev.cancelled = true;
        if (typeof prev.callback === 'function') prev.callback(false, m.value);
      }
      m.value = hydrated;
      m.sync.setBlocking(hydrated);
      const lKeys = Object.keys(m.listeners);
      for (let i = 0; i < lKeys.length; i += 1) {
        const l = m.listeners[Number(lKeys[i])];
        if (typeof l === 'function') l(hydrated);
      }
      if (collectSettled) {
        const collected: Array<{ mapperId: number; style: Record<string, unknown> }> = [];
        const prevOut = syncSettledOut;
        syncSettledOut = collected;
        try {
          markDependentMappersDirty(m);
        } finally {
          syncSettledOut = prevOut;
        }
        return collected;
      }
      markDependentMappersDirty(m);
      return undefined;
    },
    cancelMutableAnimation(id, silent) {
      const m = mutables[id];
      if (m === undefined || m.animation === null) return;
      const prev = m.animation;
      m.animation = null;
      m.pendingStart = null;
      prev.cancelled = true;
      if (!silent && typeof prev.callback === 'function') {
        prev.callback(false, m.value);
      }
    },
    addMutableListener(id, listenerId, fn) {
      const m = mutables[id];
      if (m !== undefined) m.listeners[listenerId] = fn;
    },
    removeMutableListener(id, listenerId) {
      const m = mutables[id];
      if (m !== undefined) delete m.listeners[listenerId];
    },
    bindInlineMutable(mutableId, viewTag, propKey) {
      const id = nextInlineBindingId;
      nextInlineBindingId += 1;
      inlineBindings[id] = { mutableId, viewTag, propKey };
      return id;
    },
    unbindInlineMutable(bindingId) {
      delete inlineBindings[bindingId];
    },
    startMapper(worklet, initialDeps, viewTags, isStyle, initialStyle, onSettleRn, runImmediately) {
      const id = nextUiMapperId;
      nextUiMapperId += 1;
      const proxy = g.__reanimatedModuleProxy;
      const coreId =
        proxy !== undefined && typeof proxy.registerUiMapper === 'function'
          ? proxy.registerUiMapper(0, 0)
          : 0;
      const entry: UiMapperEntry = {
        id,
        coreId,
        worklet,
        viewTags: Array.isArray(viewTags) ? viewTags.slice() : [],
        isStyle,
        deps: {},
        lastStyle: initialStyle !== null ? { ...initialStyle } : null,
        styleAnims: null,
        onSettleRn,
        dirty: false,
        disposed: false,
      };
      mappers[id] = entry;
      if (coreId > 0) {
        coreIdToMapperId[coreId] = id;
      }
      for (let i = 0; i < initialDeps.length; i += 1) {
        const depId = initialDeps[i]!;
        entry.deps[depId] = true;
        if (mutableMappers[depId] === undefined) {
          mutableMappers[depId] = {};
        }
        mutableMappers[depId]![id] = true;
      }
      if (runImmediately) {
        runSingleMapper(entry);
      }
      return id;
    },
    updateMapperTags(mapperId, viewTags) {
      const mp = mappers[mapperId];
      if (mp !== undefined && !mp.disposed) {
        mp.viewTags = Array.isArray(viewTags) ? viewTags.slice() : [];
      }
    },
    stopMapper(mapperId) {
      const mp = mappers[mapperId];
      if (mp === undefined) return;
      mp.disposed = true;
      mp.styleAnims = null;
      const depKeys = Object.keys(mp.deps);
      for (let i = 0; i < depKeys.length; i += 1) {
        const depMap = mutableMappers[Number(depKeys[i])];
        if (depMap !== undefined) delete depMap[mapperId];
      }
      if (mp.coreId > 0) {
        delete coreIdToMapperId[mp.coreId];
        const proxy = g.__reanimatedModuleProxy;
        if (proxy !== undefined && typeof proxy.unregisterUiMapper === 'function') {
          proxy.unregisterUiMapper(mp.coreId);
        }
      }
      delete mappers[mapperId];
    },
    runInBatch(fn) {
      batchDepth += 1;
      try {
        fn();
      } finally {
        batchDepth -= 1;
        if (batchDepth === 0 && activeTickTs === null && !isFlushingMappers && dirtyIds.length > 0) {
          flushDirtyMappers(api.lastFrameTs);
        }
      }
    },
    withTiming: (toValue, config, cb) => makeTiming(toValue, config, cb),
    withSpring: (toValue, config, cb) => makeSpring(toValue, config, cb),
    withDecay: (config, cb) => makeDecay(config, cb),
    withSequence: (...args) => {
      const hasRm = typeof args[0] === 'string' && args.length > 1;
      const rm = hasRm ? args[0] : undefined;
      const list = (hasRm ? args.slice(1) : args).map((a) => hydrateDescriptor(a) as UiAnimObj);
      return makeSequence(list, rm);
    },
    withDelay: (delayMs, anim, rm) => makeDelay(delayMs, hydrateDescriptor(anim) as UiAnimObj, rm),
    withRepeat: (anim, reps, reverse, cb, rm) =>
      makeRepeat(hydrateDescriptor(anim) as UiAnimObj, reps, reverse, cb, rm),
    withClamp: (config, anim) => makeClamp(config, hydrateDescriptor(anim) as UiAnimObj),
    cancelAnimation: (sv) => {
      if (sv !== null && typeof sv === 'object' && typeof (sv as UiMutableBridge).__mutableId === 'number') {
        api.cancelMutableAnimation((sv as UiMutableBridge).__mutableId!, false);
      }
    },
    hydrateDescriptor,
  };

  g.__reanimatedUi = api;
  return true;
}

let uiEngineInstalled = false;

/** Ensures `globalThis.__reanimatedUi` is installed on the UI Hermes runtime. */
export function ensureUiReanimatedEngine(): boolean {
  if (uiEngineInstalled) {
    return true;
  }
  const g = globalThis as unknown as { __workletsModuleProxy?: unknown };
  if (g.__workletsModuleProxy === undefined) {
    return false;
  }
  try {
    // eslint-disable-next-line @typescript-eslint/no-require-imports
    const worklets = require('react-native-worklets') as {
      runOnUISync?: (fn: () => boolean) => boolean;
    };
    if (typeof worklets.runOnUISync === 'function') {
      worklets.runOnUISync(installUiReanimatedEngine);
      uiEngineInstalled = true;
      return true;
    }
  } catch {
    return false;
  }
  return false;
}
