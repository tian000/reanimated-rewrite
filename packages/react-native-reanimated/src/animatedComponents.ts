/**
 * The `Animated` namespace: `Animated.View`, `Animated.Text`, ... and
 * `Animated.createAnimatedComponent`.
 *
 * Host components are resolved lazily so that importing this module does not
 * require `react-native` to be installed (type checking and Node tooling import
 * the package too).
 */
import { createAnimatedComponent } from './createAnimatedComponent';
import { getReact, getReactNative } from './internal/react';
import { isSharedValue } from './isSharedValue';
import type { SharedValue } from './commonTypes';

type ComponentLike = (props: Record<string, unknown>) => unknown;

const animatedCache = new Map<string, ComponentLike>();

function hostComponent(name: string): unknown {
  const reactNative = getReactNative() as unknown as Record<string, unknown>;
  const host = reactNative[name];
  if (host === undefined) {
    throw new Error(`[react-native-reanimated] react-native does not export "${name}"`);
  }
  return host;
}

function animatedHost(name: string): ComponentLike {
  const cached = animatedCache.get(name);
  if (cached !== undefined) {
    return cached;
  }
  const created = createAnimatedComponent(hostComponent(name)) as ComponentLike;
  animatedCache.set(name, created);
  return created;
}

function lazyAnimatedHost(name: string): ComponentLike {
  const React = getReact();
  const Lazy = React.forwardRef((props: unknown, ref: unknown): unknown => {
    const p = (props ?? {}) as Record<string, unknown>;
    return React.createElement(animatedHost(name) as never, { ...p, ref } as never);
  });
  return Lazy as unknown as ComponentLike;
}

/** `Animated.View`. */
export const AnimatedView = lazyAnimatedHost('View');
function unwrapTextChildren(children: unknown, sharedOut: unknown[]): unknown {
  if (isSharedValue(children)) {
    sharedOut.push(children);
    return children.value;
  }
  if (Array.isArray(children)) {
    return children.map((child) => unwrapTextChildren(child, sharedOut));
  }
  return children;
}

/** `Animated.Text` with reactive SharedValue children support. */
export function AnimatedText(props: Record<string, unknown>): unknown {
  const React = getReact();
  const [, setTick] = React.useState(0);
  const sharedChildren: unknown[] = [];
  const resolvedChildren = unwrapTextChildren(props.children, sharedChildren);

  React.useEffect(() => {
    if (sharedChildren.length === 0) {
      return;
    }
    const unsubs: Array<() => void> = [];
    for (let i = 0; i < sharedChildren.length; i += 1) {
      const sv = sharedChildren[i] as {
        addListener(id: number, fn: () => void): void;
        removeListener(id: number): void;
      };
      const listenerId = 900_000 + i;
      sv.addListener(listenerId, () => setTick((n: number) => n + 1));
      unsubs.push(() => sv.removeListener(listenerId));
    }
    return () => {
      for (const unsub of unsubs) {
        unsub();
      }
    };
  });

  return React.createElement(animatedHost('Text') as never, {
    ...props,
    children: resolvedChildren,
  } as never);
}
/** `Animated.Image`. */
export const AnimatedImage = lazyAnimatedHost('Image');
/** `Animated.ScrollView` component (without the `scrollViewOffset` sugar). */
export const AnimatedScrollViewComponent = lazyAnimatedHost('ScrollView');

export interface AnimatedScrollViewProps extends Record<string, unknown> {
  scrollViewOffset?: SharedValue<number>;
}

/** Scroll view whose offset can be bound to a shared value. */
export function AnimatedScrollView(props: AnimatedScrollViewProps): unknown {
  const React = getReact();
  const { scrollViewOffset, onScroll, ...rest } = props;
  const updateOffset = (event: { nativeEvent?: { contentOffset?: { y?: number } } }): void => {
    const offset = event.nativeEvent?.contentOffset;
    if (scrollViewOffset !== undefined && offset?.y !== undefined) {
      scrollViewOffset.value = offset.y;
    }
  };
  const handler =
    typeof onScroll === 'function'
      ? (event: { nativeEvent?: { contentOffset?: { y?: number } } }): void => {
          updateOffset(event);
          (onScroll as (event: unknown) => void)(event);
        }
      : scrollViewOffset === undefined
        ? undefined
        : updateOffset;
  return React.createElement(AnimatedScrollViewComponent as never, {
    ...rest,
    onScroll: handler,
  } as never);
}

export interface FlatListPropsWithLayout extends Record<string, unknown> {
  itemLayoutAnimation?: unknown;
  skipEnteringExitingAnimations?: boolean;
  CellRendererComponentStyle?: unknown;
}

/** `Animated.FlatList`, honouring `itemLayoutAnimation`. */
export function ReanimatedFlatList(props: FlatListPropsWithLayout): unknown {
  const React = getReact();
  const { itemLayoutAnimation, skipEnteringExitingAnimations, CellRendererComponentStyle, ...rest } =
    props;
  void skipEnteringExitingAnimations;
  void CellRendererComponentStyle;
  return React.createElement(animatedHost('FlatList') as never, {
    ...rest,
    ...(itemLayoutAnimation === undefined ? {} : { itemLayoutAnimation }),
  } as never);
}

/** Deprecated no-op kept for API compatibility. */
export function addWhitelistedNativeProps(_props?: Record<string, boolean>): void {
  // Reanimated 4 accepts every native prop.
}

/** Deprecated no-op kept for API compatibility. */
export function addWhitelistedUIProps(_props?: Record<string, boolean>): void {
  // Reanimated 4 accepts every UI prop.
}

/** The `Animated` namespace (default export of the package). */
export const Animated = {
  View: AnimatedView,
  Text: AnimatedText,
  Image: AnimatedImage,
  ScrollView: AnimatedScrollView,
  FlatList: ReanimatedFlatList,
  createAnimatedComponent,
  addWhitelistedNativeProps,
  addWhitelistedUIProps,
};
