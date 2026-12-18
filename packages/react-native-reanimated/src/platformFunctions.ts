/**
 * Platform functions: imperative operations on host views.
 *
 * They accept an animated ref (or a host instance) and operate synchronously
 * where the host allows it. In the JS runtime `measure` can only report the
 * layout that React Native has already committed to the JS side; it returns
 * `null` when the host view cannot answer synchronously.
 */
import type { MeasuredDimensions, StyleProps } from './commonTypes';
import { getReactNative, viewTagOf, type HostInstanceLike } from './internal/react';
import { tryRequire } from './internal/runtime';
import { logger } from './logger';

interface RefLike {
  current?: HostInstanceLike | number | null;
  getTag?: () => number | null;
}

function instanceOf(target: unknown): HostInstanceLike | null {
  if (target === null || target === undefined) {
    return null;
  }
  if (typeof target === 'object' && 'current' in (target as RefLike)) {
    const current = (target as RefLike).current;
    return typeof current === 'object' && current !== null ? (current as HostInstanceLike) : null;
  }
  if (typeof target === 'object') {
    return target as HostInstanceLike;
  }
  return null;
}

function tagOf(target: unknown): number | null {
  const instance = instanceOf(target);
  if (instance !== null) {
    return viewTagOf(instance);
  }
  return typeof target === 'number' ? target : null;
}

/** Measures a view; returns `null` when the layout is not available synchronously. */
export function measure(animatedRef: unknown): MeasuredDimensions | null {
  const instance = instanceOf(animatedRef);
  if (instance === null) {
    return null;
  }
  const candidate = instance as unknown as Partial<MeasuredDimensions>;
  if (
    typeof candidate.x === 'number' &&
    typeof candidate.y === 'number' &&
    typeof candidate.width === 'number' &&
    typeof candidate.height === 'number'
  ) {
    return {
      x: candidate.x,
      y: candidate.y,
      width: candidate.width,
      height: candidate.height,
      pageX: candidate.pageX ?? candidate.x,
      pageY: candidate.pageY ?? candidate.y,
    };
  }
  return null;
}

/** Scrolls a scrollable view to `x`/`y`. */
export function scrollTo(
  animatedRef: unknown,
  x: number,
  y: number,
  animated: boolean
): void {
  'worklet';
  const proxy = (
    globalThis as unknown as {
      __reanimatedModuleProxy?: {
        scrollTo?: (tag: number, x: number, y: number, animated: boolean) => void;
      };
    }
  ).__reanimatedModuleProxy;
  if (proxy !== undefined && typeof proxy.scrollTo === 'function') {
    const tag =
      typeof animatedRef === 'function'
        ? (animatedRef as () => number | null)()
        : typeof animatedRef === 'number'
          ? animatedRef
          : null;
    if (typeof tag === 'number' && tag >= 0) {
      proxy.scrollTo(tag, x, y, animated);
      return;
    }
  }
  const instance = instanceOf(animatedRef);
  const scrollable = instance?.getScrollableNode?.() ?? instance;
  if (scrollable === null || scrollable === undefined) {
    return;
  }
  const target = scrollable as HostInstanceLike & {
    scrollTo?: (options: { x?: number; y?: number; animated?: boolean }) => void;
  };
  if (typeof target.scrollTo === 'function') {
    target.scrollTo({ x, y, animated });
    return;
  }
  const nativeTag = tagOf(animatedRef);
  const uiManager = getReactNative().UIManager as
    | { dispatchViewManagerCommand?: (tag: number, command: string, args: unknown[]) => void }
    | undefined;
  if (nativeTag !== null && typeof uiManager?.dispatchViewManagerCommand === 'function') {
    uiManager.dispatchViewManagerCommand(nativeTag, 'scrollTo', [x, y, animated]);
  }
}

export type DispatchCommand = (
  viewRef: unknown,
  commandName: string,
  args?: unknown[]
) => void;

/** Dispatches a native view command. */
export const dispatchCommand: DispatchCommand = (
  viewRef: unknown,
  commandName: string,
  args: unknown[] = []
): void => {
  const instance = instanceOf(viewRef);
  const target = instance as HostInstanceLike & {
    dispatchCommand?: (command: string, args: unknown[]) => void;
  };
  if (target !== null && typeof target?.dispatchCommand === 'function') {
    target.dispatchCommand(commandName, args);
    return;
  }
  const nativeTag = tagOf(viewRef);
  const uiManager = getReactNative().UIManager as
    | { dispatchViewManagerCommand?: (tag: number, command: string, args: unknown[]) => void }
    | undefined;
  if (nativeTag === null || typeof uiManager?.dispatchViewManagerCommand !== 'function') {
    logger.warn('dispatchCommand(): the view cannot accept commands in this environment.');
    return;
  }
  uiManager.dispatchViewManagerCommand(nativeTag, commandName, args);
};

/** Sets native props directly on a view, bypassing React. */
export function setNativeProps<TRef>(animatedRef: TRef, updates: StyleProps): void {
  const instance = instanceOf(animatedRef);
  if (instance !== null && typeof instance.setNativeProps === 'function') {
    instance.setNativeProps(updates);
    return;
  }
  logger.warn('setNativeProps(): the view does not support setting props directly.');
}

export interface ComponentCoords {
  x: number;
  y: number;
}

/** Converts absolute screen coordinates into coordinates relative to a view. */
export function getRelativeCoords(
  animatedRef: unknown,
  absoluteX: number,
  absoluteY: number
): ComponentCoords | null {
  const measured = measure(animatedRef);
  if (measured === null) {
    return null;
  }
  return { x: absoluteX - measured.pageX, y: absoluteY - measured.pageY };
}

/** @deprecated Gesture state is owned by react-native-gesture-handler. */
export function setGestureState(_handlerTag: number, _newState: number): void {
  logger.warnOnce(
    'setGestureState is deprecated and no longer has any effect. Use react-native-gesture-handler instead.',
    1
  );
}

/** Resolves a host instance to its native tag. */
export function findNodeHandle(component: unknown): number | null {
  if (component === null || component === undefined) {
    return null;
  }
  const reactNative = tryRequire<{ findNodeHandle?: (value: unknown) => number | null }>(
    'react-native'
  );
  if (typeof reactNative?.findNodeHandle === 'function') {
    return reactNative.findNodeHandle(component);
  }
  return tagOf(component);
}

export { viewTagOf };
