/**
 * `createAnimatedComponent`
 *
 * Renders the wrapped host component and keeps the `style`/`animatedProps` it is
 * given in sync with the shared values behind them: animated style handles are
 * resolved to their current value on every render and subscribed to, so a frame
 * update re-renders the view.
 */
import type { StyleProps } from './commonTypes';
import { LayoutAnimationType } from './commonTypes';
import { hasStyleAnimations, withStyleAnimation } from './animations';
import { isAnimatedProps, isAnimatedStyleHandle, subscribeToAnimatedValue } from './hooks';
import { addFrameTask, removeFrameTask } from './internal/frameLoop';
import { IS_JEST, tryRequire } from './internal/runtime';
import { ensureUiReanimatedEngine, type UiRuntimeApi } from './internal/uiEngine';
import { isSharedValue } from './isSharedValue';
import {
  configureLayoutAnimationBatch,
  maybeBuild,
} from './layoutAnimations';
import { getReact, viewTagOf, type HostInstanceLike } from './internal/react';
import { dispatchCommand, findNodeHandle } from './platformFunctions';
import { logger } from './logger';

function uiUpdateEnteringProps(tag: number, updates: Record<string, unknown>): void {
  'worklet';
  const g = globalThis as unknown as {
    _updateProps?: (
      operations: Array<{
        tag: number;
        shadowNodeWrapper: { tag: number };
        updates: Record<string, unknown>;
      }>
    ) => void;
    _notifyAboutProgress?: (tag: number, value: Record<string, unknown>) => void;
  };
  if (typeof g._updateProps === 'function') {
    g._updateProps([{ tag, shadowNodeWrapper: { tag }, updates }]);
  }
  if (typeof g._notifyAboutProgress === 'function') {
    g._notifyAboutProgress(tag, updates);
  }
}

function uiClearExitingSnapshot(tag: number): void {
  'worklet';
  const g = globalThis as unknown as {
    _notifyAboutProgress?: (tag: number, value: unknown) => void;
  };
  if (typeof g._notifyAboutProgress === 'function') {
    g._notifyAboutProgress(tag, null);
  }
}

/** Upper bound on the animated styles a single view may carry. */
const MAX_ANIMATED_STYLES = 64;

export interface Options<P> {
  setNativeProps?: (ref: unknown, props: P) => void;
  jsProps?: string[];
}

export type AnyProps = Record<string, unknown>;

/** Flattens nested style arrays into a single list. */
export function flattenStyles(style: unknown, out: unknown[] = []): unknown[] {
  if (style === null || style === undefined || style === false) {
    return out;
  }
  if (Array.isArray(style)) {
    for (const entry of style) {
      flattenStyles(entry, out);
    }
    return out;
  }
  out.push(style);
  return out;
}

/**
 * Replaces shared values used inline in a style (`style={{ width: sv }}`) with
 * their current value, remembering them so the component can subscribe.
 */
export function resolveInlineSharedValues(value: unknown, shared: unknown[] = []): unknown {
  if (isSharedValue(value)) {
    shared.push(value);
    return value.value;
  }
  if (Array.isArray(value)) {
    return value.map((entry) => resolveInlineSharedValues(entry, shared));
  }
  if (value !== null && typeof value === 'object' && !isAnimatedStyleHandle(value)) {
    const resolved: Record<string, unknown> = {};
    for (const [key, entry] of Object.entries(value as Record<string, unknown>)) {
      resolved[key] = resolveInlineSharedValues(entry, shared);
    }
    return resolved;
  }
  return value;
}

function isPseudoSelectorObject(value: unknown): value is Record<string, unknown> {
  if (value === null || typeof value !== 'object' || Array.isArray(value) || isSharedValue(value)) {
    return false;
  }
  const keys = Object.keys(value as Record<string, unknown>);
  return keys.some((k) => k.startsWith(':'));
}

function stripPseudoSelectors(
  record: Record<string, unknown>,
  foundPseudo: { detected: boolean }
): Record<string, unknown> {
  const out: Record<string, unknown> = {};
  for (const [key, val] of Object.entries(record)) {
    if (isPseudoSelectorObject(val)) {
      foundPseudo.detected = true;
      if ('default' in val && val.default !== undefined) {
        out[key] = val.default;
      }
    } else {
      out[key] = val;
    }
  }
  return out;
}

function resolveStyleEntry(entry: unknown, shared: unknown[] = []): unknown {
  if (isAnimatedStyleHandle(entry)) {
    const raw = entry.getCurrentStyle() as Record<string, unknown>;
    return stripPseudoSelectors(raw, { detected: false });
  }
  if (entry !== null && typeof entry === 'object' && isAnimatedProps(entry)) {
    return stripPseudoSelectors({ ...(entry as Record<string, unknown>) }, { detected: false });
  }
  const inline = resolveInlineSharedValues(entry, shared);
  if (inline !== null && typeof inline === 'object' && !Array.isArray(inline)) {
    return stripPseudoSelectors(inline as Record<string, unknown>, { detected: false });
  }
  return inline;
}

const inertResponderHandler = (): boolean => false;

