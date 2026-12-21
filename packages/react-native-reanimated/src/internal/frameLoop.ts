/**
 * JS-runtime frame loop for Jest, web, and non-native environments.
 *
 * On native Android/iOS, animations and mappers execute wholly on the UI Hermes
 * runtime via `internal/uiEngine.ts` (driven directly by UI Choreographer vsync).
 */
import { monotonicNow, scheduleFrame } from './runtime';
import { setFrameBatching } from '../mappers';

export type FrameTask = (timestamp: number) => boolean;

interface TaskEntry {
  readonly id: number;
  readonly task: FrameTask;
}

let nextTaskId = 1;
let running = false;
let handle: { cancel: () => void } | null = null;
let lastSetTimeout: unknown = null;
const tasks = new Map<number, TaskEntry>();

function tick(timestamp: number): void {
  running = false;
  handle = null;
  const finished: number[] = [];
  setFrameBatching(true);
  try {
    for (const entry of Array.from(tasks.values())) {
      let keepRunning = false;
      try {
        keepRunning = entry.task(timestamp);
      } catch (error) {
        keepRunning = false;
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
  } finally {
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

/** Number of currently active JS frame tasks. */
export function pendingFrameTasks(): number {
  return tasks.size;
}

/** Runs one JS frame synchronously (used by Jest test utilities). */
export function runFrame(timestamp?: number): void {
  tick(timestamp ?? monotonicNow());
}
