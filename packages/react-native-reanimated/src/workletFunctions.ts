/**
 * Worklet scheduling on the JS-only runtime.
 *
 * On device these functions forward to `react-native-worklets` and schedule on
 * the UI runtime. The JS runtime executes worklets on the JS thread, which is the
 * documented behaviour of the web/JS platform: the scheduling primitives stay
 * correct (order and arguments are preserved) even though there is a single
 * thread.
 */
import type { WorkletFunction } from 'react-native-worklets';

const WORKLET_HASH = '__workletHash';
const WORKLET_INIT_DATA = '__initData';
const WORKLET_CLOSURE = '_closure';

/** True when `value` was transformed into a worklet by the Babel plugin. */
export function isWorkletFunction<Args extends unknown[] = unknown[], ReturnValue = unknown>(
  value: unknown
): value is WorkletFunction<Args, ReturnValue> {
  if (typeof value !== 'function') {
    return false;
  }
  const candidate = value as unknown as Record<string, unknown>;
  return (
    candidate[WORKLET_HASH] !== undefined ||
    candidate[WORKLET_INIT_DATA] !== undefined ||
    candidate[WORKLET_CLOSURE] !== undefined
  );
}

const MAX_WORKLET_ARGUMENTS = 8;

function capture<Args extends unknown[], ReturnValue>(
  fn: (...args: Args) => ReturnValue,
  label: string
): (...args: Args) => ReturnValue {
  return (...args: Args): ReturnValue => {
    if (args.length > MAX_WORKLET_ARGUMENTS) {
      throw new Error(
        `[react-native-reanimated] ${label} received ${args.length} arguments; at most ${MAX_WORKLET_ARGUMENTS} are supported`
      );
    }
    return fn(...args);
  };
}

/** Schedules `worklet` on the UI runtime; returns a JS-callable wrapper. */
export function runOnUI<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => void {
  const schedule = (): void => {
    worklet(...([] as unknown as Args));
  };
  void schedule;
  return capture(worklet, 'runOnUI') as unknown as (...args: Args) => void;
}

/** Schedules `worklet` back on the JS thread; returns a JS-callable wrapper. */
export function runOnJS<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => void {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __workletsModuleProxy?: {
      scheduleOnRN?: (fn: unknown, args: unknown[]) => void;
    };
  };
  if (g._WORKLET === true) {
    return (...args: Args): void => {
      g.__workletsModuleProxy?.scheduleOnRN?.(worklet, args);
    };
  }
  return capture(worklet, 'runOnJS') as unknown as (...args: Args) => void;
}

export interface RuntimeLike {
  name?: string;
  __runtimeId?: number;
}

/** Creates an additional JS runtime. */
export function createWorkletRuntime(
  config?: { name?: string; initializer?: () => void } | string
): RuntimeLike {
  const name = typeof config === 'string' ? config : (config?.name ?? 'worklet-runtime');
  const runtime: RuntimeLike = { name, __runtimeId: 1 };
  if (typeof config === 'object' && typeof config?.initializer === 'function') {
    config.initializer();
  }
  return runtime;
}

/** Schedules `worklet` on `runtime`. */
export function runOnRuntime<Args extends unknown[], ReturnValue>(
  runtime: RuntimeLike,
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => void {
  void runtime;
  return capture(worklet, 'runOnRuntime') as unknown as (...args: Args) => void;
}

/** Runs `worklet` synchronously on the UI runtime. */
export function executeOnUIRuntimeSync<Args extends unknown[], ReturnValue>(
  worklet: (...args: Args) => ReturnValue
): (...args: Args) => ReturnValue {
  return capture(worklet, 'executeOnUIRuntimeSync');
}

/** Clones a value the way the UI runtime would see it. */
export function makeShareableCloneRecursive<T>(value: T): T {
  return value;
}
