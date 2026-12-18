/**
 * Frame callback registry (`useFrameCallback`).
 *
 * Callbacks run on the JS frame loop; `timeSinceFirstFrame` is measured from the
 * first frame the callback observed, which is the documented contract.
 */
import { addFrameTask, removeFrameTask } from './internal/frameLoop';
import { monotonicNow } from './internal/runtime';

export type FrameInfo = {
  timestamp: number;
  timeSincePreviousFrame: number | null;
  timeSinceFirstFrame: number;
};

export type CallbackDetails = {
  callback: (frameInfo: FrameInfo) => void;
  startTime: number | null;
};

const MAX_FRAME_CALLBACKS = 1024;

interface RegisteredCallback extends CallbackDetails {
  taskId: number;
  lastTimestamp: number | null;
}

const registry = new Map<number, RegisteredCallback>();

let nextCallId = 1;

function runCallback(id: number, timestamp: number): boolean {
  const entry = registry.get(id);
  if (entry === undefined) {
    return false;
  }
  if (entry.startTime === null) {
    entry.startTime = timestamp;
  }
  const frameInfo: FrameInfo = {
    timestamp,
    timeSincePreviousFrame:
      entry.lastTimestamp === null ? null : Math.max(0, timestamp - entry.lastTimestamp),
    timeSinceFirstFrame: Math.max(0, timestamp - entry.startTime),
  };
  entry.lastTimestamp = timestamp;
  entry.callback(frameInfo);
  return true;
}

/** Registers a frame callback and returns its id. */
export function registerFrameCallback(callback: (frameInfo: FrameInfo) => void): number {
  if (registry.size >= MAX_FRAME_CALLBACKS) {
    throw new Error(
      `[react-native-reanimated] cannot register more than ${MAX_FRAME_CALLBACKS} frame callbacks`
    );
  }
  const id = nextCallId;
  nextCallId += 1;
  const entry: RegisteredCallback = {
    callback,
    startTime: null,
    lastTimestamp: null,
    taskId: -1,
  };
  registry.set(id, entry);
  entry.taskId = addFrameTask((timestamp) => runCallback(id, timestamp));
  return id;
}

/** Replaces the callback of an existing frame callback. */
export function updateFrameCallback(id: number, callback: (frameInfo: FrameInfo) => void): void {
  const entry = registry.get(id);
  if (entry !== undefined) {
    entry.callback = callback;
  }
}

/** Starts or stops a frame callback without unregistering it. */
export function setFrameCallbackActive(id: number, active: boolean): void {
  const entry = registry.get(id);
  if (entry === undefined) {
    return;
  }
  if (active) {
    if (entry.taskId < 0) {
      entry.taskId = addFrameTask((timestamp) => runCallback(id, timestamp));
    }
    return;
  }
  if (entry.taskId >= 0) {
    removeFrameTask(entry.taskId);
    entry.taskId = -1;
  }
}

/** Unregisters a frame callback. */
export function unregisterFrameCallback(id: number): void {
  const entry = registry.get(id);
  if (entry === undefined) {
    return;
  }
  if (entry.taskId >= 0) {
    removeFrameTask(entry.taskId);
  }
  registry.delete(id);
}

/** Number of registered callbacks (diagnostics and tests). */
export function frameCallbackCount(): number {
  return registry.size;
}

/** Runs every active callback once with `timestamp` (Jest utilities). */
export function runFrameCallbacks(timestamp: number = monotonicNow()): void {
  for (const [id, entry] of Array.from(registry.entries())) {
    if (entry.taskId < 0) {
      continue;
    }
    runCallback(id, timestamp);
  }
}