/** Resolves animated styles/props of `props` into plain values. */
export function resolveAnimatedProps(props: AnyProps): AnyProps {
  const {
    style,
    animatedProps,
    entering,
    exiting,
    layout,
    sharedTransitionTag,
    sharedTransitionStyle,
    ...rest
  } = props;
  void sharedTransitionTag;
  void sharedTransitionStyle;
  const resolved: AnyProps = { ...rest };
  if (style !== undefined) {
    // Animated components always hand the host an array: a single style object
    // and a style array behave identically, and the shape stays predictable.
    resolved.style = flattenStyles(style).map((entry) => resolveStyleEntry(entry));
  }
  const pseudoInAnimatedProps = { detected: false };
  if (animatedProps !== undefined) {
    const entries = flattenStyles(animatedProps);
    const merged: AnyProps = {};
    for (const entry of entries) {
      if (isAnimatedStyleHandle(entry)) {
        Object.assign(
          merged,
          stripPseudoSelectors(
            entry.getCurrentStyle() as Record<string, unknown>,
            pseudoInAnimatedProps
          )
        );
      } else if (entry !== null && typeof entry === 'object' && !Array.isArray(entry)) {
        Object.assign(
          merged,
          stripPseudoSelectors(entry as Record<string, unknown>, pseudoInAnimatedProps)
        );
      }
    }
    Object.assign(resolved, merged);
  }
  if (pseudoInAnimatedProps.detected && typeof resolved.onStartShouldSetResponder !== 'function') {
    resolved.onStartShouldSetResponder = inertResponderHandler;
  }
  void entering;
  void exiting;
  void layout;
  return resolved;
}

/** Collects the animated values found in the props of an animated component. */
function collectAnimatedValues(props: AnyProps): unknown[] {
  const values: unknown[] = [];
  for (const style of flattenStyles(props.style).slice(0, MAX_ANIMATED_STYLES)) {
    values.push(style);
  }
  if (props.animatedProps !== undefined) {
    for (const entry of flattenStyles(props.animatedProps)) {
      values.push(entry);
    }
  }
  return values;
}

function uiBindInlineMutable(mutableId: number, viewTag: number, propKey: string): number {
  'worklet';
  const g = globalThis as unknown as { __reanimatedUi?: UiRuntimeApi };
  return g.__reanimatedUi !== undefined
    ? g.__reanimatedUi.bindInlineMutable(mutableId, viewTag, propKey)
    : 0;
}

function uiUnbindInlineMutable(bindingId: number): void {
  'worklet';
  const g = globalThis as unknown as { __reanimatedUi?: UiRuntimeApi };
  g.__reanimatedUi?.unbindInlineMutable(bindingId);
}

function collectInlineStyleSharedValueBindings(
  style: unknown,
  out: Array<{ propKey: string; mutableId: number }>
): void {
  if (style === null || style === undefined) return;
  if (Array.isArray(style)) {
    for (let i = 0; i < style.length; i += 1) {
      collectInlineStyleSharedValueBindings(style[i], out);
    }
    return;
  }
  if (typeof style !== 'object' || isAnimatedStyleHandle(style)) return;
  const rec = style as Record<string, unknown>;
  for (const key of Object.keys(rec)) {
    const val = rec[key];
    if (
      val !== null &&
      typeof val === 'object' &&
      '_isReanimatedSharedValue' in (val as object)
    ) {
      const id = (val as { __mutableId?: number }).__mutableId;
      if (typeof id === 'number' && id > 0) {
        out.push({ propKey: key, mutableId: id });
      }
    }
  }
}

/** Shared values used inline anywhere in `style`/`animatedProps`. */
function collectInlineSharedValues(props: AnyProps): unknown[] {
  const shared: unknown[] = [];
  for (const style of flattenStyles(props.style)) {
    resolveInlineSharedValues(style, shared);
  }
  if (props.animatedProps !== undefined) {
    for (const entry of flattenStyles(props.animatedProps)) {
      resolveInlineSharedValues(entry, shared);
    }
  }
  return shared;
}

let nextInlineListenerId = 1;

function resolveJestInlineEntry(value: unknown): unknown {
  if (isSharedValue(value)) {
    return String(value.value);
  }
  if (Array.isArray(value)) {
    return value.map((entry) => resolveJestInlineEntry(entry));
  }
  if (value !== null && typeof value === 'object' && !isAnimatedStyleHandle(value)) {
    const out: Record<string, unknown> = {};
    for (const [k, v] of Object.entries(value as Record<string, unknown>)) {
      out[k] = resolveJestInlineEntry(v);
    }
    return out;
  }
  return value;
}

const jestLiveInlineMap = new WeakMap<object, () => StyleProps>();

function readLiveInlineStyle(props: AnyProps): StyleProps {
  const out: StyleProps = {};
  for (const entry of flattenStyles(props.style)) {
    if (!isAnimatedStyleHandle(entry) && entry !== null && typeof entry === 'object' && !Array.isArray(entry)) {
      const resolved = resolveInlineSharedValues(entry);
      if (resolved !== null && typeof resolved === 'object' && !Array.isArray(resolved)) {
        Object.assign(out, resolved as StyleProps);
      }
    }
  }
  return out;
}

/** Resolved style object of a rendered animated component (`getAnimatedStyle`). */
export function resolvedStyleOf(component: unknown): StyleProps {
  const props = (component as { props?: AnyProps })?.props;
  if (props === undefined) {
    return {};
  }
  const flattened: StyleProps = {};
  for (const entry of flattenStyles(props.style)) {
    const resolved = resolveStyleEntry(entry);
    if (resolved !== null && typeof resolved === 'object' && !Array.isArray(resolved)) {
      Object.assign(flattened, resolved as StyleProps);
    }
  }
  const jestInline = props.jestInlineStyle as unknown;
  if (jestInline !== null && typeof jestInline === 'object') {
    const liveReader = jestLiveInlineMap.get(jestInline as object);
    if (liveReader !== undefined) {
      Object.assign(flattened, liveReader());
    } else {
      for (const entry of flattenStyles(jestInline)) {
        if (entry !== null && typeof entry === 'object' && !Array.isArray(entry)) {
          for (const [k, v] of Object.entries(entry as Record<string, unknown>)) {
            flattened[k] = isSharedValue(v) ? v.value : v;
          }
        }
      }
    }
  }
  const jestAnim = props.jestAnimatedStyle as { value?: StyleProps } | undefined;
  if (jestAnim?.value !== null && typeof jestAnim?.value === 'object') {
    Object.assign(flattened, jestAnim.value);
  }
  return flattened;
}

