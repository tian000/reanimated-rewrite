/**
 * Reanimated hooks.
 *
 * The JS runtime implements the contract documented by the public API: shared
 * values are observable boxes, hooks register mappers, and animated styles and
 * props are live objects that host components subscribe to.
 */
import type {
  AnimatedKeyboardInfo,
  AnimatedKeyboardOptions,
  AnimatedSensor,
  Descriptor,
  SensorConfig,
  SensorType,
  SensorValueMap,
  SharedValue,
  StyleProps,
} from './commonTypes';
import { IOSReferenceFrame, InterfaceOrientation, KeyboardState } from './commonTypes';
import { hasStyleAnimations, withStyleAnimation } from './animations';
import type { FrameInfo } from './frameCallback';
import {
  registerFrameCallback,
  setFrameCallbackActive,
  unregisterFrameCallback,
  updateFrameCallback,
} from './frameCallback';
import { getReact, viewTagOf, type HostInstanceLike } from './internal/react';
import { findNodeHandle } from './platformFunctions/findNodeHandle';
import { isSensorAvailable, registerSensor, unregisterSensor } from './core';
import { addFrameTask, removeFrameTask } from './internal/frameLoop';
import { IS_JEST, monotonicNow, tryRequire } from './internal/runtime';
import { withRecorder } from './internal/subscribers';
import { ensureUiReanimatedEngine, type UiRuntimeApi } from './internal/uiEngine';
import { startMapper, stopMapper } from './mappers';
import {
  makeMutable,
  registerRnSettleHandler,
  silentStopAnimation,
  unregisterRnSettleHandler,
} from './mutables';
import { ReducedMotionManager } from './reducedMotion';
import { makeViewDescriptorsSet } from './ViewDescriptorsSet';
import { WorkletEventHandler } from './WorkletEventHandler';

export type DependencyList = readonly unknown[] | undefined;

type StyleUpdater = (forceUpdate?: boolean) => void;

/** Handle returned by `useAnimatedStyle`. */
export interface AnimatedStyleHandle<Style = StyleProps> {
  viewDescriptors: ReturnType<typeof makeViewDescriptorsSet>;
  initial: { value: Style; updater: () => Style };
  styleUpdaterContainer: { current: StyleUpdater | undefined };
  readonly __isReanimatedStyleHandle: true;
  getCurrentStyle(): Style;
  subscribe(listener: () => void): () => void;
}

const STYLE_HANDLE_MARKER = '__isReanimatedStyleHandle';
const ANIMATED_PROPS_MARKER = '__reanimatedAnimatedPropsHandle';

function uiStartStyleMapper(
  worklet: () => unknown,
  initialDeps: number[],
  viewTags: number[],
  initialStyle: Record<string, unknown>,
  onSettleRn: (style: Record<string, unknown>) => void,
  runImmediately: boolean
): number {
  'worklet';
  const g = globalThis as unknown as { __reanimatedUi?: UiRuntimeApi };
  if (g.__reanimatedUi === undefined) {
    return 0;
  }
  return g.__reanimatedUi.startMapper(
    worklet,
    initialDeps,
    viewTags,
    true,
    initialStyle,
    onSettleRn,
    runImmediately
  );
}

function uiUpdateMapperTags(mapperId: number, viewTags: number[]): void {
  'worklet';
  const g = globalThis as unknown as { __reanimatedUi?: UiRuntimeApi };
  g.__reanimatedUi?.updateMapperTags(mapperId, viewTags);
}

function uiStopMapper(mapperId: number): void {
  'worklet';
  const g = globalThis as unknown as { __reanimatedUi?: UiRuntimeApi };
  g.__reanimatedUi?.stopMapper(mapperId);
}

function uiStartDerivedMapper(worklet: () => unknown, targetSv: { value: unknown }): number {
  'worklet';
  const g = globalThis as unknown as { __reanimatedUi?: UiRuntimeApi };
  if (g.__reanimatedUi === undefined) {
    return 0;
  }
  return g.__reanimatedUi.startMapper(
    () => {
      targetSv.value = worklet();
    },
    [],
    [],
    false,
    null,
    null,
    true
  );
}

function uiStartReactionMapper(
  prepare: () => unknown,
  react: (next: unknown, prev: unknown) => void
): number {
  'worklet';
  const g = globalThis as unknown as { __reanimatedUi?: UiRuntimeApi };
  if (g.__reanimatedUi === undefined) {
    return 0;
  }
  let hasPrev = false;
  let prev: unknown = null;
  return g.__reanimatedUi.startMapper(
    () => {
      const next = prepare();
      if (hasPrev && Object.is(prev, next)) {
        return;
      }
      const oldPrev = hasPrev ? prev : null;
      hasPrev = true;
      prev = next;
      react(next, oldPrev);
    },
    [],
    [],
    false,
    null,
    null,
    true
  );
}

function readDescriptorTags(viewDescriptors: unknown): number[] {
  const descriptors = viewDescriptors as {
    value?: Array<{ tag?: number }>;
    shareableViewDescriptors?: { value?: Array<{ tag?: number }> };
    sharableViewDescriptors?: { value?: Array<{ tag?: number }> };
  };
  const list =
    descriptors?.value ??
    descriptors?.shareableViewDescriptors?.value ??
    descriptors?.sharableViewDescriptors?.value;
  const tags: number[] = [];
  if (Array.isArray(list)) {
    for (let i = 0; i < list.length; i += 1) {
      const t = list[i]?.tag;
      if (typeof t === 'number' && t >= 0 && !tags.includes(t)) {
        tags.push(t);
      }
    }
  }
  return tags;
}

function applySettledStyleToHandle<Style extends StyleProps>(
  state: HandleState<Style>,
  settled: Record<string, unknown>
): void {
  state.handle.initial.value = settled as Style;
  const nextKeys = new Set(Object.keys(settled));
  for (const key of state.liveKeys) {
    if (!nextKeys.has(key)) {
      delete (state.handle as unknown as Record<string, unknown>)[key];
    }
  }
  state.liveKeys = nextKeys;
  for (const key of nextKeys) {
    (state.handle as unknown as Record<string, unknown>)[key] = settled[key];
  }
  for (const subscriber of Array.from(state.subscribers)) {
    subscriber();
  }
}

const MAX_DEPENDENCIES = 256;

function isStyleHandle(value: unknown): value is AnimatedStyleHandle {
  return (
    value !== null &&
    typeof value === 'object' &&
    (value as Record<string, unknown>)[STYLE_HANDLE_MARKER] === true
  );
}

/** True when `value` was produced by `useAnimatedStyle`. */
export function isAnimatedStyleHandle(value: unknown): value is AnimatedStyleHandle {
  return isStyleHandle(value);
}

/** True when `value` was produced by `useAnimatedProps`. */
export function isAnimatedProps(value: unknown): boolean {
  return value !== null && typeof value === 'object' && ANIMATED_PROPS_MARKER in value;
}

/** Subscribes to updates of an animated style/props object, if it is one. */
export function subscribeToAnimatedValue(
  value: unknown,
  listener: () => void
): (() => void) | null {
  if (isStyleHandle(value)) {
    return value.subscribe(listener);
  }
  if (isAnimatedProps(value)) {
    const handle = (value as Record<string, unknown>)[ANIMATED_PROPS_MARKER] as AnimatedStyleHandle;
    return handle.subscribe(listener);
  }
  return null;
}

