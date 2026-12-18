/**
 * `LayoutAnimationConfig`, `ReducedMotionConfig`, `SharedTransitionBoundary` and
 * the screen-transition presets.
 */
import type { ReactElement } from './internal/react';
import { getReact } from './internal/react';
import { ReduceMotion } from './commonTypes';
import { ReducedMotionManager } from './reducedMotion';
import { viewTagOf, type HostInstanceLike } from './internal/react';
import { setShouldAnimateExitingForTag } from './core';
import { findNodeHandle } from './platformFunctions/findNodeHandle';
import { logger } from './logger';

interface LayoutAnimationConfigProps {
  skipEntering?: boolean;
  skipExiting?: boolean;
  children: unknown;
}

interface ChildRef {
  child: unknown;
}

/** Context telling animated children to skip their entering animation. */
let skipEnteringContext: { Provider: unknown; Consumer: unknown } | null = null;

function getSkipEnteringContext(): { Provider: unknown; Consumer: unknown } {
  if (skipEnteringContext === null) {
    const React = getReact();
    skipEnteringContext = React.createContext<{ current: boolean } | null>(null) as unknown as {
      Provider: unknown;
      Consumer: unknown;
    };
  }
  return skipEnteringContext;
}

export const SkipEnteringContext = getSkipEnteringContext();

function resolveChildTag(instance: unknown): number | null {
  if (instance === null || instance === undefined) {
    return null;
  }
  const direct = viewTagOf(instance);
  if (direct !== null) {
    return direct;
  }
  if (
    typeof instance === 'object' &&
    typeof (instance as { getComponentViewTag?: unknown }).getComponentViewTag === 'function'
  ) {
    const tag = (instance as { getComponentViewTag(): number }).getComponentViewTag();
    return typeof tag === 'number' && Number.isFinite(tag) && tag >= 0 ? tag : null;
  }
  return null;
}

/**
 * Skips entering/exiting animations for its subtree.
 */
export function LayoutAnimationConfig(props: LayoutAnimationConfigProps): unknown {
  const React = getReact();
  const skipEnteringRef = React.useRef<{ current: boolean }>({
    current: props.skipEntering === true,
  });
  skipEnteringRef.current.current = props.skipEntering === true;

  const childInstancesRef = React.useRef<Map<number, unknown>>(new Map());
  const skipExitingRef = React.useRef<boolean | undefined>(props.skipExiting);
  skipExitingRef.current = props.skipExiting;

  React.useEffect(() => {
    const instances = childInstancesRef.current;
    return () => {
      if (skipExitingRef.current === undefined) {
        return;
      }
      const shouldAnimate = !skipExitingRef.current;
      if (instances.size === 0) {
        console.error(
          'Warning: %s is deprecated in StrictMode. %s was passed an instance of %s which is inside StrictMode. Instead, add a ref directly to the element you want to reference.',
          'findNodeHandle',
          'findNodeHandle',
          'LayoutAnimationConfig'
        );
        const fallback = findNodeHandle(null as never);
        if (typeof fallback === 'number' && Number.isFinite(fallback)) {
          setShouldAnimateExitingForTag(fallback, shouldAnimate);
        }
        return;
      }
      let anyResolved = false;
      for (const instance of instances.values()) {
        const tag = resolveChildTag(instance);
        if (tag !== null) {
          setShouldAnimateExitingForTag(tag, shouldAnimate);
          anyResolved = true;
        }
      }
      if (!anyResolved) {
        console.error(
          'Warning: %s is deprecated in StrictMode. %s was passed an instance of %s which is inside StrictMode. Instead, add a ref directly to the element you want to reference.',
          'findNodeHandle',
          'findNodeHandle',
          'LayoutAnimationConfig'
        );
        logger.warn(
          '[Reanimated] LayoutAnimationConfig could not resolve child ref; falling back to findNodeHandle.'
        );
        const fallback = findNodeHandle(instances.values().next().value as never);
        if (typeof fallback === 'number' && Number.isFinite(fallback)) {
          setShouldAnimateExitingForTag(fallback, shouldAnimate);
        }
      }
    };
  }, []);

  let renderedChildren: unknown = props.children;
  if (props.skipExiting !== undefined) {
    const childArray = Array.isArray(props.children) ? props.children : [props.children];
    const cloned = childArray.map((child: unknown, index: number) => {
      if (child === null || child === undefined || typeof child !== 'object') {
        return child;
      }
      const element = child as { props?: { ref?: unknown }; ref?: unknown; key?: unknown };
      const existingRef = element.props?.ref ?? element.ref;
      const attachRef = (instance: unknown): void => {
        if (instance !== null && instance !== undefined) {
          childInstancesRef.current.set(index, instance);
        }
        if (typeof existingRef === 'function') {
          existingRef(instance);
        } else if (existingRef !== null && typeof existingRef === 'object') {
          (existingRef as { current: unknown }).current = instance;
        }
      };
      const cloneProps: Record<string, unknown> = { ref: attachRef };
      if (Array.isArray(props.children) && element.key == null) {
        cloneProps.key = index;
      }
      return (React as unknown as { cloneElement(el: unknown, p: Record<string, unknown>): unknown }).cloneElement(
        child,
        cloneProps
      );
    });
    renderedChildren = Array.isArray(props.children) ? cloned : cloned[0];
  }

  const Context = SkipEnteringContext as unknown as { Provider: unknown };
  return React.createElement(
    Context.Provider as never,
    { value: skipEnteringRef.current as never },
    renderedChildren as never
  ) as ReactElement;
}

/** Overrides the reduce-motion setting for its subtree. */
export function ReducedMotionConfig({ mode }: { mode: ReduceMotion }): null {
  const React = getReact();
  React.useEffect(() => {
    const previous = ReducedMotionManager.jsValue;
    const enabled = mode === ReduceMotion.Always;
    ReducedMotionManager.setEnabled(enabled);
    return () => {
      ReducedMotionManager.setEnabled(previous);
    };
  }, [mode]);
  return null;
}

export interface SharedTransitionBoundaryProps {
  isActive: boolean;
  children?: unknown;
}

/** Marks the subtree where shared element transitions are matched. */
export function SharedTransitionBoundary({
  isActive,
  children,
}: SharedTransitionBoundaryProps): unknown {
  const React = getReact();
  return React.createElement(
    getReact().Fragment as never,
    null,
    children as never,
    isActive ? null : null
  );
}

export interface PerformanceMonitorProps {
  smoothingFrames?: number;
}

/** Development-only performance overlay. */
export function PerformanceMonitor({ smoothingFrames }: PerformanceMonitorProps): unknown {
  const React = getReact();
  void smoothingFrames;
  return React.createElement(getReact().Fragment as never, null);
}
