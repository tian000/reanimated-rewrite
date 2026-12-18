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
import { isAnimatedProps, isAnimatedStyleHandle, subscribeToAnimatedValue } from './hooks';
import { isSharedValue } from './isSharedValue';
import {
  configureLayoutAnimationBatch,
  maybeBuild,
} from './layoutAnimations';
import { getReact, viewTagOf, type HostInstanceLike } from './internal/react';
import { logger } from './logger';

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
  const { style, animatedProps, entering, exiting, layout, ...rest } = props;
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
    for (const entry of flattenStyles(jestInline)) {
      if (entry !== null && typeof entry === 'object' && !Array.isArray(entry)) {
        Object.assign(flattened, entry as StyleProps);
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

/**
 * Native events manager: tracks the host view a set of handlers is registered
 * for. Handlers themselves are plain functions in the JS runtime.
 */
export class NativeEventsManager {
  #getTag: () => number;

  #setNativeProps?: (ref: unknown, props: AnyProps) => void;

  #attached = false;

  constructor(
    component: { getComponentViewTag(): number } | (() => number),
    options?: { setNativeProps?: (ref: unknown, props: AnyProps) => void }
  ) {
    this.#getTag =
      typeof component === 'function' ? component : () => component.getComponentViewTag();
    this.#setNativeProps = options?.setNativeProps;
  }

  attachEvents(): void {
    if (this.#getTag() < 0) {
      return;
    }
    this.#attached = true;
  }

  detachEvents(): void {
    this.#attached = false;
  }

  updateEvents(_prevProps?: Readonly<AnyProps>): void {
    if (!this.#attached) {
      this.attachEvents();
    }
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
          const resolvedEntry = resolveStyleEntry(entry);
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

    const latestPropsRef = React.useRef<AnyProps>(props);
    latestPropsRef.current = props;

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
      const unsubscribes: (() => void)[] = [];
      for (const value of collectAnimatedValues(props)) {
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
      configureLayoutAnimations(viewTagOf(hostRef.current) ?? -1, props);
      return () => {
        for (const unsubscribe of unsubscribes) {
          unsubscribe();
        }
      };
      // eslint-disable-next-line react-hooks/exhaustive-deps
    }, [subscriptionKey]);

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