interface HandleState<Style> {
  handle: AnimatedStyleHandle<Style>;
  subscribers: Set<() => void>;
  /** Style keys published on the handle itself (the handle is a live style). */
  liveKeys: Set<string>;
  cancel?: () => void;
}

function createHandleState<Style extends StyleProps>(updater: () => Style): HandleState<Style> {
  const subscribers = new Set<() => void>();
  const handle: AnimatedStyleHandle<Style> = {
    viewDescriptors: makeViewDescriptorsSet(),
    initial: { value: {} as Style, updater },
    styleUpdaterContainer: { current: undefined },
    __isReanimatedStyleHandle: true,
    getCurrentStyle(): Style {
      return handle.initial.value;
    },
    subscribe(listener: () => void): () => void {
      subscribers.add(listener);
      return () => {
        subscribers.delete(listener);
      };
    },
  };
  return { handle, subscribers, liveKeys: new Set<string>() };
}

/**
 * Builds the updater that recomputes a style and drives the animations found in
 * it, mirroring the native `styleUpdater` worklet.
 */
function uiNotifyUpdateProps(tags: number[], updates: Record<string, unknown>): void {
  'worklet';
  const g = globalThis as unknown as {
    _updateProps?: (
      operations: Array<{
        tag: number;
        shadowNodeWrapper: { tag: number };
        updates: Record<string, unknown>;
      }>
    ) => void;
  };
  if (typeof g._updateProps === 'function') {
    const ops = [];
    for (let i = 0; i < tags.length; i += 1) {
      const tag = tags[i];
      ops.push({ tag, shadowNodeWrapper: { tag }, updates });
    }
    if (ops.length > 0) {
      g._updateProps(ops);
    }
  }
}

function createStyleUpdater<Style extends StyleProps>(
  state: HandleState<Style>,
  updater: () => Style
): StyleUpdater {
  let running: ReturnType<typeof withStyleAnimation> | null = null;
  let taskId: number | null = null;
  let lastPublished: Record<string, unknown> | null = null;

  state.cancel = (): void => {
    running = null;
    if (taskId !== null) {
      removeFrameTask(taskId);
      taskId = null;
    }
  };

  const publish = (
    value: Style,
    notifyUi = true,
    syncReact = true,
    allowUnchangedAnimating = true
  ): void => {
    state.handle.initial.value = value;
    // The handle doubles as the live style object: `style.opacity` reads the
    // value produced by the last updater run, which is what host components and
    // jest matchers observe.
    const nextRecord = value as Record<string, unknown>;
    if (lastPublished !== null) {
      for (const key of Object.keys(nextRecord)) {
        if (
          (key === 'backgroundColor' ||
            key === 'color' ||
            key === 'borderColor' ||
            key === 'tintColor') &&
          typeof nextRecord[key] === 'number' &&
          typeof lastPublished[key] === 'string'
        ) {
          nextRecord[key] = lastPublished[key];
        }
      }
    }
    const nextKeys = new Set(Object.keys(nextRecord));
    for (const key of state.liveKeys) {
      if (!nextKeys.has(key)) {
        delete (state.handle as unknown as Record<string, unknown>)[key];
      }
    }
    state.liveKeys = nextKeys;
    for (const key of nextKeys) {
      (state.handle as unknown as Record<string, unknown>)[key] = nextRecord[key];
    }
    let changedSinceLastPublish = false;
    if (lastPublished !== null) {
      const prevKeys = Object.keys(lastPublished);
      if (prevKeys.length !== nextKeys.size) {
        changedSinceLastPublish = true;
      } else {
        for (const key of nextKeys) {
          if (!Object.is(lastPublished[key], nextRecord[key])) {
            changedSinceLastPublish = true;
            break;
          }
        }
      }
    }
    if (nextKeys.size > 0) {
      lastPublished = { ...nextRecord };
    }
    if (notifyUi && changedSinceLastPublish && !IS_JEST && nextKeys.size > 0) {
      const worklets = getNativeWorkletsBridge();
      const tags = readDescriptorTags(state.handle.viewDescriptors);
      if (tags.length > 0 && worklets !== null && typeof worklets.scheduleOnUI === 'function') {
        worklets.scheduleOnUI(uiNotifyUpdateProps, tags, nextRecord);
      }
    }
    if (syncReact) {
      for (const subscriber of Array.from(state.subscribers)) {
        subscriber();
      }
    }
  };

  return (): void => {
    const nextStyle = updater();
    if (!hasStyleAnimations(nextStyle)) {
      running = null;
      publish(nextStyle, true, true);
      return;
    }
    const prevAnimation = running;
    const animation = withStyleAnimation(nextStyle);
    running = animation;
    animation.onStart(
      animation,
      state.handle.initial.value,
      monotonicNow(),
      (prevAnimation ?? null) as unknown as typeof animation
    );
    publish(animation.current as Style, false, true);
    if (taskId === null) {
      taskId = addFrameTask((timestamp) => {
        if (running === null) {
          taskId = null;
          return false;
        }
        const finished = running.onFrame(running, timestamp);
        publish(running.current as Style, true, true);
        if (finished) {
          running = null;
          taskId = null;
          return false;
        }
        return true;
      });
    }
  };
}

function extractWorkletDeps(dependencies: DependencyList, worklets: unknown[]): readonly unknown[] {
  if (dependencies !== undefined) {
    if (dependencies.length > MAX_DEPENDENCIES) {
      throw new Error(
        `[react-native-reanimated] a dependency list cannot be longer than ${MAX_DEPENDENCIES} entries`
      );
    }
    return dependencies;
  }
  const deps: unknown[] = [];
  for (let i = 0; i < worklets.length; i += 1) {
    const w = worklets[i] as
      | { __closure?: Record<string, unknown>; __workletHash?: unknown }
      | null
      | undefined;
    if (w !== null && w !== undefined && (typeof w === 'function' || typeof w === 'object')) {
      if (w.__workletHash !== undefined) {
        deps.push(w.__workletHash);
      }
      const closure = w.__closure;
      if (closure !== null && closure !== undefined && typeof closure === 'object') {
        const keys = Object.keys(closure);
        for (let j = 0; j < keys.length; j += 1) {
          deps.push(closure[keys[j]!]);
        }
      }
    }
  }
  return deps;
}

function useWorkletDepsVersion(dependencies: DependencyList, ...worklets: unknown[]): number {
  const React = getReact();
  const nextDeps = extractWorkletDeps(dependencies, worklets);
  const stateRef = React.useRef<{ deps: readonly unknown[]; version: number } | null>(null);
  if (stateRef.current === null) {
    stateRef.current = { deps: nextDeps, version: 1 };
    return 1;
  }
  const prevDeps = stateRef.current.deps;
  let changed = prevDeps.length !== nextDeps.length;
  if (!changed) {
    for (let i = 0; i < nextDeps.length; i += 1) {
      if (!Object.is(prevDeps[i], nextDeps[i])) {
        changed = true;
        break;
      }
    }
  }
  if (changed) {
    stateRef.current = { deps: nextDeps, version: stateRef.current.version + 1 };
  }
  return stateRef.current.version;
}

