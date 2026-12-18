import assert from 'node:assert/strict';
import { test } from 'node:test';

import { makeMutable, isAnimationObject } from '../src/mutables.ts';
import { isSharedValue } from '../src/isSharedValue.ts';
import { mapperCount, runDirtyMappers, startMapper, stopMapper } from '../src/mappers.ts';
import { WorkletEventHandler, dispatchEventToHandlers } from '../src/WorkletEventHandler.ts';
import {
  frameCallbackCount,
  registerFrameCallback,
  runFrameCallbacks,
  setFrameCallbackActive,
  unregisterFrameCallback,
} from '../src/frameCallback.ts';
import {
  dispatchCommand,
  findNodeHandle,
  getRelativeCoords,
  measure,
  scrollTo,
  setNativeProps,
} from '../src/platformFunctions.ts';
import { createAnimatedPropAdapter, nativePropsOf } from '../src/propAdapters.ts';
import { withTiming } from '../src/animations.ts';
import { ReduceMotion } from '../src/commonTypes.ts';

test('isSharedValue recognises mutables only', () => {
  const mutable = makeMutable(1);
  assert.equal(isSharedValue(mutable), true);
  assert.equal(isSharedValue({ value: 1 }), false);
  assert.equal(isSharedValue(null), false);
  assert.equal(isAnimationObject(mutable), false);
  assert.equal(isAnimationObject(withTiming(1, { reduceMotion: ReduceMotion.Never })), true);
});

test('mappers run when their inputs change and stop on demand', () => {
  const source = makeMutable(1);
  const target = makeMutable(0);
  const runs: number[] = [];
  const id = startMapper(() => {
    runs.push(source.value);
    target.value = source.value * 10;
  });
  assert.equal(target.value, 10);
  const countAfterStart = mapperCount();

  source.value = 3;
  runDirtyMappers();
  assert.equal(target.value, 30);

  stopMapper(id);
  assert.ok(mapperCount() < countAfterStart);
  source.value = 4;
  runDirtyMappers();
  assert.equal(target.value, 30);
  assert.deepEqual(runs, [1, 3]);
});

test('explicit mapper inputs are honoured', () => {
  const watched = makeMutable(0);
  const other = makeMutable(0);
  let runs = 0;
  const id = startMapper(
    () => {
      runs += 1;
      void watched.value;
    },
    [watched]
  );
  other.value = 1;
  runDirtyMappers();
  assert.equal(runs, 1);
  watched.value = 1;
  runDirtyMappers();
  assert.equal(runs, 2);
  stopMapper(id);
});

test('worklet event handlers register, update and dispatch', () => {
  const received: unknown[] = [];
  const handler = new WorkletEventHandler<Record<string, unknown>>(
    (event) => received.push(event),
    ['onScroll']
  );
  handler.registerForEvents(7);
  assert.equal(dispatchEventToHandlers(7, 'onScroll', { y: 1 }), true);
  assert.equal(dispatchEventToHandlers(7, 'onOther', { y: 2 }), false);

  handler.updateEventHandler((event) => received.push({ updated: event }), ['onScroll']);
  dispatchEventToHandlers(7, 'onScroll', { y: 3 });
  handler.unregisterFromEvents(7);
  assert.equal(dispatchEventToHandlers(7, 'onScroll', { y: 4 }), false);
  assert.equal(received.length, 2);
  assert.deepEqual(received[0], { eventName: 'onScroll', y: 1 });
});

test('frame callbacks report frame info and can be paused', () => {
  const frames: number[] = [];
  const id = registerFrameCallback((frameInfo) => frames.push(frameInfo.timeSinceFirstFrame));
  assert.equal(frameCallbackCount(), 1);
  runFrameCallbacks(1000);
  runFrameCallbacks(1016);
  setFrameCallbackActive(id, false);
  runFrameCallbacks(1032);
  unregisterFrameCallback(id);
  assert.deepEqual(frames, [0, 16]);
  assert.equal(frameCallbackCount(), 0);
});

test('platform functions operate on host instances', () => {
  const scrollCalls: unknown[] = [];
  const nativeProps: unknown[] = [];
  const commands: unknown[] = [];
  const scrollable = {
    scrollTo: (options: unknown) => scrollCalls.push(options),
    setNativeProps: (props: unknown) => nativeProps.push(props),
    dispatchCommand: (command: string, args: unknown[]) => commands.push([command, args]),
  };
  const instance = {
    x: 1,
    y: 2,
    width: 3,
    height: 4,
    pageX: 10,
    pageY: 20,
    getScrollableNode: () => scrollable,
    setNativeProps: (props: unknown) => nativeProps.push(props),
    dispatchCommand: (command: string, args: unknown[]) => commands.push([command, args]),
  };
  const animatedRef = { current: instance };

  assert.deepEqual(measure(animatedRef), { x: 1, y: 2, width: 3, height: 4, pageX: 10, pageY: 20 });
  assert.deepEqual(getRelativeCoords(animatedRef, 15, 25), { x: 5, y: 5 });
  scrollTo(animatedRef, 0, 100, true);
  assert.deepEqual(scrollCalls, [{ x: 0, y: 100, animated: true }]);
  setNativeProps(animatedRef, { opacity: 0.5 });
  assert.deepEqual(nativeProps, [{ opacity: 0.5 }]);
  dispatchCommand(animatedRef, 'focus', [1]);
  assert.deepEqual(commands, [['focus', [1]]]);
  assert.equal(measure(null), null);
  assert.equal(getRelativeCoords(null, 1, 1), null);
  assert.equal(findNodeHandle(null), null);
});

test('prop adapters expose their native props', () => {
  const adapter = createAnimatedPropAdapter(
    (props) => {
      props.mapped = true;
    },
    ['mapped']
  );
  const props: Record<string, unknown> = {};
  adapter(props);
  assert.deepEqual(props, { mapped: true });
  assert.deepEqual(nativePropsOf(adapter), ['mapped']);
  assert.throws(() => createAnimatedPropAdapter(1 as never), /expects a function/);
});
