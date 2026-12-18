import assert from 'node:assert/strict';
import { test } from 'node:test';

import { withDelay, withRepeat, withSequence, withSpring, withTiming } from '../src/animations.ts';
import { Easing } from '../src/easing.ts';
import { ReduceMotion } from '../src/commonTypes.ts';
import { makeMutable, cancelAnimation } from '../src/mutables.ts';

type Timing = {
  onStart: (animation: unknown, current: unknown, timestamp: number, previous: unknown) => void;
  onFrame: (animation: unknown, timestamp: number) => boolean;
  current: number;
  startTime: number;
  startValue: number;
  progress: number;
};

const START = 1000;

function startTiming(
  toValue: number,
  duration: number,
  from: number,
  now = START,
  easing = Easing.linear
): Timing {
  const animation = withTiming(toValue, {
    duration,
    easing,
    reduceMotion: ReduceMotion.Never,
  }) as unknown as Timing;
  animation.onStart(animation, from, now, null);
  return animation;
}

test('timing holds the start value for a frame before startTime and rebases', () => {
  for (const runtime of [-0.1, -2.6, -5, -9, -9000]) {
    const animation = startTiming(100, 300, 0);
    assert.equal(animation.onFrame(animation, START + runtime), false);
    assert.equal(animation.current, 0);
    assert.equal(animation.startTime, START + runtime);
    assert.ok(Number.isFinite(animation.current));
  }
});

test('timing holds the start value when the animated value decreases', () => {
  const animation = startTiming(0, 300, 100);
  assert.equal(animation.onFrame(animation, START - 5), false);
  assert.equal(animation.current, 100);
  assert.equal(animation.startTime, START - 5);
});

test('timing keeps the full duration measured from the first progressing frame', () => {
  const animation = startTiming(100, 300, 0);
  const firstFrame = START - 5;
  animation.onFrame(animation, firstFrame);
  assert.equal(animation.onFrame(animation, firstFrame + 150), false);
  assert.equal(animation.current, 50);
  assert.equal(animation.startTime, firstFrame);
  assert.equal(animation.onFrame(animation, firstFrame + 300), true);
  assert.equal(animation.current, 100);
  assert.equal(animation.startTime, 0);
});

test('timing never evaluates an easing below 0', () => {
  let evaluated = 0;
  const easing = (t: number): number => {
    evaluated += 1;
    return 1000 * t;
  };
  const animation = startTiming(411, 50, 0, START, easing);
  assert.equal(animation.onFrame(animation, START - 5), false);
  assert.equal(animation.current, 0);
  assert.equal(evaluated, 0);
});

test('timing progresses linearly with the configured easing', () => {
  const cases: Array<[number, boolean, number]> = [
    [0, false, 0],
    [150, false, 50],
    [299, false, (299 / 300) * 100],
    [300, true, 100],
    [301, true, 100],
  ];
  for (const [runtime, finished, expected] of cases) {
    const animation = startTiming(100, 300, 0);
    assert.equal(animation.onFrame(animation, START + runtime), finished);
    assert.ok(Math.abs(animation.current - expected) < 1e-9, `runtime ${runtime}`);
    assert.equal(animation.startTime, finished ? 0 : START);
  }
});

test('a zero-duration timing finishes immediately, even on an early frame', () => {
  for (const runtime of [-0.1, -5, -9, 0, 5]) {
    const animation = startTiming(40, 0, 10);
    assert.equal(animation.onFrame(animation, START + runtime), true);
    assert.equal(animation.current, 40);
    assert.equal(animation.startTime, 0);
  }
  const settled = startTiming(20, 0, 20);
  assert.equal(settled.onFrame(settled, START - 5), true);
  assert.equal(settled.current, 20);
});

test('timing continues the timeline of a previous timing with the same target', () => {
  const previous = startTiming(100, 300, 0);
  previous.onFrame(previous, START + 100);

  const animation = withTiming(100, {
    duration: 300,
    easing: Easing.linear,
    reduceMotion: ReduceMotion.Never,
  }) as unknown as Timing;
  animation.onStart(animation, 40, START + 120, previous);
  assert.equal(animation.startTime, START);
  assert.equal(animation.startValue, 0);

  const earlyFrame = START - 5;
  assert.equal(animation.onFrame(animation, earlyFrame), false);
  assert.equal(animation.current, 0);
  assert.equal(animation.startTime, earlyFrame);
});

test('timing does not continue a finished animation', () => {
  const previous = startTiming(100, 300, 0);
  previous.onFrame(previous, START + 300);
  assert.equal(previous.startTime, 0);

  const animation = withTiming(100, {
    duration: 300,
    easing: Easing.linear,
    reduceMotion: ReduceMotion.Never,
  }) as unknown as Timing;
  animation.onStart(animation, 25, START + 400, previous);
  assert.equal(animation.startTime, START + 400);
  assert.equal(animation.startValue, 25);
});

