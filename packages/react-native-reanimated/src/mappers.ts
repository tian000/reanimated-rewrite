/**
 * Mappers: reactive functions whose inputs are shared values.
 *
 * `useAnimatedStyle`, `useDerivedValue` and `useAnimatedReaction` are all built
 * on this registry. A mapper records the shared values its worklet actually reads, so a write to any of them marks the mapper dirty and schedules a flush
 * on the next microtask (coalescing bursts of writes into one recomputation).
 */
import type { MapperOutputs, MapperRawInputs, SharedValue } from './commonTypes';
import { observeWrites, withRecorder } from './internal/subscribers';
import { ensureUiReanimatedEngine, type UiRuntimeApi } from './internal/uiEngine';
import { logger } from './logger';

interface MapperRecord {
  readonly id: number;
  worklet: (forceUpdate?: boolean) => void;
  inputs: Set<object>;
  outputs: MapperOutputs;
  dirty: boolean;
  disposed: boolean;
}

const MAX_MAPPERS = 4096;

let nextMapperId = 1;
let flushScheduled = false;
let observersAttached = false;

const mappers = new Map<number, MapperRecord>();
const uiBoundMappers = new Set<number>();

function extractMutableIds(inputs: MapperRawInputs): number[] {
  const ids: number[] = [];
  const seen = new Set<number>();
  const visit = (item: unknown): void => {
    if (item === null || item === undefined || typeof item !== 'object') {
      return;
    }
    const maybeId = (item as { __mutableId?: unknown }).__mutableId;
    if (typeof maybeId === 'number' && maybeId > 0) {
      if (!seen.has(maybeId)) {
        seen.add(maybeId);
        ids.push(maybeId);
      }
      return;
    }
    if (Array.isArray(item)) {
      for (let i = 0; i < item.length; i += 1) {
        visit(item[i]);
      }
    }
  };
  visit(inputs);
  return ids;
}

function scheduleUiWorklet(fn: () => void): boolean {
  try {
    // eslint-disable-next-line @typescript-eslint/no-require-imports
    const worklets = require('react-native-worklets') as {
      scheduleOnUI?: (worklet: () => void) => void;
    };
    if (typeof worklets.scheduleOnUI === 'function') {
      worklets.scheduleOnUI(fn);
      return true;
    }
  } catch {
    return false;
  }
  return false;
}

function attachObservers(): void {
  if (observersAttached) {
    return;
  }
  observersAttached = true;
  observeWrites((mutable) => {
    let anyDirty = false;
    for (const mapper of mappers.values()) {
      if (mapper.disposed || !mapper.inputs.has(mutable as object)) {
        continue;
      }
      mapper.dirty = true;
      anyDirty = true;
    }
    if (anyDirty) {
      scheduleFlush();
    }
  });
}

let isFlushing = false;
let batchingWrites = false;
let pendingBatchFlush = false;
let pendingBatchSettling = false;
let batchFlushSettling = false;

/** True while a coalesced end-of-frame flush contains a settling animation step. */
export function isFrameBatchSettling(): boolean {
  return batchFlushSettling;
}

/** Marks the current frame batch as containing a settling/step-boundary write. */
export function markFrameBatchSettling(): void {
  if (batchingWrites) {
    pendingBatchSettling = true;
  }
}

/** Defers mapper flushes while a frame tick steps multiple animations. */
export function setFrameBatching(active: boolean): void {
  batchingWrites = active;
  if (!active && pendingBatchFlush) {
    pendingBatchFlush = false;
    const settling = pendingBatchSettling;
    pendingBatchSettling = false;
    batchFlushSettling = settling;
    try {
      scheduleFlush();
    } finally {
      batchFlushSettling = false;
    }
  } else if (!active) {
    pendingBatchSettling = false;
  }
}

/** Coalesces mapper runs; flushes synchronously when not already inside a flush. */
export function scheduleFlush(): void {
  if (isFlushing) {
    return;
  }
  if (batchingWrites) {
    pendingBatchFlush = true;
    return;
  }
  runDirtyMappers();
}

/** Runs every dirty mapper until quiescent, isolating faults so sibling mappers still run. */
export function runDirtyMappers(): void {
  if (isFlushing) {
    return;
  }
  isFlushing = true;
  let firstError: unknown = null;
  let hasError = false;
  try {
    let passes = 0;
    const MAX_PASSES = 64;
    while (passes < MAX_PASSES) {
      passes += 1;
      let ranAny = false;
      for (const mapper of Array.from(mappers.values())) {
        if (mapper.disposed || !mapper.dirty) {
          continue;
        }
        mapper.dirty = false;
        ranAny = true;
        try {
          mapper.worklet(false);
        } catch (error) {
          if (!hasError) {
            hasError = true;
            firstError = error;
          } else {
            logger.error(
              `[react-native-reanimated] a mapper threw: ${(error as Error)?.message ?? String(error)}`
            );
          }
        }
      }
      if (!ranAny) {
        break;
      }
    }
  } finally {
    isFlushing = false;
    flushScheduled = false;
  }
  if (hasError) {
    throw firstError;
  }
}

function captureInputs(worklet: () => void): Set<object> {
  const inputs = new Set<object>();
  withRecorder((mutable) => {
    inputs.add(mutable as object);
  }, worklet);
  return inputs;
}

