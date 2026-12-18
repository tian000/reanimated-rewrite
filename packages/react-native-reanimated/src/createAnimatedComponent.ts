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

function resolveStyleEntry(entry: unknown, shared: unknown[] = []): unknown {
  if (isAnimatedStyleHandle(entry)) {
    return entry.getCurrentStyle();
  }
  if (entry !== null && typeof entry === 'object' && isAnimatedProps(entry)) {
    return { ...entry };
  }
  return resolveInlineSharedValues(entry, shared);
}

/** Resolves animated styles/props of `props` into plain values. */
export function resolveAnimatedProps(props: AnyProps): AnyProps {
  const { style, animatedProps, entering, exiting, layout, ...rest } = props;
  const resolved: AnyProps = { ...rest };
  if (style !== undefined) {
    // Animated components always hand the host an array: a single style object
    // and a style array behave identically, and the shape stays predictable.
    resolved.style = flattenStyles(style).map((entry) => resolveStyleEntry(entry));
  }
  if (animatedProps !== undefined) {
    const entries = flattenStyles(animatedProps);
    const merged: AnyProps = {};
    for (const entry of entries) {
      if (entry !== null && typeof entry === 'object' && !Array.isArray(entry)) {
        Object.assign(merged, entry);
      }
    }
    Object.assign(resolved, merged);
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
      const resubscribe = (): void => setVersion((version: number) => version + 1);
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

    return React.createElement(Component, { ...resolveAnimatedProps(props), ref: setRef });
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

