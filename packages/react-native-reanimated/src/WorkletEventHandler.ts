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

let nextUiEventHandlerId = 1;

function scheduleOnUiForEvent<Args extends unknown[]>(
  fn: (...args: Args) => void,
  ...args: Args
): void {
  const g = globalThis as unknown as { __workletsModuleProxy?: unknown };
  if (g.__workletsModuleProxy === undefined) {
    return;
  }
  try {
    // eslint-disable-next-line @typescript-eslint/no-require-imports
    const worklets = require('react-native-worklets') as {
      scheduleOnUI?: (worklet: (...a: Args) => void, ...a: Args) => void;
    };
    if (typeof worklets.scheduleOnUI === 'function') {
      worklets.scheduleOnUI(fn, ...args);
    }
  } catch {
    // Non-native / Jest environment.
  }
}

function uiRegisterEventHandler(
  handlerId: number,
  viewTag: number,
  eventNames: string[],
  worklet: (event: Record<string, unknown>) => void
): void {
  'worklet';
  const g = globalThis as unknown as {
    __reanimatedEventHandlers?: Record<
      number,
      { viewTag: number; eventNames: string[]; worklet: (event: Record<string, unknown>) => void }
    >;
    __reanimatedDispatchEvent?: (viewTag: number, eventName: string, payloadJson: string) => void;
    __reanimatedUi?: { runInBatch?: (fn: () => void) => void };
  };
  if (g.__reanimatedEventHandlers === undefined) {
    g.__reanimatedEventHandlers = {};
  }
  g.__reanimatedEventHandlers[handlerId] = { viewTag, eventNames, worklet };
  if (typeof g.__reanimatedDispatchEvent !== 'function') {
    g.__reanimatedDispatchEvent = (
      targetTag: number,
      rawEventName: string,
      payloadJson: string
    ): void => {
      const map = g.__reanimatedEventHandlers;
      if (map === undefined) {
        return;
      }
      let payload: Record<string, unknown> = {};
      if (payloadJson && payloadJson.length > 0) {
        try {
          const parsed = JSON.parse(payloadJson) as unknown;
          if (parsed !== null && typeof parsed === 'object') {
            payload = parsed as Record<string, unknown>;
          }
        } catch {
          payload = {};
        }
      }
      const normalizedName =
        rawEventName.startsWith('top') && rawEventName.length > 3
          ? 'on' + rawEventName.slice(3)
          : rawEventName;
      payload.eventName = normalizedName;
      const runDispatch = (): void => {
        const keys = Object.keys(map);
        let matchedTag = false;
        for (let i = 0; i < keys.length; i += 1) {
          const entry = map[Number(keys[i])];
          if (entry === undefined || entry.viewTag !== targetTag) {
            continue;
          }
          if (
            entry.eventNames.length === 0 ||
            entry.eventNames.indexOf(normalizedName) !== -1 ||
            entry.eventNames.indexOf(rawEventName) !== -1
          ) {
            matchedTag = true;
            try {
              entry.worklet(payload);
            } catch (err) {
              console.log('[reanimated-ui-event-err]', String(err));
            }
          }
        }
        // RNGH gesture events carry `handlerTag` and filter inside the gesture callback;
        // fall back to matching eventName if the native event's viewTag differs from Wrap's tag.
        if (
          !matchedTag &&
          (normalizedName === 'onGestureHandlerEvent' ||
            normalizedName === 'onGestureHandlerStateChange' ||
            normalizedName === 'onGestureHandlerTouchEvent')
        ) {
          for (let i = 0; i < keys.length; i += 1) {
            const entry = map[Number(keys[i])];
            if (entry === undefined) {
              continue;
            }
            if (
              entry.eventNames.indexOf(normalizedName) !== -1 ||
              entry.eventNames.indexOf(rawEventName) !== -1
            ) {
              try {
                entry.worklet(payload);
              } catch (err) {
                console.log('[reanimated-ui-event-err]', String(err));
              }
            }
          }
        }
      };
      if (g.__reanimatedUi !== undefined && typeof g.__reanimatedUi.runInBatch === 'function') {
        g.__reanimatedUi.runInBatch(runDispatch);
      } else {
        runDispatch();
      }
    };
  }
}

function uiUnregisterEventHandler(handlerId: number): void {
  'worklet';
  const g = globalThis as unknown as {
    __reanimatedEventHandlers?: Record<number, unknown>;
  };
  if (g.__reanimatedEventHandlers !== undefined) {
    delete g.__reanimatedEventHandlers[handlerId];
  }
}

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

  private readonly uiHandlerId: number;

  private registeredTag = -1;

  constructor(worklet: (event: Event) => void, eventNames: string[] = []) {
    this.worklet = worklet;
    this.eventNames = eventNames.slice(0, MAX_EVENT_NAMES);
    this.listeners = {};
    this.uiHandlerId = nextUiEventHandlerId;
    nextUiEventHandlerId += 1;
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
    if (
      this.registeredTag >= 0 &&
      typeof this.worklet === 'function' &&
      '__workletHash' in this.worklet
    ) {
      scheduleOnUiForEvent(
        uiRegisterEventHandler,
        this.uiHandlerId,
        this.registeredTag,
        this.eventNames.slice(),
        this.worklet as unknown as (event: Record<string, unknown>) => void
      );
    }
  }

  registerForEvents(viewTag: number, fallbackEventName?: string): void {
    this.registeredTag = viewTag;
    const handler = this as unknown as TaggedEventHandler;
    const names =
      this.eventNames.length > 0
        ? this.eventNames
        : fallbackEventName !== undefined
          ? [fallbackEventName]
          : [];
    for (const eventName of names) {
      registerHandler(viewTag, eventName, handler);
    }
    if (typeof this.worklet === 'function' && '__workletHash' in this.worklet) {
      scheduleOnUiForEvent(
        uiRegisterEventHandler,
        this.uiHandlerId,
        viewTag,
        names.slice(),
        this.worklet as unknown as (event: Record<string, unknown>) => void
      );
    }
  }

  unregisterFromEvents(viewTag: number): void {
    unregisterHandler(viewTag, this as unknown as TaggedEventHandler);
    if (this.registeredTag === viewTag) {
      this.registeredTag = -1;
    }
    scheduleOnUiForEvent(uiUnregisterEventHandler, this.uiHandlerId);
  }
}
