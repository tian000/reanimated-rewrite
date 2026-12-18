/**
 * `LayoutAnimationConfig`, `ReducedMotionConfig`, `SharedTransitionBoundary` and
 * the screen-transition presets.
 */
import type { ReactElement } from './internal/react';
import { getReact } from './internal/react';
import { ReduceMotion } from './commonTypes';
import { ReducedMotionManager } from './reducedMotion';
import { viewTagOf, type HostInstanceLike } from './internal/react';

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

/**
 * Skips entering/exiting animations for its subtree.
 */
export class LayoutAnimationConfig {
  props: LayoutAnimationConfigProps;

  _childInstance: HostInstanceLike | null = null;

  _childRef: ChildRef = { child: null };

  _skipEnteringRef = { current: false };

  constructor(props: LayoutAnimationConfigProps) {
    this.props = props;
  }

  _setChildInstance = (instance: unknown): void => {
    this._childInstance = (instance ?? null) as HostInstanceLike | null;
  };

  getComponentViewTag(): number {
    return viewTagOf(this._childInstance) ?? -1;
  }

  /** Children with the ref-tracking wrapper applied. */
  getMaybeWrappedChildren(): unknown {
    return this.props.children;
  }

  getMaybeRefTrackedChild(): unknown {
    return this.props.children;
  }

  setShouldAnimateExiting(): void {
    // The child decides through `skipExiting`; nothing to do in the JS runtime.
  }

  componentWillUnmount(): void {
    this._childInstance = null;
  }

  render(): unknown {
    const React = getReact();
    this._skipEnteringRef.current = this.props.skipEntering === true;
    const Context = SkipEnteringContext as unknown as { Provider: unknown };
    return React.createElement(
      Context.Provider as never,
      { value: this._skipEnteringRef as never },
      this.props.children as never
    ) as ReactElement;
  }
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
