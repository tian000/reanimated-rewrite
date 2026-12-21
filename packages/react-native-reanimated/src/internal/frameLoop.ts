/**
 * The single JS frame loop that drives animations, frame callbacks and mapper
 * flushes.
 *
 * React Native's UI thread drives native animation on device; in the JS-only
 * runtime (Jest, web, Node, and the rewrite's deterministic harness) the same
 * timeline is produced here from `requestAnimationFrame` with a timer fallback.
 */
import { IS_JEST, monotonicNow, scheduleFrame, tryRequire } from './runtime';
import { setFrameBatching } from '../mappers';

interface WorkletsLoopApi {
  WorkletsModule?: unknown;
  scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
}

function uiRequestAnimationTick(deliver: (ts: number, isMocked: boolean) => void): void {
  'worklet';
  const g = globalThis as unknown as {
    __nativeRequestAnimationFrame?: (cb: (ts: number) => void) => number;
    requestAnimationFrame?: (cb: (ts: number) => void) => number;
    _getAnimationTimestamp?: () => number;
    originalGetAnimationTimestamp?: unknown;
    __workletsModuleProxy?: {
      scheduleOnRNDirect?: (fn: unknown, a0: unknown, a1: unknown) => void;
    };
  };
  const raf =
    typeof g.__nativeRequestAnimationFrame === 'function'
      ? g.__nativeRequestAnimationFrame
      : g.requestAnimationFrame;
  if (typeof raf === 'function') {
    raf((ts: number) => {
      const effectiveTs =
        typeof g._getAnimationTimestamp === 'function' ? g._getAnimationTimestamp() : ts;
      const isMocked = g.originalGetAnimationTimestamp !== undefined;
      if (
        g.__workletsModuleProxy !== undefined &&
        typeof g.__workletsModuleProxy.scheduleOnRNDirect === 'function'
      ) {
        g.__workletsModuleProxy.scheduleOnRNDirect(deliver, effectiveTs, isMocked);
      }
    });
  }
}

let mockedTimerActive = false;

export function isMockedAnimationTimer(): boolean {
  return mockedTimerActive;
}

function onNativeUiTick(ts: number, isMocked?: boolean): void {
  mockedTimerActive = Boolean(isMocked);
  tick(ts);
}

export type FrameTask = (timestamp: number) => boolean;

interface TaskEntry {
  readonly id: number;
  readonly task: FrameTask;
}

let nextTaskId = 1;
let running = false;
let handle: { cancel: () => void } | null = null;
let lastSetTimeout: unknown = null;
let activeTickTimestamp: number | null = null;
const tasks = new Map<number, TaskEntry>();
const afterTickCallbacks: Array<() => void> = [];

export function getActiveTickTimestamp(): number | null {
  return activeTickTimestamp;
}

export function enqueueAfterTick(callback: () => void): void {
  if (activeTickTimestamp !== null) {
    afterTickCallbacks.push(callback);
  } else {
    callback();
  }
}

function tick(timestamp: number): void {
  running = false;
  handle = null;
  const finished: number[] = [];
  activeTickTimestamp = timestamp;
  setFrameBatching(true);
  try {
    for (const entry of Array.from(tasks.values())) {
      let keepRunning = false;
      try {
        keepRunning = entry.task(timestamp);
      } catch (error) {
        keepRunning = false;
        // A throwing task must not stall the whole loop.
        const env = (globalThis as { process?: { env?: Record<string, string | undefined> } })
          .process?.env;
        if (env?.NODE_ENV !== 'production') {
          console.error(error);
        }
      }
      if (!keepRunning) {
        finished.push(entry.id);
      }
    }
    for (const id of finished) {
      tasks.delete(id);
    }
    while (afterTickCallbacks.length > 0) {
      const cb = afterTickCallbacks.shift()!;
      cb();
    }
  } finally {
    afterTickCallbacks.length = 0;
    activeTickTimestamp = null;
    setFrameBatching(false);
  }
  ensureLoop();
}

function ensureLoop(): void {
  if (tasks.size === 0) {
    return;
  }
  const currentSetTimeout = globalThis.setTimeout;
  if (running && lastSetTimeout !== currentSetTimeout) {
    running = false;
    handle = null;
  }
  if (running) {
    return;
  }
  running = true;
  lastSetTimeout = currentSetTimeout;
  if (!IS_JEST) {
    const worklets = tryRequire<WorkletsLoopApi>('react-native-worklets');
    if (worklets !== null) {
      void worklets.WorkletsModule;
      const g = globalThis as unknown as { __workletsModuleProxy?: unknown };
      if (g.__workletsModuleProxy !== undefined && typeof worklets.scheduleOnUI === 'function') {
        worklets.scheduleOnUI(uiRequestAnimationTick, onNativeUiTick);
        handle = { cancel: () => {} };
        return;
      }
    }
  }
  const timestamp = monotonicNow();
  handle = scheduleFrame((next) => tick(next > 0 ? next : timestamp));
}

/** Registers a per-frame task. The task returns `false` to unregister itself. */
export function addFrameTask(task: FrameTask): number {
  const id = nextTaskId;
  nextTaskId += 1;
  tasks.set(id, { id, task });
  ensureLoop();
  return id;
}

/** Unregisters a per-frame task by id. */
export function removeFrameTask(id: number): void {
  tasks.delete(id);
  if (tasks.size === 0 && handle !== null) {
    handle.cancel();
    handle = null;
    running = false;
  }
}

/** Runs one frame synchronously; used by Jest utilities and the DST harness. */
export function runFrame(timestamp: number = monotonicNow()): void {
  tick(timestamp);
}

/** Number of tasks currently registered (diagnostics and tests). */
export function pendingFrameTasks(): number {
  return tasks.size;
}