function configureLayoutAnimations(tag: number, props: AnyProps): void {
  if (tag < 0) {
    return;
  }
  const entries: Array<[LayoutAnimationType, unknown]> = [
    [LayoutAnimationType.ENTERING, props.entering],
    [LayoutAnimationType.EXITING, props.exiting],
    [LayoutAnimationType.LAYOUT, props.layout],
  ];
  const batch = [];
  for (const [type, config] of entries) {
    if (config === undefined || config === null) {
      continue;
    }
    batch.push({ viewTag: tag, type, config: maybeBuild(config) });
  }
  if (batch.length > 0) {
    configureLayoutAnimationBatch(batch);
  }
}

interface EventHandlerLike {
  registerForEvents(viewTag: number, fallbackEventName?: string): void;
  unregisterFromEvents(viewTag: number): void;
}

function extractEventHandler(value: unknown): EventHandlerLike | null {
  if (
    value === null ||
    value === undefined ||
    (typeof value !== 'object' && typeof value !== 'function')
  ) {
    return null;
  }
  const obj = value as {
    workletEventHandler?: EventHandlerLike;
    registerForEvents?: unknown;
    unregisterFromEvents?: unknown;
  };
  if (
    obj.workletEventHandler !== undefined &&
    typeof obj.workletEventHandler.registerForEvents === 'function' &&
    typeof obj.workletEventHandler.unregisterFromEvents === 'function'
  ) {
    return obj.workletEventHandler;
  }
  if (
    typeof obj.registerForEvents === 'function' &&
    typeof obj.unregisterFromEvents === 'function'
  ) {
    return obj as unknown as EventHandlerLike;
  }
  return null;
}

interface ManagedComponentLike {
  props?: AnyProps;
  _componentViewTag?: number;
  getComponentViewTag?: () => number;
}

/**
 * Native events manager: tracks the host view a set of WorkletEventHandlers is
 * registered for and diffs props across updates.
 */
export class NativeEventsManager {
  #component: ManagedComponentLike | null;

  #getTag: () => number;

  #setNativeProps?: (ref: unknown, props: AnyProps) => void;

  #attached = false;

  #attachedTag = -1;

  #registered = new Map<string, EventHandlerLike>();

  constructor(
    component: ManagedComponentLike | (() => number),
    options?: { setNativeProps?: (ref: unknown, props: AnyProps) => void }
  ) {
    if (typeof component === 'function') {
      this.#component = null;
      this.#getTag = component;
    } else {
      this.#component = component;
      this.#getTag = () => {
        if (typeof component.getComponentViewTag === 'function') {
          return component.getComponentViewTag();
        }
        return typeof component._componentViewTag === 'number' ? component._componentViewTag : -1;
      };
    }
    this.#setNativeProps = options?.setNativeProps;
  }

  #collectHandlers(props: Readonly<AnyProps> | undefined): Map<string, EventHandlerLike> {
    const out = new Map<string, EventHandlerLike>();
    if (props === undefined || props === null) {
      return out;
    }
    for (const [key, value] of Object.entries(props)) {
      const handler = extractEventHandler(value);
      if (handler !== null) {
        out.set(key, handler);
      }
    }
    return out;
  }

  attachEvents(): void {
    const tag = this.#getTag();
    if (tag < 0) {
      return;
    }
    this.#attached = true;
    this.#attachedTag = tag;
    const handlers = this.#collectHandlers(this.#component?.props);
    for (const [key, handler] of handlers.entries()) {
      const existing = this.#registered.get(key);
      if (existing === handler) {
        continue;
      }
      if (existing !== undefined) {
        existing.unregisterFromEvents(tag);
      }
      handler.registerForEvents(tag, key);
      this.#registered.set(key, handler);
    }
  }

  detachEvents(): void {
    const tag = this.#attachedTag >= 0 ? this.#attachedTag : this.#getTag();
    for (const handler of this.#registered.values()) {
      if (tag >= 0) {
        handler.unregisterFromEvents(tag);
      }
    }
    this.#registered.clear();
    this.#attached = false;
    this.#attachedTag = -1;
  }

  updateEvents(prevProps?: Readonly<AnyProps>): void {
    const tag = this.#getTag();
    if (tag < 0) {
      return;
    }
    if (!this.#attached) {
      this.attachEvents();
      return;
    }
    const nextHandlers = this.#collectHandlers(this.#component?.props);
    const prevHandlers =
      prevProps !== undefined ? this.#collectHandlers(prevProps) : new Map(this.#registered);

    for (const [key, prevHandler] of prevHandlers.entries()) {
      const nextHandler = nextHandlers.get(key);
      if (nextHandler !== prevHandler) {
        prevHandler.unregisterFromEvents(tag);
        this.#registered.delete(key);
      }
    }
    for (const [key, nextHandler] of nextHandlers.entries()) {
      if (this.#registered.get(key) !== nextHandler) {
        nextHandler.registerForEvents(tag, key);
        this.#registered.set(key, nextHandler);
      }
    }
    this.#attachedTag = tag;
  }

  /** Kept for parity with the native implementation. */
  get isAttached(): boolean {
    return this.#attached;
  }

  get setNativeProps(): ((ref: unknown, props: AnyProps) => void) | undefined {
    return this.#setNativeProps;
  }
}

const componentName = (Component: unknown): string =>
  (Component as { displayName?: string })?.displayName ??
  (Component as { name?: string })?.name ??
  'Component';

let nextWebExitingId = 1;

