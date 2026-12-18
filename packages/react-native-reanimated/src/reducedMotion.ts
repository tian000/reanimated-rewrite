/**
 * "Reduce motion" accessibility bridge.
 *
 * The value is read once at start-up (like the platform setting is) and then
 * kept up to date through the accessibility info listener where the host
 * provides one.
 */
import { ReduceMotion } from './commonTypes';
import type { Mutable } from './commonTypes';
import { tryRequire } from './internal/runtime';
import { makeMutable } from './mutables';

interface AccessibilityInfoLike {
  isReduceMotionEnabled?(): Promise<boolean>;
  addEventListener?(
    event: string,
    listener: (enabled: boolean) => void
  ): { remove(): void } | undefined;
  removeEventListener?(event: string, listener: (enabled: boolean) => void): void;
}

interface ReactNativeWithAccessibility {
  AccessibilityInfo?: AccessibilityInfoLike;
}

function accessibilityInfo(): AccessibilityInfoLike | null {
  return tryRequire<ReactNativeWithAccessibility>('react-native')?.AccessibilityInfo ?? null;
}

let systemSettingRequested = false;

/** Reads the system setting; `false` when the host cannot report it. */
export function isReducedMotionEnabledInSystem(): boolean {
  const info = accessibilityInfo();
  if (info === null) {
    return false;
  }
  if (!systemSettingRequested) {
    systemSettingRequested = true;
    // The setting is read once and then kept up to date by the listener below.
    info
      .isReduceMotionEnabled?.()
      .then((enabled) => {
        ReducedMotionManager.setEnabled(enabled);
      })
      .catch(() => undefined);
  }
  return ReducedMotionManager.jsValue;
}

export interface ReducedMotionManagerType {
  jsValue: boolean;
  uiValue: Mutable<boolean>;
  listeners: Set<() => void>;
  setEnabled: (value: boolean) => void;
}

/** Creates a reduced-motion manager seeded with `initialValue`. */
export function createReducedMotionManager(initialValue: boolean): ReducedMotionManagerType {
  const uiValue = makeMutable(initialValue);
  const listeners = new Set<() => void>();
  return {
    jsValue: initialValue,
    uiValue,
    listeners,
    setEnabled(value: boolean): void {
      if (this.jsValue === value) {
        return;
      }
      this.jsValue = value;
      this.uiValue.value = value;
      for (const listener of Array.from(this.listeners)) {
        listener();
      }
    },
  };
}

export const ReducedMotionManager: ReducedMotionManagerType = createReducedMotionManager(false);

/** Resolves whether an animation configured with `config` must be skipped. */
export function getReduceMotionFromConfig(config?: ReduceMotion): boolean {
  switch (config) {
    case ReduceMotion.Always:
      return true;
    case ReduceMotion.Never:
      return false;
    case ReduceMotion.System:
    case undefined:
      return isReducedMotionEnabledInSystem();
    default:
      return false;
  }
}

/** Value stored on the animation object (undefined keeps it unspecified). */
export function getReduceMotionForAnimation(config?: ReduceMotion): boolean | undefined {
  if (config === undefined) {
    return undefined;
  }
  return getReduceMotionFromConfig(config);
}
