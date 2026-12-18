/**
 * Event handler objects registered for host events.
 *
 * A `WorkletEventHandler` is the value Reanimated passes to native: a stable
 * identity for one or more event names plus the current worklet. Rebuilding the
 * worklet updates the object in place so the native registration survives
 * re-renders.
 */

export interface RegisterableEventHandler<Event extends object> {
  worklet: (event: Event) => void;
  eventNames: string[];
}

const MAX_EVENT_NAMES = 64;

type TaggedEventHandler = RegisterableEventHandler<Record<string, unknown>>;

const handlersByTag = new Map<number, Map<string, Set<TaggedEventHandler>>>();

function registerHandler(tag: number, eventName: string, handler: TaggedEventHandler): void {
  let byEvent = handlersByTag.get(tag);
  if (byEvent === undefined) {
    byEvent = new Map();
    handlersByTag.set(tag, byEvent);
  }
  let handlers = byEvent.get(eventName);
  if (handlers === undefined) {
    handlers = new Set();
    byEvent.set(eventName, handlers);
  }
  handlers.add(handler);
}

function unregisterHandler(tag: number, handler: TaggedEventHandler): void {
  const byEvent = handlersByTag.get(tag);
  if (byEvent === undefined) {
    return;
  }
  for (const handlers of byEvent.values()) {
    handlers.delete(handler);
  }
}

/** Dispatches `event` to every handler registered for `tag`/`eventName`. */
export function dispatchEventToHandlers(
  tag: number,
  eventName: string,
  event: Record<string, unknown>
): boolean {
  const handlers = handlersByTag.get(tag)?.get(eventName);
  if (handlers === undefined || handlers.size === 0) {
    return false;
  }
  for (const handler of Array.from(handlers)) {
    handler.worklet({ eventName, ...event });
  }
  return true;
}

export class WorkletEventHandler<Event extends object> {
  eventNames: string[];

  listeners: Record<string, (event: Event) => void>;

  worklet: (event: Event) => void;

  constructor(worklet: (event: Event) => void, eventNames: string[] = []) {
    this.worklet = worklet;
    this.eventNames = eventNames.slice(0, MAX_EVENT_NAMES);
    this.listeners = {};
  }

  /**
   * Prepares DOM listeners for the web renderer. The native runtime registers on
   * the host view instead, so this is a no-op unless a `document` exists.
   */
  setupWebListeners(): void {
    const documentLike = (globalThis as { document?: Document }).document;
    if (documentLike === undefined) {
      return;
    }
    for (const eventName of this.eventNames) {
      const domEventName = eventName.startsWith('on') ? eventName.slice(2).toLowerCase() : eventName;
      this.listeners[eventName] = (event: Event): void => {
        this.worklet(event);
      };
      void domEventName;
    }
  }

  updateEventHandler(newWorklet: (event: Event) => void, newEvents: string[]): void {
    this.worklet = newWorklet;
    this.eventNames = newEvents.slice(0, MAX_EVENT_NAMES);
  }

  registerForEvents(viewTag: number, _fallbackEventName?: string): void {
    const handler = this as unknown as TaggedEventHandler;
    for (const eventName of this.eventNames) {
      registerHandler(viewTag, eventName, handler);
    }
  }

  unregisterFromEvents(viewTag: number): void {
    unregisterHandler(viewTag, this as unknown as TaggedEventHandler);
  }
}