interface DomElementLike {
  style: Record<string, string>;
  parentNode: { insertBefore(n: unknown, ref: unknown): void; appendChild(n: unknown): void } | null;
  firstChild: unknown;
  cloneNode(deep: boolean): DomElementLike;
  appendChild(child: unknown): void;
  remove(): void;
  getAnimations?: () => Array<{
    playState?: string;
    animationName?: string;
    effect?: { getKeyframes?: () => Array<Record<string, unknown>> };
  }>;
}

function resolveDomElement(instance: unknown): DomElementLike | null {
  if (instance === null || typeof instance !== 'object') {
    return null;
  }
  const candidate = instance as { getAnimatableRef?: () => unknown; style?: unknown };
  const target =
    typeof candidate.getAnimatableRef === 'function' ? candidate.getAnimatableRef() : instance;
  if (
    target !== null &&
    typeof target === 'object' &&
    typeof (target as { style?: unknown }).style === 'object' &&
    (target as { style?: unknown }).style !== null
  ) {
    return target as DomElementLike;
  }
  return null;
}

function layoutPresetName(config: unknown, fallback: string): string {
  if (config === null || config === undefined) {
    return fallback;
  }
  const obj = config as {
    presetName?: string;
    name?: string;
    constructor?: { presetName?: string; name?: string };
  };
  return obj.presetName ?? obj.constructor?.presetName ?? obj.name ?? fallback;
}

function layoutDurationMs(config: unknown, presetName: string): number {
  const obj = config as { durationV?: number; getDuration?: () => number } | null | undefined;
  if (typeof obj?.durationV === 'number' && obj.durationV > 0) {
    return obj.durationV;
  }
  if (presetName.startsWith('Bounce')) {
    return 600;
  }
  return 300;
}

function layoutDelayMs(config: unknown): number {
  const obj = config as { delayV?: number } | null | undefined;
  return typeof obj?.delayV === 'number' && obj.delayV > 0 ? obj.delayV : 0;
}

function ensureWebKeyframesStyleTag(): { sheet?: { insertRule(rule: string, index?: number): number; cssRules: { length: number } } } | null {
  const doc = (globalThis as unknown as {
    document?: {
      getElementById(id: string): unknown;
      createElement(tag: string): { id: string; sheet?: { insertRule(rule: string, index?: number): number; cssRules: { length: number } } };
      head?: { appendChild(el: unknown): void };
    };
  }).document;
  if (doc === undefined) {
    return null;
  }
  let tag = doc.getElementById('ReanimatedCustomWebAnimationsStyle') as
    | { sheet?: { insertRule(rule: string, index?: number): number; cssRules: { length: number } } }
    | null;
  if (tag === null) {
    const created = doc.createElement('style');
    created.id = 'ReanimatedCustomWebAnimationsStyle';
    doc.head?.appendChild(created);
    tag = created;
  }
  return tag;
}

function runWebExitingAnimation(
  el: DomElementLike,
  exiting: unknown
): { copy: DomElementLike; timer: ReturnType<typeof setTimeout> } | null {
  const parent = el.parentNode;
  if (parent === null) {
    return null;
  }
  const presetName = layoutPresetName(exiting, 'FadeOut');
  const durationMs = layoutDurationMs(exiting, presetName);
  const delayMs = layoutDelayMs(exiting);
  const runningAnims =
    typeof el.getAnimations === 'function'
      ? el.getAnimations().filter((a) => a.playState === 'running')
      : [];

  const copy = el.cloneNode(false);
  while (el.firstChild !== null && el.firstChild !== undefined) {
    copy.appendChild(el.firstChild);
  }
  parent.insertBefore(copy, el);

  if (runningAnims.length > 0) {
    const animatesOpacity = runningAnims.some((anim) => {
      const kfs = anim.effect?.getKeyframes?.() ?? [];
      return kfs.some((kf) => 'opacity' in kf);
    });
    const exitingObj = exiting as {
      initialValues?: { opacity?: number | string };
      initialValuesV?: { opacity?: number | string };
    };
    const configuredInitial =
      exitingObj?.initialValues?.opacity ?? exitingObj?.initialValuesV?.opacity;
    const startOpacity = animatesOpacity
      ? el.style.opacity || '1'
      : configuredInitial !== undefined
        ? String(configuredInitial)
        : '1';
    const customName = `REA-EXITING-${nextWebExitingId++}`;
    const styleTag = ensureWebKeyframesStyleTag();
    const rule = `@keyframes ${customName} { 0% { opacity: ${startOpacity}; } 100% { opacity: 0; } }`;
    try {
      styleTag?.sheet?.insertRule(rule, styleTag.sheet.cssRules.length);
    } catch {
      // Ignore CSSOM insert failures in constrained DOMs.
    }
    copy.style.animationName = customName;
  } else {
    copy.style.animationName = presetName;
  }
  copy.style.animationDuration = `${durationMs / 1000}s`;
  copy.style.animationFillMode = 'backwards';

  const timer = setTimeout(() => {
    copy.remove();
  }, durationMs + delayMs);
  return { copy, timer };
}

/**
 * Wraps a host component so that `style` and `animatedProps` may be animated.
 */