function dependenciesKey(dependencies: DependencyList): string {
  if (dependencies === undefined) {
    return 'none';
  }
  if (dependencies.length > MAX_DEPENDENCIES) {
    throw new Error(
      `[react-native-reanimated] a dependency list cannot be longer than ${MAX_DEPENDENCIES} entries`
    );
  }
  return dependencies.map((value) => String(value)).join(',');
}

/** Lets you create a styles object which can be animated by shared values. */
export function useAnimatedStyle<Style extends StyleProps>(
  updater: () => Style,
  dependencies?: DependencyList
): AnimatedStyleHandle<Style> {
  const React = getReact();
  const stateRef = React.useRef<HandleState<Style> | null>(null);
  if (stateRef.current === null) {
    stateRef.current = createHandleState<Style>(updater);
    const useNativeUi = !IS_JEST && '__workletHash' in updater && ensureUiReanimatedEngine();
    if (useNativeUi) {
      try {
        const rawInitial = updater();
        if (hasStyleAnimations(rawInitial)) {
          const anim = withStyleAnimation(rawInitial);
          anim.onStart(anim, {}, monotonicNow(), null as unknown as typeof anim);
          applySettledStyleToHandle(
            stateRef.current,
            (anim.current ?? {}) as Record<string, unknown>
          );
        } else {
          applySettledStyleToHandle(stateRef.current, rawInitial as Record<string, unknown>);
        }
      } catch (error) {
        const errorUtils = (
          globalThis as unknown as {
            ErrorUtils?: {
              getGlobalHandler?: () => (err: unknown, isFatal?: boolean) => void;
            };
          }
        ).ErrorUtils;
        if (typeof errorUtils?.getGlobalHandler === 'function') {
          errorUtils.getGlobalHandler()(error, false);
        }
      }
    } else {
      const initialUpdater = createStyleUpdater(stateRef.current, updater);
      stateRef.current.handle.styleUpdaterContainer.current = initialUpdater;
      try {
        initialUpdater();
      } catch (error) {
        const errorUtils = (
          globalThis as unknown as {
            ErrorUtils?: {
              getGlobalHandler?: () => (err: unknown, isFatal?: boolean) => void;
            };
          }
        ).ErrorUtils;
        if (!IS_JEST && typeof errorUtils?.getGlobalHandler === 'function') {
          errorUtils.getGlobalHandler()(error, false);
        } else {
          throw error;
        }
      }
    }
  }
  const state = stateRef.current;

  React.useEffect(() => {
    const worklets = !IS_JEST ? getNativeWorkletsBridge() : null;
    const canRunOnUi =
      !IS_JEST &&
      '__workletHash' in updater &&
      worklets !== null &&
      typeof worklets.runOnUISync === 'function' &&
      typeof worklets.scheduleOnUI === 'function' &&
      ensureUiReanimatedEngine();

    if (canRunOnUi) {
      // Mount pass on JS (call #2) captures exact SharedValue dependency IDs
      // and initial style without starting any RN-thread animation loop.
      const recordedIds: number[] = [];
      let mountHasAnims = false;
      try {
        withRecorder(
          (mutable) => {
            const id = (mutable as unknown as { __mutableId?: number }).__mutableId;
            if (typeof id === 'number' && id > 0 && !recordedIds.includes(id)) {
              recordedIds.push(id);
            }
          },
          () => {
            const mountStyle = updater();
            mountHasAnims = hasStyleAnimations(mountStyle);
            if (!mountHasAnims) {
              applySettledStyleToHandle(state, mountStyle as Record<string, unknown>);
            }
          }
        );
      } catch (error) {
        const errorUtils = (
          globalThis as unknown as {
            ErrorUtils?: {
              getGlobalHandler?: () => (err: unknown, isFatal?: boolean) => void;
            };
          }
        ).ErrorUtils;
        if (typeof errorUtils?.getGlobalHandler === 'function') {
          errorUtils.getGlobalHandler()(error, false);
        }
      }
      const tags = readDescriptorTags(state.handle.viewDescriptors);
      const onSettleRn = (settled: Record<string, unknown>): void => {
        applySettledStyleToHandle(state, settled);
      };
      const runImmediately = mountHasAnims && recordedIds.length === 0;
      const uiMapperId = worklets.runOnUISync!(
        uiStartStyleMapper,
        updater as unknown as () => unknown,
        recordedIds,
        tags,
        { ...(state.handle.initial.value as Record<string, unknown>) },
        onSettleRn,
        runImmediately
      );
      if (uiMapperId > 0) {
        registerRnSettleHandler(uiMapperId, onSettleRn);
      }
      const descSet = state.handle.viewDescriptors as unknown as {
        subscribe?: (cb: () => void) => () => void;
      };
      const unsubscribeTags =
        typeof descSet.subscribe === 'function'
          ? descSet.subscribe(() => {
              const nextTags = readDescriptorTags(state.handle.viewDescriptors);
              worklets.scheduleOnUI?.(uiUpdateMapperTags, uiMapperId, nextTags);
            })
          : undefined;
      return () => {
        unsubscribeTags?.();
        state.cancel?.();
        state.handle.styleUpdaterContainer.current = undefined;
        if (uiMapperId > 0) {
          unregisterRnSettleHandler(uiMapperId);
          worklets.scheduleOnUI?.(uiStopMapper, uiMapperId);
        }
      };
    }

    const styleUpdater =
      state.handle.styleUpdaterContainer.current ?? createStyleUpdater(state, updater);
    state.handle.styleUpdaterContainer.current = styleUpdater;
    let mapperId = -1;
    try {
      mapperId = startMapper(styleUpdater);
    } catch (error) {
      const errorUtils = (
        globalThis as unknown as {
          ErrorUtils?: {
            getGlobalHandler?: () => (err: unknown, isFatal?: boolean) => void;
          };
        }
      ).ErrorUtils;
      if (!IS_JEST && typeof errorUtils?.getGlobalHandler === 'function') {
        errorUtils.getGlobalHandler()(error, false);
      } else {
        throw error;
      }
    }
    return () => {
      state.cancel?.();
      state.handle.styleUpdaterContainer.current = undefined;
      if (mapperId >= 0) {
        stopMapper(mapperId);
      }
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [state, useWorkletDepsVersion(dependencies, updater)]);

  return state.handle;
}

/** Lets you create animated props which can be animated by shared values. */
export const useAnimatedProps = <Props extends object>(
  updater: () => Partial<Props>,
  dependencies?: DependencyList,
  adapters?: unknown,
  _isAnimatedProps = false
): Partial<Props> => {
  const React = getReact();
  const targetRef = React.useRef<Record<string, unknown> | null>(null);
  const stateRef = React.useRef<HandleState<StyleProps> | null>(null);
  const publishInto = (props: StyleProps): void => {
    const t = targetRef.current;
    if (t === null) {
      return;
    }
    for (const key of Object.keys(t)) {
      if (!(key in props)) {
        delete t[key];
      }
    }
    Object.assign(t, props);
  };
  if (targetRef.current === null) {
    targetRef.current = {};
  }
  if (stateRef.current === null) {
    stateRef.current = createHandleState<StyleProps>(() => updater() as StyleProps);
    const initUpdater = createStyleUpdater(stateRef.current, () => updater() as StyleProps);
    stateRef.current.handle.styleUpdaterContainer.current = initUpdater;
    initUpdater();
    publishInto(stateRef.current.handle.initial.value);
  }
  const target = targetRef.current;
  const state = stateRef.current;

  React.useEffect(() => {
    const adapterList = Array.isArray(adapters) ? adapters : adapters ? [adapters] : [];
    const worklets = !IS_JEST ? getNativeWorkletsBridge() : null;
    if (
      !IS_JEST &&
      adapterList.length === 0 &&
      '__workletHash' in updater &&
      worklets !== null &&
      typeof worklets.runOnUISync === 'function' &&
      typeof worklets.scheduleOnUI === 'function' &&
      ensureUiReanimatedEngine()
    ) {
      const recordedIds: number[] = [];
      let mountHasAnims = false;
      withRecorder(
        (mutable) => {
          const id = (mutable as unknown as { __mutableId?: number }).__mutableId;
          if (typeof id === 'number' && id > 0 && !recordedIds.includes(id)) {
            recordedIds.push(id);
          }
        },
        () => {
          const mountProps = updater() as StyleProps;
          mountHasAnims = hasStyleAnimations(mountProps);
          if (!mountHasAnims) {
            applySettledStyleToHandle(state, mountProps as Record<string, unknown>);
            publishInto(mountProps);
          }
        }
      );
      const tags = readDescriptorTags(state.handle.viewDescriptors);
      const onSettleRn = (settled: Record<string, unknown>): void => {
        applySettledStyleToHandle(state, settled);
        publishInto(settled as StyleProps);
      };
      const uiMapperId = worklets.runOnUISync(
        uiStartStyleMapper,
        updater as unknown as () => unknown,
        recordedIds,
        tags,
        { ...(state.handle.initial.value as Record<string, unknown>) },
        onSettleRn,
        mountHasAnims && recordedIds.length === 0
      );
      const descSet = state.handle.viewDescriptors as unknown as {
        subscribe?: (cb: () => void) => () => void;
      };
      const unsubscribeTags =
        typeof descSet.subscribe === 'function'
          ? descSet.subscribe(() => {
              const nextTags = readDescriptorTags(state.handle.viewDescriptors);
              worklets.scheduleOnUI?.(uiUpdateMapperTags, uiMapperId, nextTags);
            })
          : undefined;
      return () => {
        unsubscribeTags?.();
        state.handle.styleUpdaterContainer.current = undefined;
        if (uiMapperId > 0) {
          worklets.scheduleOnUI?.(uiStopMapper, uiMapperId);
        }
      };
    }
    const runUpdater = (): StyleProps => {
      const props = updater() as StyleProps;
      for (const adapter of adapterList) {
        if (typeof adapter === 'function') {
          (adapter as (props: Record<string, unknown>) => void)(props);
        }
      }
      return props;
    };
    const styleUpdater =
      state.handle.styleUpdaterContainer.current ?? createStyleUpdater(state, runUpdater);
    state.handle.styleUpdaterContainer.current = styleUpdater;
    const unsubscribe = state.handle.subscribe(() => publishInto(state.handle.initial.value));
    const mapperId = startMapper(() => {
      styleUpdater();
      publishInto(state.handle.initial.value);
    });
    return () => {
      unsubscribe();
      state.handle.styleUpdaterContainer.current = undefined;
      stopMapper(mapperId);
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [state, useWorkletDepsVersion(dependencies, updater)]);

  if (!(ANIMATED_PROPS_MARKER in target)) {
    Object.defineProperty(target, ANIMATED_PROPS_MARKER, {
      value: state.handle,
      enumerable: false,
      configurable: true,
    });
  }
  return target as Partial<Props>;
};

/** Defines a shared value. */
export function useSharedValue<Value>(initialValue: Value | (() => Value)): SharedValue<Value> {
  const React = getReact();
  const ref = React.useRef<SharedValue<Value> | null>(null);
  if (ref.current === null) {
    const initial =
      typeof initialValue === 'function' ? (initialValue as () => Value)() : initialValue;
    ref.current = makeMutable(initial);
  }
  React.useEffect(() => {
    const sv = ref.current;
    return () => {
      if (sv !== null) {
        silentStopAnimation(sv as unknown as Parameters<typeof silentStopAnimation>[0]);
      }
    };
  }, []);
  return ref.current;
}

/** Read-only shared value derived from other shared values. */
export function useDerivedValue<Value>(
  updater: () => Value,
  dependencies?: DependencyList
): SharedValue<Value> & { readonly __derivedValue: true } {
  const React = getReact();
  const valueRef = React.useRef<SharedValue<Value> | null>(null);
  if (valueRef.current === null) {
    valueRef.current = makeMutable(updater());
  }
  const value = valueRef.current;

  React.useEffect(() => {
    const worklets = !IS_JEST ? getNativeWorkletsBridge() : null;
    if (
      !IS_JEST &&
      '__workletHash' in updater &&
      worklets !== null &&
      typeof worklets.runOnUISync === 'function' &&
      typeof worklets.scheduleOnUI === 'function' &&
      ensureUiReanimatedEngine()
    ) {
      const uiMapperId = worklets.runOnUISync(
        uiStartDerivedMapper,
        updater as unknown as () => unknown,
        value as unknown as { value: unknown }
      );
      return () => {
        if (uiMapperId > 0) {
          worklets.scheduleOnUI?.(uiStopMapper, uiMapperId);
        }
      };
    }
    const mapperId = startMapper(() => {
      value.value = updater();
    });
    return () => {
      stopMapper(mapperId);
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [value, useWorkletDepsVersion(dependencies, updater)]);

  return value as SharedValue<Value> & { readonly __derivedValue: true };
}

/** Reacts to changes of a value derived from shared values. */
export function useAnimatedReaction<PreparedResult>(
  prepare: () => PreparedResult,
  react: (prepared: PreparedResult, previous: PreparedResult | null) => void,
  dependencies?: DependencyList
): void {
  const React = getReact();
  const previousRef = React.useRef<PreparedResult | null>(null);
  React.useEffect(() => {
    const worklets = !IS_JEST ? getNativeWorkletsBridge() : null;
    if (
      !IS_JEST &&
      '__workletHash' in prepare &&
      '__workletHash' in react &&
      worklets !== null &&
      typeof worklets.runOnUISync === 'function' &&
      typeof worklets.scheduleOnUI === 'function' &&
      ensureUiReanimatedEngine()
    ) {
      const uiMapperId = worklets.runOnUISync(
        uiStartReactionMapper,
        prepare as unknown as () => unknown,
        react as unknown as (next: unknown, prev: unknown) => void
      );
      return () => {
        if (uiMapperId > 0) {
          worklets.scheduleOnUI?.(uiStopMapper, uiMapperId);
        }
      };
    }
    const mapperId = startMapper(() => {
      const prepared = prepare();
      const previous = previousRef.current;
      if (previous !== null && Object.is(previous, prepared)) {
        return;
      }
      previousRef.current = prepared;
      react(prepared, previous);
    });
    return () => {
      stopMapper(mapperId);
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [useWorkletDepsVersion(dependencies, prepare, react)]);
}

export type AnimatedRefObserver = (tag: number | null) => (() => void) | undefined;

export interface AnimatedRef<TRef extends HostInstanceLike = HostInstanceLike> {
  (ref?: unknown): number | null;
  current: TRef | null;
  observe(observer: AnimatedRefObserver): () => void;
  getTag(): number | null;
}

/** A ref whose `.current` can be read from worklets. */
export function useAnimatedRef<TRef extends HostInstanceLike>(): AnimatedRef<TRef> {
  const React = getReact();
  const ref = React.useRef<AnimatedRef<TRef> | null>(null);
  if (ref.current === null) {
    ref.current = createAnimatedRef<TRef>();
  }
  return ref.current;
}

let animatedRefSerializableRegistered = false;
let nextScrollHandlerId = 1;

interface WorkletsBridgeApi {
  WorkletsModule?: unknown;
  createSynchronizable?: <T>(initial: T) => {
    getBlocking: () => T;
    setBlocking: (next: T) => void;
  };
  registerCustomSerializable?: (data: {
    name?: string;
    determine: (value: object) => boolean;
    pack: (value: object) => unknown;
    unpack: (value: unknown) => object;
  }) => void;
  scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
  runOnUIAsync?: <Args extends unknown[], R = unknown>(
    fn: (...args: Args) => R,
    ...args: Args
  ) => Promise<R>;
  runOnUISync?: <Args extends unknown[], R = unknown>(
    fn: (...args: Args) => R,
    ...args: Args
  ) => R;
}

function getNativeWorkletsBridge(): WorkletsBridgeApi | null {
  const worklets = tryRequire<WorkletsBridgeApi>('react-native-worklets');
  if (worklets === null) {
    return null;
  }
  void worklets.WorkletsModule;
  const g = globalThis as unknown as { __workletsModuleProxy?: unknown };
  if (g.__workletsModuleProxy === undefined) {
    return null;
  }
  return worklets;
}

function ensureAnimatedRefSerializable(): WorkletsBridgeApi | null {
  const worklets = getNativeWorkletsBridge();
  if (worklets === null || typeof worklets.createSynchronizable !== 'function') {
    return null;
  }
  if (!animatedRefSerializableRegistered && typeof worklets.registerCustomSerializable === 'function') {
    animatedRefSerializableRegistered = true;
    worklets.registerCustomSerializable({
      name: 'reanimated.animatedRef',
      determine: (value: object): boolean => {
        'worklet';
        return (
          value !== null &&
          (typeof value === 'function' || typeof value === 'object') &&
          '_isReanimatedAnimatedRef' in value &&
          '__tagSync' in value
        );
      },
      pack: (value: object): unknown => {
        'worklet';
        return (value as { __tagSync: unknown }).__tagSync;
      },
      unpack: (packed: unknown): object => {
        'worklet';
        const sync = packed as { getBlocking: () => number | null };
        const fn = (): number | null => sync.getBlocking();
        (fn as unknown as { getTag: () => number | null }).getTag = (): number | null =>
          sync.getBlocking();
        Object.defineProperty(fn, 'value', {
          get: (): number | null => sync.getBlocking(),
          enumerable: true,
          configurable: true,
        });
        return fn;
      },
    });
  }
  return worklets;
}

/** Creates an animated ref outside of a component (also used by tests). */
export function createAnimatedRef<TRef extends HostInstanceLike>(): AnimatedRef<TRef> {
  const observers = new Set<AnimatedRefObserver>();
  const cleanups = new Map<AnimatedRefObserver, () => void>();
  const state: { current: TRef | null } = { current: null };
  const worklets = ensureAnimatedRefSerializable();
  const tagSync =
    worklets?.createSynchronizable !== undefined
      ? worklets.createSynchronizable<number | null>(null)
      : null;

  const resolveTag = (instance: unknown): number | null => {
    const direct = viewTagOf(instance);
    if (direct !== null) {
      return direct;
    }
    if (instance === null || instance === undefined) {
      return null;
    }
    const found = findNodeHandle(instance as never);
    return typeof found === 'number' && Number.isFinite(found) ? found : null;
  };

  let lastObservedTag: number | null = null;
  let pendingDetach = false;

  const runCleanups = (): void => {
    for (const cleanup of cleanups.values()) {
      cleanup();
    }
    cleanups.clear();
  };

  const notifyAttach = (tag: number): void => {
    runCleanups();
    lastObservedTag = tag;
    for (const observer of Array.from(observers)) {
      const cleanup = observer(tag);
      if (typeof cleanup === 'function') {
        cleanups.set(observer, cleanup);
      }
    }
  };

  const animatedRef = (function (this: unknown, ...args: unknown[]): number | null {
    if (args.length === 0) {
      return resolveTag(state.current);
    }
    const nextRef = (args[0] ?? null) as TRef | null;
    state.current = nextRef;
    const nextTag = resolveTag(nextRef);
    if (tagSync !== null) {
      tagSync.setBlocking(nextTag);
    }
    if (nextTag === null) {
      if (lastObservedTag !== null && !pendingDetach) {
        pendingDetach = true;
        Promise.resolve().then(() => {
          pendingDetach = false;
          if (resolveTag(state.current) === null && lastObservedTag !== null) {
            lastObservedTag = null;
            runCleanups();
          }
        });
      }
      return null;
    }
    pendingDetach = false;
    if (nextTag !== lastObservedTag) {
      notifyAttach(nextTag);
    }
    return nextTag;
  }) as unknown as AnimatedRef<TRef>;

  Object.defineProperty(animatedRef, 'current', {
    get: () => state.current,
    set: (next: TRef | null) => {
      state.current = next;
    },
    enumerable: true,
    configurable: true,
  });
  animatedRef.observe = (observer: AnimatedRefObserver): (() => void) => {
    observers.add(observer);
    const currentTag = resolveTag(state.current);
    if (currentTag !== null) {
      lastObservedTag = currentTag;
      const cleanup = observer(currentTag);
      if (typeof cleanup === 'function') {
        cleanups.set(observer, cleanup);
      }
    }
    return () => {
      observers.delete(observer);
      const stored = cleanups.get(observer);
      if (stored !== undefined) {
        stored();
        cleanups.delete(observer);
      }
    };
  };
  animatedRef.getTag = (): number | null => resolveTag(state.current);
  if (tagSync !== null) {
    Object.defineProperty(animatedRef, '_isReanimatedAnimatedRef', {
      value: true,
      enumerable: false,
      configurable: true,
    });
    Object.defineProperty(animatedRef, '__tagSync', {
      value: tagSync,
      enumerable: false,
      configurable: true,
    });
  }
  return animatedRef;
}

export type ScrollHandlerProcessed = (event: {
  nativeEvent: Record<string, unknown>;
  [key: string]: unknown;
}) => void;

export type ScrollHandler<Context extends Record<string, unknown>> = (
  event: Record<string, unknown>,
  context: Context
) => void;

export interface ScrollHandlers<Context extends Record<string, unknown>> {
  onScroll?: ScrollHandler<Context>;
  onBeginDrag?: ScrollHandler<Context>;
  onEndDrag?: ScrollHandler<Context>;
  onMomentumBegin?: ScrollHandler<Context>;
  onMomentumEnd?: ScrollHandler<Context>;
}

function normalizeScrollEvent(event: Record<string, unknown>): Record<string, unknown> {
  const nativeEvent = (event.nativeEvent ?? event) as Record<string, unknown>;
  return {
    eventName: 'onScroll',
    ...nativeEvent,
  };
}

function ensureUiScrollDispatcher(): void {
  'worklet';
  const g = globalThis as unknown as {
    __reanimatedDispatchScrollEvent?: (viewTag: number, x: number, y: number) => void;
  };
  if (g.__reanimatedDispatchScrollEvent !== undefined) {
    return;
  }
  g.__reanimatedDispatchScrollEvent = (viewTag: number, x: number, y: number): void => {
    const uiGlobal = globalThis as unknown as {
      __reanimatedScrollHandlers?: Record<
        number,
        {
          cb: (event: Record<string, unknown>, ctx: Record<string, unknown>) => void;
          ctx: Record<string, unknown>;
        }
      >;
      __reanimatedScrollStyleUpdaters?: Record<number, () => unknown>;
    };
    const map = uiGlobal.__reanimatedScrollHandlers;
    if (map === undefined) {
      return;
    }
    const event: Record<string, unknown> = {
      eventName: 'onScroll',
      contentOffset: { x, y },
      target: viewTag,
    };
    const keys = Object.keys(map);
    for (let i = 0; i < keys.length; i += 1) {
      const entry = map[Number(keys[i])];
      if (entry !== undefined && typeof entry.cb === 'function') {
        entry.cb(event, entry.ctx);
      }
    }
    const styleMap = uiGlobal.__reanimatedScrollStyleUpdaters;
    if (styleMap !== undefined) {
      const sKeys = Object.keys(styleMap);
      for (let j = 0; j < sKeys.length; j += 1) {
        const sFn = styleMap[Number(sKeys[j])];
        if (typeof sFn === 'function') {
          sFn();
        }
      }
    }
  };
}

/** Lets you run callbacks on ScrollView events. */
export function useAnimatedScrollHandler<Context extends Record<string, unknown>>(
  handlers: ScrollHandler<Context> | ScrollHandlers<Context>,
  dependencies?: DependencyList
): ScrollHandlerProcessed {
  const React = getReact();
  const processedRef = React.useRef<ScrollHandlerProcessed | null>(null);
  const contextRef = React.useRef<Record<string, unknown>>({});
  const handlersRef = React.useRef<ScrollHandlers<Context>>({});
  handlersRef.current = typeof handlers === 'function' ? { onScroll: handlers } : handlers;
  void dependencies;

  const computeClosureKey = (): string => {
    const parts: string[] = [dependenciesKey(dependencies)];
    if (dependencies === undefined) {
      const map = handlersRef.current as Record<string, unknown>;
      for (const k of Object.keys(map)) {
        const fn = map[k] as { __closure?: Record<string, unknown> } | undefined;
        const closure = fn?.__closure;
        if (closure !== undefined && closure !== null && typeof closure === 'object') {
          for (const ck of Object.keys(closure)) {
            const v = closure[ck];
            parts.push(
              `${k}.${ck}=${typeof v === 'object' && v !== null ? 'obj' : String(v)}`
            );
          }
        }
      }
    }
    return parts.join('|');
  };
  const depsKey = computeClosureKey();
  const lastDepsRef = React.useRef<string>(depsKey);
  if (processedRef.current === null || lastDepsRef.current !== depsKey) {
    lastDepsRef.current = depsKey;
    const scrollProcessed: ScrollHandlerProcessed = (event: {
      nativeEvent: Record<string, unknown>;
    }): void => {
      const normalized = normalizeScrollEvent(event as Record<string, unknown>);
      const name = String(normalized.eventName ?? 'onScroll');
      const handler = handlersRef.current[name as keyof ScrollHandlers<Context>];
      if (typeof handler === 'function') {
        handler(normalized, contextRef.current as Context);
      }
    };
    const scrollEventHandler = new WorkletEventHandler<Record<string, unknown>>(
      (event) => {
        const normalized = normalizeScrollEvent(event);
        const name = String(normalized.eventName ?? 'onScroll');
        const handler = handlersRef.current[name as keyof ScrollHandlers<Context>];
        if (typeof handler === 'function') {
          handler(normalized, contextRef.current as Context);
        }
      },
      ['onScroll', 'onScrollBeginDrag', 'onScrollEndDrag', 'onMomentumScrollBegin', 'onMomentumScrollEnd']
    );
    Object.defineProperty(scrollProcessed, 'workletEventHandler', {
      value: scrollEventHandler,
      enumerable: false,
      configurable: true,
    });
    processedRef.current = scrollProcessed;
  }

  const handlerIdRef = React.useRef<number>(-1);
  if (handlerIdRef.current < 0) {
    handlerIdRef.current = nextScrollHandlerId;
    nextScrollHandlerId += 1;
  }
  const handlerId = handlerIdRef.current;

  React.useEffect(() => {
    const worklets = getNativeWorkletsBridge();
    const onScrollWorklet = handlersRef.current.onScroll;
    if (
      worklets === null ||
      typeof worklets.scheduleOnUI !== 'function' ||
      typeof onScrollWorklet !== 'function'
    ) {
      return undefined;
    }
    worklets.scheduleOnUI(ensureUiScrollDispatcher);
    worklets.scheduleOnUI(
      (id: number, cb: (event: Record<string, unknown>, ctx: Record<string, unknown>) => void) => {
        'worklet';
        const g = globalThis as unknown as {
          __reanimatedScrollHandlers?: Record<
            number,
            {
              cb: (event: Record<string, unknown>, ctx: Record<string, unknown>) => void;
              ctx: Record<string, unknown>;
            }
          >;
        };
        if (g.__reanimatedScrollHandlers === undefined) {
          g.__reanimatedScrollHandlers = {};
        }
        g.__reanimatedScrollHandlers[id] = { cb, ctx: {} };
      },
      handlerId,
      onScrollWorklet as (event: Record<string, unknown>, ctx: Record<string, unknown>) => void
    );
    return () => {
      handlersRef.current = {};
      processedRef.current = null;
      const cleanupWorklets = getNativeWorkletsBridge();
      const deleteOnUi = (id: number): void => {
        'worklet';
        const g = globalThis as unknown as {
          __reanimatedScrollHandlers?: Record<number, unknown>;
        };
        if (g.__reanimatedScrollHandlers !== undefined) {
          g.__reanimatedScrollHandlers[id] = undefined;
          delete g.__reanimatedScrollHandlers[id];
          if (Object.keys(g.__reanimatedScrollHandlers).length === 0) {
            g.__reanimatedScrollHandlers = {};
          }
        }
      };
      if (cleanupWorklets !== null && typeof cleanupWorklets.runOnUISync === 'function') {
        cleanupWorklets.runOnUISync(deleteOnUi, handlerId);
      } else if (cleanupWorklets !== null && typeof cleanupWorklets.scheduleOnUI === 'function') {
        cleanupWorklets.scheduleOnUI(deleteOnUi, handlerId);
      }
    };
  }, [handlerId, dependenciesKey(dependencies)]);

  return processedRef.current;
}

/** Runs `callback` on every frame. */
export function useFrameCallback(
  callback: (frameInfo: FrameInfo) => void,
  autostart = true
): { setActive: (isActive: boolean) => void; isActive: boolean; callbackId: number } {
  const React = getReact();
  const idRef = React.useRef<number>(-1);
  if (idRef.current < 0) {
    idRef.current = registerFrameCallback(callback);
    if (!autostart) {
      setFrameCallbackActive(idRef.current, false);
    }
  }
  const callbackId = idRef.current;
  type FrameCallbackHandle = {
    isActive: boolean;
    callbackId: number;
    setActive: (active: boolean) => void;
  };
  const handleRef = React.useRef<FrameCallbackHandle | null>(null);
  if (handleRef.current === null) {
    const handle: FrameCallbackHandle = {
      isActive: autostart,
      callbackId,
      setActive: (active: boolean) => {
        handle.isActive = active;
        setFrameCallbackActive(callbackId, active);
      },
    };
    handleRef.current = handle;
  }

  React.useEffect(() => {
    updateFrameCallback(callbackId, callback);
  }, [callbackId, callback]);

  React.useEffect(() => {
    return () => {
      unregisterFrameCallback(callbackId);
    };
  }, [callbackId]);

  return handleRef.current;
}

/** Shared value with the time elapsed since the first frame. */
export function useTimestamp(isActive = true): SharedValue<number> {
  const React = getReact();
  const timestamp = useSharedValue(0);
  const frameCallback = useFrameCallback((frameInfo: FrameInfo) => {
    timestamp.value = frameInfo.timeSinceFirstFrame;
  }, isActive);
  React.useEffect(() => {
    frameCallback.setActive(isActive);
  }, [frameCallback, isActive]);
  return timestamp;
}

/**
 * Current scroll offset of a scrollable animated ref.
 *
 * The offset is updated by the `onScroll` handler of the animated scroll view the
 * ref is attached to; passing `providedOffset` lets a component own the value.
 */
export function useScrollOffset<TRef extends HostInstanceLike>(
  animatedRef: unknown,
  providedOffset?: SharedValue<number>
): SharedValue<number> {
  const React = getReact();
  const offsetRef = React.useRef<SharedValue<number> | null>(null);
  if (offsetRef.current === null) {
    offsetRef.current = providedOffset ?? makeMutable(0);
  }
  const offset = offsetRef.current;
  React.useEffect(() => {
    const ref = animatedRef as { observe?: (observer: AnimatedRefObserver) => () => void } | null;
    if (ref === null || ref === undefined || typeof ref.observe !== 'function') {
      return;
    }
    return ref.observe(() => undefined);
  }, [animatedRef]);
  return offset;
}

function emptySensorValue(sensorType: SensorType): SensorValueMap[SensorType] {
  if (sensorType === 4) {
    return {
      qw: 0,
      qx: 0,
      qy: 0,
      qz: 0,
      yaw: 0,
      pitch: 0,
      roll: 0,
      interfaceOrientation: InterfaceOrientation.ROTATION_0,
    };
  }
  return { x: 0, y: 0, z: 0, interfaceOrientation: InterfaceOrientation.ROTATION_0 };
}

interface DeviceEventEmitter {
  addListener(event: string, listener: (payload: unknown) => void): { remove(): void };
}

function deviceEventEmitter(): DeviceEventEmitter | null {
  const reactNative = tryRequire<{ DeviceEventEmitter?: DeviceEventEmitter }>('react-native');
  return reactNative?.DeviceEventEmitter ?? null;
}

const BROWSER_SENSOR_NAMES: Record<number, string> = {
  1: 'Accelerometer',
  2: 'Gyroscope',
  3: 'GravitySensor',
  4: 'AbsoluteOrientationSensor',
  5: 'LinearAccelerationSensor',
};

interface BrowserSensorInstance {
  x?: number;
  y?: number;
  z?: number;
  quaternion?: [number, number, number, number];
  addEventListener(type: string, listener: () => void): void;
  start(): void;
  stop(): void;
}

type BrowserSensorCtor = new (config?: { frequency?: number; referenceFrame?: string }) => BrowserSensorInstance;

/** Device sensor value as a shared value. */
export function useAnimatedSensor<T extends SensorType>(
  sensorType: T,
  userConfig?: Partial<SensorConfig>
): AnimatedSensor<SensorValueMap[T]> {
  const React = getReact();
  const config: SensorConfig = {
    interval: userConfig?.interval ?? 'auto',
    adjustToInterfaceOrientation: userConfig?.adjustToInterfaceOrientation ?? true,
    iosReferenceFrame: userConfig?.iosReferenceFrame ?? IOSReferenceFrame.Auto,
  };
  const sensorRef = React.useRef<SharedValue<SensorValueMap[T]> | null>(null);
  if (sensorRef.current === null) {
    sensorRef.current = makeMutable(emptySensorValue(sensorType) as SensorValueMap[T]);
  }
  const sensor = sensorRef.current;
  const cleanupRef = React.useRef<(() => void) | null>(null);
  const [isAvailable, setIsAvailable] = React.useState(false);

  const intervalVal = config.interval;

  React.useEffect(() => {
    // 1. Browser Generic Sensor API (web / jsdom)
    const win = (globalThis as unknown as { window?: Record<string, unknown> }).window;
    const sensorName = BROWSER_SENSOR_NAMES[sensorType as number];
    const BrowserCtor =
      win !== undefined && sensorName !== undefined
        ? (win[sensorName] as BrowserSensorCtor | undefined)
        : undefined;

    if (typeof BrowserCtor === 'function') {
      const sensorConfig: { frequency?: number } = {};
      if (typeof intervalVal === 'number' && intervalVal > 0) {
        sensorConfig.frequency = Math.round(1000 / intervalVal);
      }
      const instance = new BrowserCtor(sensorConfig);
      instance.addEventListener('reading', () => {
        if ((sensorType as number) === 4 && Array.isArray(instance.quaternion)) {
          const [qx, qy, qz, qw] = instance.quaternion;
          sensor.value = {
            qw,
            qx,
            qy,
            qz,
            yaw: 0,
            pitch: 0,
            roll: 0,
            interfaceOrientation: InterfaceOrientation.ROTATION_0,
          } as SensorValueMap[T];
        } else {
          sensor.value = {
            x: instance.x ?? 0,
            y: instance.y ?? 0,
            z: instance.z ?? 0,
            interfaceOrientation: InterfaceOrientation.ROTATION_0,
          } as SensorValueMap[T];
        }
      });
      instance.start();
      setIsAvailable(true);
      cleanupRef.current = () => {
        instance.stop();
      };
      return () => {
        cleanupRef.current?.();
        cleanupRef.current = null;
      };
    }

    // 2. Core native/mock sensor bridge (SSR hydration + native)
    if (isSensorAvailable(sensorType as number)) {
      const intervalMs = typeof intervalVal === 'number' ? intervalVal : -1;
      const sensorId = registerSensor(
        sensorType as number,
        intervalMs,
        config.iosReferenceFrame as number,
        sensor
      );
      setIsAvailable(true);
      cleanupRef.current = () => {
        if (sensorId >= 0) {
          unregisterSensor(sensorId);
        }
      };
      return () => {
        cleanupRef.current?.();
        cleanupRef.current = null;
      };
    }

    // 3. React Native DeviceEventEmitter fallback
    const activeEmitter = deviceEventEmitter();
    if (activeEmitter !== null) {
      const subscription = activeEmitter.addListener(
        `rnnc-sensor-${sensorType}`,
        (payload) => {
          sensor.value = payload as SensorValueMap[T];
        }
      );
      setIsAvailable(true);
      cleanupRef.current = () => subscription.remove();
      return () => {
        cleanupRef.current?.();
        cleanupRef.current = null;
      };
    }

    if (win !== undefined) {
      console.warn('[Reanimated] Sensor is not available.');
    }
    setIsAvailable(false);
    return undefined;
  }, [sensor, sensorType, intervalVal, config.iosReferenceFrame]);

  return {
    sensor,
    unregister: (): void => {
      cleanupRef.current?.();
      cleanupRef.current = null;
    },
    isAvailable,
    config,
  };
}

/** Keyboard height and state as shared values. */
export function useAnimatedKeyboard(options?: AnimatedKeyboardOptions): AnimatedKeyboardInfo {
  const React = getReact();
  const heightRef = React.useRef<SharedValue<number> | null>(null);
  const stateRef = React.useRef<SharedValue<KeyboardState> | null>(null);
  if (heightRef.current === null || stateRef.current === null) {
    heightRef.current = makeMutable<number>(0);
    stateRef.current = makeMutable<KeyboardState>(KeyboardState.UNKNOWN);
  }
  const height = heightRef.current;
  const state = stateRef.current as SharedValue<KeyboardState>;
  void options;

  React.useEffect(() => {
    const keyboard = tryRequire<{
      Keyboard?: {
        addListener(event: string, listener: (payload: unknown) => void): { remove(): void };
      };
    }>('react-native')?.Keyboard;
    if (keyboard === undefined) {
      state.value = KeyboardState.CLOSED;
      return;
    }
    const keyboardState = state as SharedValue<KeyboardState>;
    const showSubscription = keyboard.addListener('keyboardDidShow', (payload) => {
      const endCoordinates = (payload as { endCoordinates?: { height?: number } }).endCoordinates;
      height.value = endCoordinates?.height ?? 0;
      keyboardState.value = KeyboardState.OPEN;
    });
    const hideSubscription = keyboard.addListener('keyboardDidHide', () => {
      height.value = 0;
      keyboardState.value = KeyboardState.CLOSED;
    });
    return () => {
      showSubscription.remove();
      hideSubscription.remove();
    };
  }, [height, state]);

  return { height, state };
}

function areDependenciesEqual(next: DependencyList, previous: DependencyList): boolean {
  if (next === undefined || previous === undefined) {
    return next === previous;
  }
  return next.length === previous.length && next.every((value, index) => Object.is(value, previous[index]));
}

/** Tells you whether the event handler dependencies changed. */
export function useHandler<Event extends object, Context extends Record<string, unknown>>(
  handlers: Record<string, ((event: Event, context: Context) => void) | undefined>,
  dependencies?: DependencyList
): { context: Context; doDependenciesDiffer: boolean } {
  const React = getReact();
  const previousRef = React.useRef<{
    dependencies: DependencyList;
    handlers: Record<string, ((event: Event, context: Context) => void) | undefined>;
  } | null>(null);
  const previous = previousRef.current;
  const doDependenciesDiffer =
    previous !== null && !areDependenciesEqual(dependencies, previous.dependencies);
  if (previous === null || doDependenciesDiffer) {
    previousRef.current = { dependencies, handlers };
  }
  const contextRef = React.useRef<Context>({} as Context);
  return { context: contextRef.current, doDependenciesDiffer };
}

/** Registers a handler for named events. */
export function useEvent<Event extends object, Context extends Record<string, unknown>>(
  handler: (event: Event, context?: Context) => void,
  eventNames: readonly string[] = [],
  rebuild = false
): (event: Event, context?: Context) => void {
  const React = getReact();
  const stateRef = React.useRef<{
    eventHandler: WorkletEventHandler<Event>;
    processed: (event: Event, context?: Context) => void;
  } | null>(null);
  const namesKey = eventNames.join(',');
  if (stateRef.current === null) {
    const eventHandler = new WorkletEventHandler<Event>(
      handler as (event: Event) => void,
      [...eventNames]
    );
    const processed = (event: Event, context?: Context): void => {
      handler(event, context);
    };
    Object.defineProperty(processed, 'workletEventHandler', {
      value: eventHandler,
      enumerable: false,
      configurable: true,
    });
    stateRef.current = { eventHandler, processed };
  }
  const state = stateRef.current;
  const prevNamesKeyRef = React.useRef<string>(namesKey);
  React.useEffect(() => {
    if (rebuild || prevNamesKeyRef.current !== namesKey) {
      prevNamesKeyRef.current = namesKey;
      state.eventHandler.updateEventHandler(handler as (event: Event) => void, [...eventNames]);
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [state, namesKey, rebuild]);
  return state.processed;
}

/** Composes several `useEvent` handlers into one. */
export function useComposedEventHandler<Event extends object, Context extends Record<string, unknown>>(
  handlers: ((event: Event, context?: Context) => void)[]
): (event: Event, context?: Context) => void {
  const React = getReact();
  const handlersRef = React.useRef(handlers);
  handlersRef.current = handlers;
  const composedRef = React.useRef<((event: Event, context?: Context) => void) | null>(null);
  if (composedRef.current === null) {
    const composed = (event: Event, context?: Context): void => {
      for (const handler of handlersRef.current) {
        if (typeof handler === 'function') {
          handler(event, context);
        }
      }
    };
    const composedEventHandler = new WorkletEventHandler<Event>(
      (event) => {
        for (const handler of handlersRef.current) {
          if (typeof handler === 'function') {
            handler(event);
          }
        }
      },
      []
    );
    Object.defineProperty(composed, 'workletEventHandler', {
      value: composedEventHandler,
      enumerable: false,
      configurable: true,
    });
    composedRef.current = composed;
  }
  return composedRef.current;
}

/** Whether the "reduce motion" accessibility setting is enabled. */
export function useReducedMotion(): boolean {
  const React = getReact();
  const [enabled, setEnabled] = React.useState(ReducedMotionManager.jsValue);
  React.useEffect(() => {
    const listener = (): void => setEnabled(ReducedMotionManager.jsValue);
    ReducedMotionManager.listeners.add(listener);
    return () => {
      ReducedMotionManager.listeners.delete(listener);
    };
  }, [setEnabled]);
  return enabled;
}

/** Registers a host view against an animated style handle. */
export function addDescriptor(handle: AnimatedStyleHandle, descriptor: Descriptor): () => void {
  handle.viewDescriptors.add(descriptor);
  return () => handle.viewDescriptors.remove(descriptor);
}

/** Re-runs a style handle's updater out of band. */
export function forceUpdateStyleHandle(handle: AnimatedStyleHandle): void {
  handle.styleUpdaterContainer.current?.(true);
}