test('timing animates colours through rgba strings', () => {
  const animation = withTiming('#609020', {
    duration: 300,
    reduceMotion: ReduceMotion.Never,
  }) as unknown as { onStart: (...args: never[]) => void; onFrame: (a: unknown, t: number) => boolean; current: string };
  animation.onStart(animation, '#105060', START, null);
  animation.onFrame(animation, START + 150);
  assert.equal(animation.current, 'rgba(71, 117, 73, 1)');
  animation.onFrame(animation, START + 300);
  assert.equal(animation.current, 'rgba(96, 144, 32, 1)');
});

test('timing animates prefixed strings', () => {
  const animation = withTiming('100px', {
    duration: 100,
    easing: Easing.linear,
    reduceMotion: ReduceMotion.Never,
  }) as unknown as { onStart: (...args: never[]) => void; onFrame: (a: unknown, t: number) => boolean; current: string };
  animation.onStart(animation, '0px', START, null);
  animation.onFrame(animation, START + 50);
  assert.equal(animation.current, '50px');
});

test('withDelay waits before starting the inner animation', () => {
  const animation = withDelay(100, withTiming(10, { duration: 100, reduceMotion: ReduceMotion.Never }));
  const delayed = animation as unknown as {
    onStart: (...args: never[]) => void;
    onFrame: (a: unknown, t: number) => boolean;
    current: number;
  };
  delayed.onStart(delayed, 0, START, null);
  assert.equal(delayed.onFrame(delayed, START + 50), false);
  assert.equal(delayed.current, 0);
  // The delay expires on this frame: the inner animation starts here, so it
  // reports its start value rather than a partially elapsed one.
  assert.equal(delayed.onFrame(delayed, START + 150), false);
  assert.equal(delayed.current, 0);
  assert.equal(delayed.onFrame(delayed, START + 200), false);
  assert.ok(Math.abs(delayed.current - 5) < 1e-6);
  assert.equal(delayed.onFrame(delayed, START + 250), true);
  assert.equal(delayed.current, 10);
});

test('withSequence runs its animations in order', () => {
  const animation = withSequence(
    withTiming(10, { duration: 100, reduceMotion: ReduceMotion.Never }),
    withTiming(20, { duration: 100, reduceMotion: ReduceMotion.Never })
  );
  const sequence = animation as unknown as {
    onStart: (...args: never[]) => void;
    onFrame: (a: unknown, t: number) => boolean;
    current: number;
  };
  sequence.onStart(sequence, 0, START, null);
  assert.equal(sequence.onFrame(sequence, START + 100), false);
  assert.equal(sequence.current, 10);
  assert.equal(sequence.onFrame(sequence, START + 200), true);
  assert.equal(sequence.current, 20);
});

test('withRepeat repeats a finite number of times', () => {
  const animation = withRepeat(
    withTiming(10, { duration: 100, reduceMotion: ReduceMotion.Never }),
    2
  );
  const repeat = animation as unknown as {
    onStart: (...args: never[]) => void;
    onFrame: (a: unknown, t: number) => boolean;
    current: number;
  };
  repeat.onStart(repeat, 0, START, null);
  assert.equal(repeat.onFrame(repeat, START + 100), false);
  assert.equal(repeat.onFrame(repeat, START + 200), true);
});

test('withSpring converges on the target value and does not overshoot with clamping', () => {
  const animation = withSpring(100, {
    stiffness: 200,
    damping: 30,
    overshootClamping: true,
    reduceMotion: ReduceMotion.Never,
  });
  const spring = animation as unknown as {
    onStart: (...args: never[]) => void;
    onFrame: (a: unknown, t: number) => boolean;
    current: number;
  };
  spring.onStart(spring, 0, START, null);
  let timestamp = START;
  let finished = false;
  let maxValue = 0;
  for (let step = 0; step < 10_000 && !finished; step += 1) {
    timestamp += 16;
    finished = spring.onFrame(spring, timestamp);
    maxValue = Math.max(maxValue, spring.current);
  }
  assert.equal(finished, true, 'spring should settle');
  assert.equal(spring.current, 100);
  assert.ok(maxValue <= 100.001, `overshoot clamping should hold, got ${maxValue}`);
});

test('shared values start, drive and cancel animations', () => {
  const value = makeMutable(0);
  value.value = withTiming(100, { duration: 100, reduceMotion: ReduceMotion.Never });
  assert.ok(value._animation !== null && value._animation !== undefined);
  cancelAnimation(value);
  assert.equal(value._animation, null);
  assert.equal(value.value, 0);
});

test('shared values notify listeners on write', () => {
  const value = makeMutable(1);
  const seen: number[] = [];
  value.addListener(1, (next) => seen.push(next));
  value.value = 2;
  value.set((previous) => previous + 1);
  value.removeListener(1);
  value.value = 99;
  assert.deepEqual(seen, [2, 3]);
});