export function createAnimatedComponent(Component: unknown, options?: Options<AnyProps>): unknown {
  const React = getReact();

  const AnimatedComponent = (props: AnyProps, forwardedRef: unknown): unknown => {
    const [, setVersion] = React.useState(0);
    const hostRef = React.useRef<HostInstanceLike | null>(null);
    const jestAnimatedStyleRef = React.useRef<{ value: StyleProps }>({ value: {} });
    const jestAnimatedPropsRef = React.useRef<{ value: AnyProps }>({ value: {} });
    const jestInlineStyleRef = React.useRef<StyleProps>({});

    const syncJestSnapshot = (currentProps: AnyProps): void => {
      const animStyle: StyleProps = {};
      const inlineList: unknown[] = [];
      for (const entry of flattenStyles(currentProps.style)) {
        if (isAnimatedStyleHandle(entry)) {
          Object.assign(animStyle, entry.getCurrentStyle());
        } else {
          const resolvedEntry = resolveJestInlineEntry(entry);
          if (resolvedEntry !== null && typeof resolvedEntry === 'object' && !Array.isArray(resolvedEntry)) {
            inlineList.push(resolvedEntry);
          }
        }
      }
      jestAnimatedStyleRef.current.value = animStyle;
      if (Array.isArray(currentProps.style)) {
        if (!Array.isArray(jestInlineStyleRef.current)) {
          jestInlineStyleRef.current = [] as unknown as StyleProps;
        }
        const arr = jestInlineStyleRef.current as unknown as unknown[];
        arr.length = 0;
        for (const item of inlineList) {
          arr.push(item);
        }
      } else {
        if (Array.isArray(jestInlineStyleRef.current) || jestInlineStyleRef.current === null) {
          jestInlineStyleRef.current = {};
        }
        const target = jestInlineStyleRef.current as Record<string, unknown>;
        for (const key of Object.keys(target)) {
          delete target[key];
        }
        if (inlineList[0] !== undefined) {
          Object.assign(target, inlineList[0]);
        }
      }
      jestLiveInlineMap.set(jestInlineStyleRef.current as object, () =>
        readLiveInlineStyle(latestPropsRef.current)
      );

      const animProps: AnyProps = {};
      if (currentProps.animatedProps !== undefined) {
        for (const entry of flattenStyles(currentProps.animatedProps)) {
          if (isAnimatedStyleHandle(entry)) {
            Object.assign(animProps, entry.getCurrentStyle());
          } else if (entry !== null && typeof entry === 'object' && !Array.isArray(entry)) {
            const resolvedEntry = resolveInlineSharedValues(entry);
            if (resolvedEntry !== null && typeof resolvedEntry === 'object') {
              Object.assign(animProps, resolvedEntry as AnyProps);
            }
          }
        }
      }
      jestAnimatedPropsRef.current.value = animProps;
    };

    const latestPropsRef = React.useRef<AnyProps>(props);
    latestPropsRef.current = props;
    syncJestSnapshot(props);

    const subscriptionKey = collectAnimatedValues(props)
      .map((value) => (value !== null && typeof value === 'object' ? value : undefined))
      .map((value) => (value === undefined ? '' : String((value as object) as never)))
      .join('|');

    const setRef = React.useCallback(
      (instance: unknown): void => {
        hostRef.current = (instance ?? null) as HostInstanceLike | null;
        if (typeof forwardedRef === 'function') {
          forwardedRef(instance);
        } else if (forwardedRef !== null && typeof forwardedRef === 'object') {
          (forwardedRef as { current: unknown }).current = instance;
        }
      },
      [forwardedRef]
    );

    React.useEffect(() => {
      const isJest =
        typeof (globalThis as { jest?: unknown }).jest !== 'undefined' ||
        (typeof process !== 'undefined' && process.env?.JEST_WORKER_ID !== undefined);
      const resubscribe = (): void => {
        syncJestSnapshot(latestPropsRef.current);
        if (!isJest) {
          setVersion((version: number) => version + 1);
        }
      };
      const rawTag = viewTagOf(hostRef.current) ?? findNodeHandle(hostRef.current as never);
      const mountedTag = typeof rawTag === 'number' && Number.isFinite(rawTag) ? rawTag : null;
      const unsubscribes: (() => void)[] = [];
      const eventTag = mountedTag !== null && mountedTag >= 0 ? mountedTag : 0;
      for (const [propKey, propVal] of Object.entries(props)) {
        const eventHandler = extractEventHandler(propVal);
        if (eventHandler !== null) {
          eventHandler.registerForEvents(eventTag, propKey);
          unsubscribes.push(() => eventHandler.unregisterFromEvents(eventTag));
        }
      }
      for (const value of collectAnimatedValues(props)) {
        if (mountedTag !== null && isAnimatedStyleHandle(value)) {
          const descriptor = { tag: mountedTag, shadowNodeWrapper: { tag: mountedTag } as never };
          value.viewDescriptors.add(descriptor);
          unsubscribes.push(() => value.viewDescriptors.remove(descriptor));
        }
        const unsubscribe = subscribeToAnimatedValue(value, resubscribe);
        if (unsubscribe !== null) {
          unsubscribes.push(unsubscribe);
        }
      }
      for (const shared of collectInlineSharedValues(props)) {
        const listenerId = nextInlineListenerId;
        nextInlineListenerId += 1;
        const mutable = shared as { addListener(id: number, fn: () => void): void; removeListener(id: number): void };
        const listener = (): void => resubscribe();
        mutable.addListener(listenerId, listener);
        unsubscribes.push(() => mutable.removeListener(listenerId));
      }
      if (!IS_JEST && mountedTag !== null && mountedTag >= 0 && ensureUiReanimatedEngine()) {
        const inlineBindings: Array<{ propKey: string; mutableId: number }> = [];
        collectInlineStyleSharedValueBindings(props.style, inlineBindings);
        if (inlineBindings.length > 0) {
          const worklets = tryRequire<{
            runOnUISync?: <A extends unknown[], R>(fn: (...a: A) => R, ...a: A) => R;
            scheduleOnUI?: <A extends unknown[]>(fn: (...a: A) => void, ...a: A) => void;
          }>('react-native-worklets');
          if (worklets !== null && typeof worklets.runOnUISync === 'function') {
            for (let i = 0; i < inlineBindings.length; i += 1) {
              const entry = inlineBindings[i]!;
              const bid = worklets.runOnUISync(
                uiBindInlineMutable,
                entry.mutableId,
                mountedTag,
                entry.propKey
              );
              if (bid > 0) {
                unsubscribes.push(() => {
                  worklets.scheduleOnUI?.(uiUnbindInlineMutable, bid);
                });
              }
            }
          }
        }
      }
      configureLayoutAnimations(viewTagOf(hostRef.current) ?? -1, props);
      if (typeof props.onScroll === 'function') {
        const scrollHost =
          (hostRef.current as { getScrollableNode?: () => unknown } | null)?.getScrollableNode?.() ??
          hostRef.current;
        const scrollTag = viewTagOf(scrollHost) ?? findNodeHandle(scrollHost as never) ?? mountedTag;
        const proxy = (
          globalThis as unknown as {
            __reanimatedModuleProxy?: {
              dispatchCommand?: (tag: number, name: string, args: unknown[]) => void;
            };
          }
        ).__reanimatedModuleProxy;
        if (typeof scrollTag === 'number' && Number.isFinite(scrollTag) && scrollTag >= 0) {
          if (proxy !== undefined && typeof proxy.dispatchCommand === 'function') {
            proxy.dispatchCommand(scrollTag, '__reanimatedAttachScroll', []);
          } else {
            dispatchCommand(scrollTag as never, '__reanimatedAttachScroll', []);
          }
        }
      }
      return () => {
        for (const unsubscribe of unsubscribes) {
          unsubscribe();
        }
      };
      // eslint-disable-next-line react-hooks/exhaustive-deps
    }, [subscriptionKey]);

    React.useEffect(() => {
      if (
        IS_JEST ||
        props.entering === undefined ||
        props.entering === null ||
        props.nativeID !== undefined
      ) {
        return;
      }
      const rawTag = viewTagOf(hostRef.current) ?? findNodeHandle(hostRef.current as never);
      const mountedTag = typeof rawTag === 'number' && Number.isFinite(rawTag) && rawTag >= 0 ? rawTag : -1;
      if (mountedTag < 0) {
        return;
      }
      const worklets = tryRequire<{
        WorkletsModule?: unknown;
        scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
      }>('react-native-worklets');
      const scheduleOnUI = worklets?.scheduleOnUI;
      if (worklets === null || typeof scheduleOnUI !== 'function') {
        return;
      }
      void worklets.WorkletsModule;
      const enteringInput = props.entering as
        | ((values: Record<string, unknown>) => {
            initialValues?: Record<string, unknown>;
            animations?: StyleProps;
            callback?: (finished: boolean) => void;
          })
        | {
            build?: () => (values: Record<string, unknown>) => {
              initialValues?: Record<string, unknown>;
              animations?: StyleProps;
              callback?: (finished: boolean) => void;
            };
          };
      const buildFn =
        typeof enteringInput === 'function'
          ? enteringInput
          : typeof enteringInput.build === 'function'
            ? enteringInput.build()
            : null;
      if (buildFn === null) {
        return;
      }
      const spec = buildFn({
        targetOriginX: 0,
        targetOriginY: 0,
        targetWidth: 100,
        targetHeight: 100,
        targetGlobalOriginX: 0,
        targetGlobalOriginY: 0,
        windowWidth: 400,
        windowHeight: 800,
      });
      if (spec === undefined || spec === null) {
        return;
      }
      const initialValues = spec.initialValues ?? {};
      if (Object.keys(initialValues).length > 0) {
        scheduleOnUI(uiUpdateEnteringProps, mountedTag, initialValues);
      }
      let taskId: number | null = null;
      if (spec.animations !== undefined && hasStyleAnimations(spec.animations)) {
        const styleAnim = withStyleAnimation(spec.animations);
        let started = false;
        taskId = addFrameTask((ts: number) => {
          if (!started) {
            started = true;
            styleAnim.onStart(styleAnim, initialValues, ts, null as never);
          }
          const done = styleAnim.onFrame(styleAnim, ts);
          scheduleOnUI(
            uiUpdateEnteringProps,
            mountedTag,
            styleAnim.current as Record<string, unknown>
          );
          if (done) {
            taskId = null;
            if (typeof spec.callback === 'function') {
              scheduleOnUI(spec.callback, true);
            }
            return false;
          }
          return true;
        });
      } else if (typeof spec.callback === 'function') {
        scheduleOnUI(spec.callback, true);
      }
      return () => {
        if (taskId !== null) {
          removeFrameTask(taskId);
          taskId = null;
        }
      };
      // eslint-disable-next-line react-hooks/exhaustive-deps
    }, []);

    const prevLayoutBoxRef = React.useRef<{
      width: number;
      height: number;
      left: number;
      top: number;
    } | null>(null);
    const layoutTaskRef = React.useRef<number | null>(null);

    const flatLayoutStyle: Record<string, unknown> = {};
    const rnMod = tryRequire<{
      StyleSheet?: { flatten?: (s: unknown) => Record<string, unknown> | undefined };
    }>('react-native');
    const rnFlattened =
      rnMod?.StyleSheet !== undefined && typeof rnMod.StyleSheet.flatten === 'function'
        ? rnMod.StyleSheet.flatten(props.style)
        : undefined;
    if (rnFlattened !== undefined && rnFlattened !== null && typeof rnFlattened === 'object') {
      Object.assign(flatLayoutStyle, rnFlattened);
    } else {
      for (const item of flattenStyles(props.style)) {
        if (item !== null && typeof item === 'object') {
          Object.assign(flatLayoutStyle, item);
        }
      }
    }
    const layoutW = typeof flatLayoutStyle.width === 'number' ? flatLayoutStyle.width : undefined;
    const layoutH = typeof flatLayoutStyle.height === 'number' ? flatLayoutStyle.height : undefined;
    const layoutL = typeof flatLayoutStyle.left === 'number' ? flatLayoutStyle.left : undefined;
    const layoutT = typeof flatLayoutStyle.top === 'number' ? flatLayoutStyle.top : undefined;

    React.useEffect(() => {
      if (IS_JEST || props.layout === undefined || props.layout === null) {
        return;
      }
      const nextBox = {
        width: layoutW ?? 0,
        height: layoutH ?? 0,
        left: layoutL ?? 0,
        top: layoutT ?? 0,
      };
      const prevBox = prevLayoutBoxRef.current;
      prevLayoutBoxRef.current = nextBox;
      if (
        prevBox === null ||
        (prevBox.width === nextBox.width &&
          prevBox.height === nextBox.height &&
          prevBox.left === nextBox.left &&
          prevBox.top === nextBox.top)
      ) {
        return;
      }
      const rawTag = viewTagOf(hostRef.current) ?? findNodeHandle(hostRef.current as never);
      const mountedTag =
        typeof rawTag === 'number' && Number.isFinite(rawTag) && rawTag >= 0 ? rawTag : -1;
      if (mountedTag < 0) {
        return;
      }
      const worklets = tryRequire<{
        WorkletsModule?: unknown;
        scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
      }>('react-native-worklets');
      const scheduleOnUI = worklets?.scheduleOnUI;
      if (worklets === null || typeof scheduleOnUI !== 'function') {
        return;
      }
      void worklets.WorkletsModule;
      const layoutInput = props.layout as
        | ((values: Record<string, unknown>) => {
            initialValues?: Record<string, unknown>;
            animations?: StyleProps;
            callback?: (finished: boolean) => void;
          })
        | {
            build?: () => (values: Record<string, unknown>) => {
              initialValues?: Record<string, unknown>;
              animations?: StyleProps;
              callback?: (finished: boolean) => void;
            };
          };
      const buildFn =
        typeof layoutInput === 'function'
          ? layoutInput
          : typeof layoutInput.build === 'function'
            ? layoutInput.build()
            : null;
      if (buildFn === null) {
        return;
      }
      const spec = buildFn({
        currentOriginX: prevBox.left,
        currentOriginY: prevBox.top,
        currentWidth: prevBox.width,
        currentHeight: prevBox.height,
        currentGlobalOriginX: prevBox.left,
        currentGlobalOriginY: prevBox.top,
        targetOriginX: nextBox.left,
        targetOriginY: nextBox.top,
        targetWidth: nextBox.width,
        targetHeight: nextBox.height,
        targetGlobalOriginX: nextBox.left,
        targetGlobalOriginY: nextBox.top,
        windowWidth: 400,
        windowHeight: 800,
      });
      if (spec === undefined || spec === null) {
        return;
      }
      if (layoutTaskRef.current !== null) {
        removeFrameTask(layoutTaskRef.current);
        layoutTaskRef.current = null;
      }
      const mapLayoutProps = (raw: Record<string, unknown>): Record<string, unknown> => {
        const out: Record<string, unknown> = {};
        for (const k of Object.keys(raw)) {
          if (k === 'originX') {
            out.left = raw[k];
          } else if (k === 'originY') {
            out.top = raw[k];
          } else {
            out[k] = raw[k];
          }
        }
        return out;
      };
      const initialValues = mapLayoutProps(spec.initialValues ?? {});
      if (Object.keys(initialValues).length > 0) {
        scheduleOnUI(uiUpdateEnteringProps, mountedTag, initialValues);
      }
      if (spec.animations !== undefined && hasStyleAnimations(spec.animations)) {
        const styleAnim = withStyleAnimation(spec.animations);
        let started = false;
        layoutTaskRef.current = addFrameTask((ts: number) => {
          if (!started) {
            started = true;
            styleAnim.onStart(styleAnim, spec.initialValues ?? {}, ts, null as never);
          }
          const done = styleAnim.onFrame(styleAnim, ts);
          scheduleOnUI(
            uiUpdateEnteringProps,
            mountedTag,
            mapLayoutProps(styleAnim.current as Record<string, unknown>)
          );
          if (done) {
            layoutTaskRef.current = null;
            if (typeof spec.callback === 'function') {
              scheduleOnUI(spec.callback, true);
            }
            return false;
          }
          return true;
        });
      } else if (typeof spec.callback === 'function') {
        scheduleOnUI(spec.callback, true);
      }
      return () => {
        if (layoutTaskRef.current !== null) {
          removeFrameTask(layoutTaskRef.current);
          layoutTaskRef.current = null;
        }
      };
      // eslint-disable-next-line react-hooks/exhaustive-deps
    }, [layoutW, layoutH, layoutL, layoutT]);

    const exitingPropRef = React.useRef<unknown>(props.exiting);
    exitingPropRef.current = props.exiting;
    const mountedTagRef = React.useRef<number>(-1);
    const liveTagNow = viewTagOf(hostRef.current) ?? findNodeHandle(hostRef.current as never);
    if (typeof liveTagNow === 'number' && Number.isFinite(liveTagNow) && liveTagNow >= 0) {
      mountedTagRef.current = liveTagNow;
    }

    React.useEffect(() => {
      if (IS_JEST) {
        return;
      }
      const rawTag = viewTagOf(hostRef.current) ?? findNodeHandle(hostRef.current as never);
      if (typeof rawTag === 'number' && Number.isFinite(rawTag) && rawTag >= 0) {
        mountedTagRef.current = rawTag;
      }
      return () => {
        const exitingInput = exitingPropRef.current as
          | ((values: Record<string, unknown>) => {
              initialValues?: Record<string, unknown>;
              animations?: StyleProps;
              callback?: (finished: boolean) => void;
            })
          | {
              build?: () => (values: Record<string, unknown>) => {
                initialValues?: Record<string, unknown>;
                animations?: StyleProps;
                callback?: (finished: boolean) => void;
              };
            }
          | null
          | undefined;
        const exitTag = mountedTagRef.current;
        if (exitingInput === undefined || exitingInput === null || exitTag < 0) {
          return;
        }
        const worklets = tryRequire<{
          WorkletsModule?: unknown;
          scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
        }>('react-native-worklets');
        const scheduleOnUI = worklets?.scheduleOnUI;
        if (worklets === null || typeof scheduleOnUI !== 'function') {
          return;
        }
        void worklets.WorkletsModule;
        const buildFn =
          typeof exitingInput === 'function'
            ? exitingInput
            : typeof exitingInput.build === 'function'
              ? exitingInput.build()
              : null;
        if (buildFn === null) {
          return;
        }
        const spec = buildFn({
          currentOriginX: 0,
          currentOriginY: 0,
          currentWidth: 100,
          currentHeight: 100,
          currentGlobalOriginX: 0,
          currentGlobalOriginY: 0,
          windowWidth: 400,
          windowHeight: 800,
        });
        if (spec === undefined || spec === null) {
          return;
        }
        const initialValues = spec.initialValues ?? { opacity: 1 };
        scheduleOnUI(uiUpdateEnteringProps, exitTag, initialValues);
        if (spec.animations !== undefined && hasStyleAnimations(spec.animations)) {
          const styleAnim = withStyleAnimation(spec.animations);
          let started = false;
          addFrameTask((ts: number) => {
            if (!started) {
              started = true;
              styleAnim.onStart(styleAnim, initialValues, ts, null as never);
            }
            const done = styleAnim.onFrame(styleAnim, ts);
            scheduleOnUI(
              uiUpdateEnteringProps,
              exitTag,
              styleAnim.current as Record<string, unknown>
            );
            if (done) {
              scheduleOnUI(uiClearExitingSnapshot, exitTag);
              if (typeof spec.callback === 'function') {
                scheduleOnUI(spec.callback, true);
              }
              return false;
            }
            return true;
          });
        } else {
          scheduleOnUI(uiClearExitingSnapshot, exitTag);
          if (typeof spec.callback === 'function') {
            scheduleOnUI(spec.callback, true);
          }
        }
      };
      // eslint-disable-next-line react-hooks/exhaustive-deps
    }, []);

    const exitingCopyRef = React.useRef<{
      copy: DomElementLike;
      timer: ReturnType<typeof setTimeout>;
    } | null>(null);
    const useLayoutOrEffect =
      typeof (globalThis as unknown as { document?: unknown }).document !== 'undefined' &&
      typeof (React as unknown as { useLayoutEffect?: unknown }).useLayoutEffect === 'function'
        ? (React as unknown as { useLayoutEffect: typeof React.useEffect }).useLayoutEffect
        : React.useEffect;

    useLayoutOrEffect(() => {
      if (typeof (globalThis as unknown as { document?: unknown }).document === 'undefined') {
        return;
      }
      const el = resolveDomElement(hostRef.current);
      // If React StrictMode simulated an unmount/remount on the same element,
      // cancel the exiting clone and restore children back into `el`.
      if (exitingCopyRef.current !== null && el !== null) {
        clearTimeout(exitingCopyRef.current.timer);
        const prevCopy = exitingCopyRef.current.copy;
        while (prevCopy.firstChild !== null && prevCopy.firstChild !== undefined) {
          el.appendChild(prevCopy.firstChild);
        }
        prevCopy.remove();
        exitingCopyRef.current = null;
      }
      let enteringTimer: ReturnType<typeof setTimeout> | null = null;
      if (el !== null && latestPropsRef.current.entering !== undefined) {
        const entering = latestPropsRef.current.entering;
        const presetName = layoutPresetName(entering, 'FadeIn');
        const durationMs = layoutDurationMs(entering, presetName);
        enteringTimer = setTimeout(() => {
          el.style.animationName = presetName;
          el.style.animationDuration = `${durationMs / 1000}s`;
          el.style.animationFillMode = 'backwards';
        }, 16);
      }
      return () => {
        if (enteringTimer !== null) {
          clearTimeout(enteringTimer);
        }
        if (el !== null && latestPropsRef.current.exiting !== undefined) {
          exitingCopyRef.current = runWebExitingAnimation(el, latestPropsRef.current.exiting);
        }
      };
    }, []);

    React.useEffect(() => {
      if (options?.setNativeProps === undefined) {
        return;
      }
      const instance = hostRef.current;
      if (instance !== null) {
        options.setNativeProps(instance, props as AnyProps);
      }
    }, [props]);

    const elementProps: AnyProps = { ...resolveAnimatedProps(props), ref: setRef };
    if (typeof (globalThis as unknown as { document?: unknown }).document === 'undefined') {
      elementProps.collapsable = elementProps.collapsable ?? false;
    }
    const isJestEnv =
      typeof (globalThis as { jest?: unknown }).jest !== 'undefined' ||
      (typeof process !== 'undefined' && process.env?.JEST_WORKER_ID !== undefined);
    if (isJestEnv) {
      elementProps.collapsable = elementProps.collapsable ?? false;
      elementProps.jestAnimatedProps = jestAnimatedPropsRef.current;
      elementProps.jestAnimatedStyle = jestAnimatedStyleRef.current;
      elementProps.jestInlineStyle = jestInlineStyleRef.current;
    }
    return React.createElement(Component, elementProps);
  };

  const Forwarded = React.forwardRef(
    AnimatedComponent as unknown as (props: unknown, ref: unknown) => unknown
  );
  Object.defineProperty(Forwarded as object, 'displayName', {
    value: `AnimatedComponent(${componentName(Component)})`,
    configurable: true,
    writable: true,
  });
  return Forwarded;
}

/** Creates an animated component that also understands CSS animation props. */
export function createCSSAnimatedComponent(
  Component: unknown,
  options?: Options<AnyProps>
): unknown {
  return createAnimatedComponent(Component, options);
}