/**
 * Registers `worklet` and runs it whenever one of `inputs` changes.
 *
 * When `inputs` is empty the dependencies are captured from a first run, which is what animated style updaters rely on.
 */
export function startMapper(
  worklet: () => void,
  inputs: MapperRawInputs = [],
  outputs: MapperOutputs = []
): number {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __reanimatedUi?: UiRuntimeApi;
  };
  if (g._WORKLET === true && g.__reanimatedUi !== undefined) {
    const depIds: number[] = [];
    for (let i = 0; i < inputs.length; i += 1) {
      const item = inputs[i] as { __mutableId?: unknown } | null | undefined;
      if (item !== null && item !== undefined && typeof item.__mutableId === 'number' && item.__mutableId > 0) {
        depIds.push(item.__mutableId);
      }
    }
    return g.__reanimatedUi.startMapper(worklet, depIds, [], false, null, null, true);
  }
  if (mappers.size + uiBoundMappers.size >= MAX_MAPPERS) {
    throw new Error(`[react-native-reanimated] cannot start more than ${MAX_MAPPERS} mappers`);
  }
  const isWorklet =
    typeof worklet === 'function' &&
    typeof (worklet as unknown as { __workletHash?: unknown }).__workletHash === 'number';
  if (isWorklet && ensureUiReanimatedEngine()) {
    const id = nextMapperId;
    nextMapperId += 1;
    const depIds = extractMutableIds(inputs);
    uiBoundMappers.add(id);
    const scheduled = scheduleUiWorklet(() => {
      'worklet';
      const uiGlobal = globalThis as unknown as {
        __reanimatedUi?: UiRuntimeApi;
        __reanimatedUiTokens?: Record<number, number>;
      };
      if (uiGlobal.__reanimatedUi === undefined) {
        return;
      }
      if (uiGlobal.__reanimatedUiTokens === undefined) {
        uiGlobal.__reanimatedUiTokens = {};
      }
      if (uiGlobal.__reanimatedUiTokens[id] === -1) {
        delete uiGlobal.__reanimatedUiTokens[id];
        return;
      }
      uiGlobal.__reanimatedUiTokens[id] = uiGlobal.__reanimatedUi.startMapper(
        worklet,
        depIds,
        [],
        false,
        null,
        null,
        true
      );
    });
    if (scheduled) {
      return id;
    }
    uiBoundMappers.delete(id);
  }
  attachObservers();
  const id = nextMapperId;
  nextMapperId += 1;
  const watched = new Set<object>();
  for (const input of inputs) {
    if (input !== null && typeof input === 'object') {
      watched.add(input as object);
    }
  }
  const captured = watched.size === 0;
  if (captured) {
    for (const dependency of captureInputs(worklet)) {
      watched.add(dependency);
    }
  }
  const record: MapperRecord = {
    id,
    worklet: worklet as (forceUpdate?: boolean) => void,
    inputs: watched,
    outputs,
    dirty: false,
    disposed: false,
  };
  mappers.set(id, record);
  if (captured) {
    // The dependency capture already ran the worklet once, which produced the
    // mapper's initial value.
    return id;
  }
  try {
    worklet();
  } catch (error) {
    logger.error(
      `[react-native-reanimated] a mapper threw on registration: ${
        (error as Error)?.message ?? String(error)
      }`
    );
  }
  return id;
}

/** Unregisters a mapper. */
export function stopMapper(mapperID: number): void {
  'worklet';
  const g = globalThis as unknown as {
    _WORKLET?: boolean;
    __reanimatedUi?: UiRuntimeApi;
  };
  if (g._WORKLET === true && g.__reanimatedUi !== undefined) {
    g.__reanimatedUi.stopMapper(mapperID);
    return;
  }
  if (uiBoundMappers.delete(mapperID)) {
    scheduleUiWorklet(() => {
      'worklet';
      const uiGlobal = globalThis as unknown as {
        __reanimatedUi?: UiRuntimeApi;
        __reanimatedUiTokens?: Record<number, number>;
      };
      if (uiGlobal.__reanimatedUiTokens === undefined) {
        uiGlobal.__reanimatedUiTokens = {};
      }
      const uiId = uiGlobal.__reanimatedUiTokens[mapperID];
      if (uiId !== undefined && uiId > 0) {
        delete uiGlobal.__reanimatedUiTokens[mapperID];
        uiGlobal.__reanimatedUi?.stopMapper(uiId);
      } else {
        uiGlobal.__reanimatedUiTokens[mapperID] = -1;
      }
    });
    return;
  }
  const record = mappers.get(mapperID);
  if (record === undefined) {
    return;
  }
  record.disposed = true;
  mappers.delete(mapperID);
}

/** Marks a mapper dirty without a write (used by `modify(forceUpdate)`). */
export function markMapperDirty(mapperID: number): void {
  const record = mappers.get(mapperID);
  if (record === undefined) {
    return;
  }
  record.dirty = true;
  scheduleFlush();
}

/** Number of live mappers (diagnostics and tests). */
export function mapperCount(): number {
  return mappers.size;
}

/** Stops every mapper; used when a runtime is torn down. */
export function stopAllMappers(): void {
  for (const record of mappers.values()) {
    record.disposed = true;
  }
  mappers.clear();
}

/** Convenience for hooks: builds the output list of a mapper. */
export function outputsOf(values: SharedValue[]): MapperOutputs {
  return values;
}
