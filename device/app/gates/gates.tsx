/**
 * Device regression gates (docs/GATES.md, the `device/*` rows). They use only the public
 * react-native-worklets / react-native-reanimated API, so they run against any
 * implementation. Memory and per-thread CPU are measured from outside the app by
 * device/scripts/run-gates.mjs at the `ctx.sample(label)` points; `phases` tell the
 * driver which sample pairs to diff.
 */
import React, { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react';
import { StyleSheet, Text, View } from 'react-native';
import { Gesture, GestureDetector } from 'react-native-gesture-handler';
import Animated, {
  Easing,
  makeMutable,
  scrollTo,
  startMapper,
  stopMapper,
  useAnimatedRef,
  useAnimatedScrollHandler,
  useAnimatedStyle,
  useDerivedValue,
  useFrameCallback,
  useSharedValue,
  withDelay,
  withTiming,
  type FrameInfo,
  type SharedValue,
} from 'react-native-reanimated';
import {
  createSerializable,
  createSynchronizable,
  runOnUI,
  runOnUIAsync,
  runOnUISync,
  scheduleOnRN,
  scheduleOnUI,
} from 'react-native-worklets';

import { GATE_WORKLETS, GATE_WORKLET_COUNT } from './generatedWorklets';
import { sharedRoot } from './sharedGraph';

export type Phase = { name: string; from: string; to: string };
export type GateResult = {
  metrics: Record<string, number>;
  absolute: { ok: boolean; reason?: string };
  phases: Phase[];
};
export type GateContext = {
  sample(label: string): Promise<void>;
  swipe?(x1: number, y1: number, x2: number, y2: number, durationMs: number): Promise<void>;
  log(text: string): void;
};
export type GateProps = { ctx: GateContext; onDone(result: GateResult): void };

// `performance` exists on React Native's runtime but not in this app's type environment.
const now = (): number => (globalThis as any).performance.now();
const sleep = (ms: number) => new Promise<void>((resolve) => setTimeout(resolve, ms));
const nextFrame = () => new Promise<void>((resolve) => requestAnimationFrame(() => resolve()));

/** Best-effort GC on the RN runtime and the UI runtime (not every build exposes `gc`). */
async function collect() {
  (globalThis as any).gc?.();
  await runOnUIAsync(() => {
    'worklet';
    (globalThis as any).gc?.();
  });
  (globalThis as any).gc?.();
  await sleep(3000);
}

// --- device/events-during-sync: native events delivered on the UI thread while JS makes synchronous UI calls ---

const EVENTS_DURATION_MS = 45_000;

export function EventsDuringSyncGate({ ctx, onDone }: GateProps) {
  const ref = useAnimatedRef<Animated.ScrollView>();
  const scrollEvents = useSharedValue(0);
  const counter = useSharedValue(0);
  const phase = useSharedValue(0);
  const running = useSharedValue(false);

  const onScroll = useAnimatedScrollHandler({
    onScroll: (event) => {
      scrollEvents.value += 1;
      // Touch the event payload so handling it does real work on the UI runtime.
      phase.value = (phase.value + event.contentOffset.y) % 1000;
    },
  });

  // Scroll every frame from the UI thread so native scroll events keep arriving.
  useFrameCallback((frame) => {
    if (!running.value) return;
    const y = (Math.sin(frame.timestamp / 120) + 1) * 1500;
    scrollTo(ref, 0, y, false);
  });

  useEffect(() => {
    let cancelled = false;
    (async () => {
      await sleep(500);
      await ctx.sample('start');
      running.value = true;
      const start = now();
      let syncCalls = 0;
      let inconsistentReads = 0;
      let expected = runOnUISync(() => {
        'worklet';
        return counter.value;
      });
      while (!cancelled && now() - start < EVENTS_DURATION_MS) {
        for (let i = 0; i < 50; i++) {
          const seen = runOnUISync(() => {
            'worklet';
            const v = counter.value;
            counter.value = v + 1;
            return v;
          });
          if (seen !== expected) inconsistentReads++;
          expected = seen + 1;
          syncCalls++;
        }
        await sleep(0);
      }
      running.value = false;
      const durationMs = now() - start;
      const events = runOnUISync(() => {
        'worklet';
        return scrollEvents.value;
      });
      await ctx.sample('end');
      if (cancelled) return;
      const ok = events > 0 && inconsistentReads === 0;
      onDone({
        metrics: { syncCalls, scrollEvents: events, inconsistentReads, durationMs },
        absolute: ok ? { ok } : { ok, reason: events === 0 ? 'no scroll events reached the UI runtime' : `${inconsistentReads} inconsistent reads` },
        phases: [{ name: '', from: 'start', to: 'end' }],
      });
    })();
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <Animated.ScrollView ref={ref} onScroll={onScroll} scrollEventThrottle={1} style={styles.fill}>
      {Array.from({ length: 60 }, (_, i) => (
        <View key={i} style={[styles.row, { backgroundColor: i % 2 ? '#dde' : '#edd' }]} />
      ))}
    </Animated.ScrollView>
  );
}

// --- device/many-worklets: many distinct worklets, each run once on the UI runtime ---

const BATCH = 50;

export function ManyWorkletsGate({ ctx, onDone }: GateProps) {
  useEffect(() => {
    (async () => {
      await sleep(500);
      await collect();
      await ctx.sample('before');
      let checksum = 0;
      for (let start = 0; start < GATE_WORKLETS.length; start += BATCH) {
        const batch = GATE_WORKLETS.slice(start, start + BATCH);
        checksum += await runOnUIAsync((fns: Array<(x: number) => number>, base: number) => {
          'worklet';
          let s = 0;
          for (let i = 0; i < fns.length; i++) s += fns[i](base + i);
          return s;
        }, batch, start);
      }
      await collect();
      await ctx.sample('after');
      onDone({
        metrics: { worklets: GATE_WORKLET_COUNT, checksumFinite: Number.isFinite(checksum) ? 1 : 0 },
        absolute: Number.isFinite(checksum) ? { ok: true } : { ok: false, reason: 'worklets returned a non-finite checksum' },
        phases: [{ name: '', from: 'before', to: 'after' }],
      });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);
  return <Text>running {GATE_WORKLET_COUNT} worklets</Text>;
}

// --- device/mount-churn: mount churn of rows whose style worklets capture a shared worklet graph ---

const ROWS = 200;
// 30 cycles, memory sampled after GC at 10, 20 and 30: a leak is a steady climb after warm-up, while
// heaps that are still sizing themselves (or freed lazily) level off. Judge the late slope, not the
// growth after cycle 1 (that penalizes an implementation that starts lean and fills its heap later).
const CYCLES = 30;
const CHECKPOINTS = [10, 20, 30];

function ChurnRow({ index }: { index: number }) {
  const sv = useSharedValue(index);
  const style = useAnimatedStyle(() => ({ width: 10 + sharedRoot(sv.value), height: 2 }));
  return <Animated.View style={[styles.churnRow, style]} />;
}

function ChurnList({ onCommitted }: { onCommitted(): void }) {
  // A parent's layout effect runs after all its children's: the whole list is committed.
  useLayoutEffect(() => {
    onCommitted();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);
  return (
    <View>
      {Array.from({ length: ROWS }, (_, i) => (
        <ChurnRow key={i} index={i} />
      ))}
    </View>
  );
}

export function MountChurnGate({ ctx, onDone }: GateProps) {
  const [cycle, setCycle] = useState(0);
  const [mounted, setMounted] = useState(false);
  const committed = useRef<(() => void) | null>(null);

  useEffect(() => {
    (async () => {
      await sleep(500);
      await collect();
      await ctx.sample('before');
      const mountMs: number[] = [];
      for (let c = 1; c <= CYCLES; c++) {
        const t0 = now();
        const done = new Promise<void>((resolve) => (committed.current = resolve));
        setCycle(c);
        setMounted(true);
        await done;
        // Mapper setup reaches the UI runtime after commit; wait until the UI queue drained.
        await runOnUIAsync(() => {
          'worklet';
          return 0;
        });
        await nextFrame();
        mountMs.push(now() - t0);
        setMounted(false);
        await nextFrame();
        await nextFrame();
        if (CHECKPOINTS.includes(c)) {
          await collect();
          await ctx.sample(`c${c}`);
        }
      }
      const sorted = [...mountMs].sort((a, b) => a - b);
      onDone({
        metrics: { cycles: CYCLES, rows: ROWS, mountMsMedian: sorted[Math.floor(sorted.length / 2)], mountMsMax: sorted[sorted.length - 1] },
        absolute: { ok: true },
        phases: [
          { name: '', from: 'before', to: `c${CYCLES}` },
          { name: 'late', from: `c${CHECKPOINTS[0]}`, to: `c${CYCLES}` },
          { name: 'mid', from: `c${CHECKPOINTS[0]}`, to: `c${CHECKPOINTS[1]}` },
        ],
      });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <View style={styles.fill}>
      <Text>mount churn, cycle {cycle}</Text>
      {mounted ? <ChurnList key={cycle} onCommitted={() => committed.current?.()} /> : null}
    </View>
  );
}

// --- device/live-data: fresh arrays assigned to many shared values while the UI thread animates ---

const VIEWS = 20;
const ARRAY_LENGTH = 300;
const TICK_MS = 250;
const MEASURE_MS = 10_000;
// Frame-time histogram bucket upper bounds (ms); the last bucket is open-ended.
const BUCKETS = [8, 12, 17, 25, 34, 50, 100, 1e9];

function freshArray(seed: number) {
  const out = new Array<number>(ARRAY_LENGTH);
  for (let i = 0; i < ARRAY_LENGTH; i++) out[i] = ((seed * 31 + i * 17) % 400) + Math.random();
  return out;
}

function LiveView({ data }: { data: SharedValue<number[]> }) {
  const style = useAnimatedStyle(() => {
    const a = data.value;
    let s = 0;
    for (let i = 0; i < a.length; i++) s += a[i];
    return { width: 20 + ((s / a.length) % 250) };
  });
  return <Animated.View style={[styles.liveRow, style]} />;
}

export function LiveDataGate({ ctx, onDone }: GateProps) {
  const [values] = useState(() => Array.from({ length: VIEWS }, (_, i) => makeMutable(freshArray(i))));
  const measuring = useSharedValue(false);
  const frames = useSharedValue(0);
  const total = useSharedValue(0);
  const worst = useSharedValue(0);
  const histogram = useSharedValue<number[]>(BUCKETS.map(() => 0));

  useFrameCallback((frame) => {
    if (!measuring.value || frame.timeSincePreviousFrame == null) return;
    const dt = frame.timeSincePreviousFrame;
    frames.value += 1;
    total.value += dt;
    if (dt > worst.value) worst.value = dt;
    const h = histogram.value.slice();
    let b = 0;
    while (dt > BUCKETS[b]) b++;
    h[b] += 1;
    histogram.value = h;
  });

  useEffect(() => {
    let tick = 0;
    const interval = setInterval(() => {
      tick++;
      for (let i = 0; i < values.length; i++) values[i].value = freshArray(tick * VIEWS + i);
    }, TICK_MS);
    (async () => {
      await sleep(1000);
      await ctx.sample('start');
      runOnUI(() => {
        'worklet';
        measuring.value = true;
      })();
      await sleep(MEASURE_MS);
      const summary = runOnUISync(() => {
        'worklet';
        measuring.value = false;
        return { frames: frames.value, total: total.value, worst: worst.value, histogram: histogram.value.slice() };
      });
      await ctx.sample('end');
      clearInterval(interval);
      const target = summary.frames * 0.95;
      let acc = 0;
      let p95 = BUCKETS[BUCKETS.length - 1];
      for (let b = 0; b < BUCKETS.length; b++) {
        acc += summary.histogram[b];
        if (acc >= target) {
          p95 = b === BUCKETS.length - 1 ? summary.worst : BUCKETS[b];
          break;
        }
      }
      const fps = summary.total > 0 ? (summary.frames * 1000) / summary.total : 0;
      onDone({
        metrics: {
          fps,
          frames: summary.frames,
          avgFrameMs: summary.frames > 0 ? summary.total / summary.frames : 0,
          p95FrameMs: p95,
          worstFrameMs: summary.worst,
          views: VIEWS,
          arrayLength: ARRAY_LENGTH,
        },
        absolute: fps > 0 ? { ok: true } : { ok: false, reason: 'no frames measured' },
        phases: [{ name: '', from: 'start', to: 'end' }],
      });
    })();
    return () => clearInterval(interval);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <View style={styles.fill}>
      {values.map((v, i) => (
        <LiveView key={i} data={v} />
      ))}
    </View>
  );
}

// --- Diagnostic (opt-in): the mount-churn growth curve, with each runtime's own live heap ---

const CURVE_CYCLES = 40;
const CURVE_EVERY = 5;

function jsHeap(): [number, number] {
  const s = (globalThis as any).HermesInternal?.getInstrumentedStats?.();
  return s ? [s.js_allocatedBytes, s.js_heapSize] : [-1, -1];
}

/**
 * Same rows as device/mount-churn, 40 cycles, sampled every 5 after GC. Besides the driver's process
 * memory it records the RN and UI runtimes' live JS heap (Hermes counters), so growth can be
 * attributed: a growing live heap is retention in that runtime; flat heaps with growing native
 * memory point at native-side retention; a curve that levels off is garbage, not a leak.
 */
export function MountChurnCurveGate({ ctx, onDone }: GateProps) {
  const [cycle, setCycle] = useState(0);
  const [mounted, setMounted] = useState(false);
  const committed = useRef<(() => void) | null>(null);

  useEffect(() => {
    (async () => {
      await sleep(500);
      await collect();
      await ctx.sample('before');
      const metrics: Record<string, number> = {
        cycles: CURVE_CYCLES,
        rows: ROWS,
        rnGcAvailable: typeof (globalThis as any).gc === 'function' ? 1 : 0,
        uiGcAvailable: (await runOnUIAsync(() => {
          'worklet';
          return typeof (globalThis as any).gc === 'function' ? 1 : 0;
        })) as number,
      };
      const record = async (label: string) => {
        const [rnLive, rnHeap] = jsHeap();
        const [uiLive, uiHeap] = (await runOnUIAsync(() => {
          'worklet';
          const st = (globalThis as any).HermesInternal?.getInstrumentedStats?.();
          return st ? [st.js_allocatedBytes, st.js_heapSize] : [-1, -1];
        })) as [number, number];
        metrics[`${label}.rnLiveKb`] = rnLive / 1024;
        metrics[`${label}.rnHeapKb`] = rnHeap / 1024;
        metrics[`${label}.uiLiveKb`] = uiLive / 1024;
        metrics[`${label}.uiHeapKb`] = uiHeap / 1024;
        // Optional implementation diagnostics (only builds that expose them; ignored otherwise).
        const rnDebug = (globalThis as any).__workletsModuleProxy?.__debugStats?.();
        const uiDebug = (await runOnUIAsync(() => {
          'worklet';
          return (globalThis as any).__workletsModuleProxy?.__debugStats?.() ?? null;
        })) as Record<string, number> | null;
        for (const [k, v] of Object.entries(rnDebug ?? {})) metrics[`${label}.rn.${k}`] = v as number;
        for (const [k, v] of Object.entries(uiDebug ?? {})) metrics[`${label}.ui.${k}`] = v as number;
      };
      await record('before');
      const phases = [];
      for (let c = 1; c <= CURVE_CYCLES; c++) {
        const done = new Promise<void>((resolve) => (committed.current = resolve));
        setCycle(c);
        setMounted(true);
        await done;
        await runOnUIAsync(() => {
          'worklet';
          return 0;
        });
        await nextFrame();
        setMounted(false);
        await nextFrame();
        await nextFrame();
        if (c % CURVE_EVERY === 0) {
          await collect();
          await ctx.sample(`c${c}`);
          await record(`c${c}`);
          phases.push({ name: `c${c}`, from: 'before', to: `c${c}` });
        }
      }
      onDone({ metrics, absolute: { ok: true }, phases });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <View style={styles.fill}>
      <Text>mount churn curve, cycle {cycle}</Text>
      {mounted ? <ChurnList key={cycle} onCommitted={() => committed.current?.()} /> : null}
    </View>
  );
}

// --- device/code-cache-after-gc: code cache survives GC across virtualized unmount/remount ---

const CODE_CACHE_COUNT = 60;

export function CodeCacheAfterGcGate({ ctx, onDone }: GateProps) {
  useEffect(() => {
    (async () => {
      await sleep(500);
      await collect();
      await ctx.sample('before');
      const slice = GATE_WORKLETS.slice(0, CODE_CACHE_COUNT);
      const readUiTotalAlloc = () =>
        runOnUISync(() => {
          'worklet';
          const st = (globalThis as any).HermesInternal?.getInstrumentedStats?.();
          return st ? (st.js_totalAllocatedBytes as number) : 0;
        });

      const a0 = readUiTotalAlloc();
      const t0 = now();
      const coldChecksum = await runOnUIAsync((fns: Array<(x: number) => number>) => {
        'worklet';
        let s = 0;
        for (let i = 0; i < fns.length; i++) s += fns[i](i);
        return s;
      }, slice);
      const coldMs = now() - t0;
      const coldUiAllocBytes = Math.max(0, readUiTotalAlloc() - a0);

      // Force GC on both runtimes; a weak-only code cache drops compiled code here.
      await collect();

      const a1 = readUiTotalAlloc();
      const t1 = now();
      const remountChecksum = await runOnUIAsync((fns: Array<(x: number) => number>) => {
        'worklet';
        let s = 0;
        for (let i = 0; i < fns.length; i++) s += fns[i](i);
        return s;
      }, slice);
      const remountMs = now() - t1;
      const remountUiAllocBytes = Math.max(0, readUiTotalAlloc() - a1);

      await ctx.sample('after');
      const remountToColdUiBytes = coldUiAllocBytes > 0 ? remountUiAllocBytes / coldUiAllocBytes : 0;
      const ok = coldChecksum === remountChecksum && Number.isFinite(coldChecksum);
      onDone({
        metrics: {
          worklets: CODE_CACHE_COUNT,
          coldMs,
          remountMs,
          coldUiAllocKb: coldUiAllocBytes / 1024,
          remountUiAllocKb: remountUiAllocBytes / 1024,
          remountToColdUiBytes,
        },
        absolute: ok ? { ok } : { ok, reason: `checksum mismatch (${remountChecksum} vs ${coldChecksum})` },
        phases: [{ name: '', from: 'before', to: 'after' }],
      });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);
  return <Text>code cache after GC ({CODE_CACHE_COUNT} worklets)</Text>;
}

// --- device/external-memory-pressure: external memory pressure triggers GC for discarded native Serializables ---

const PRESSURE_ROUNDS = 30;
const PRESSURE_OBJECTS = 100;
const PRESSURE_KEYS = 100;

function makePressurePayload(seed: number) {
  const arr = new Array<Record<string, number>>(PRESSURE_OBJECTS);
  for (let i = 0; i < PRESSURE_OBJECTS; i++) {
    const obj: Record<string, number> = {};
    for (let k = 0; k < PRESSURE_KEYS; k++) obj[`k${k}`] = seed + i * 0.1 + k;
    arr[i] = obj;
  }
  return arr;
}

export function ExternalMemoryPressureGate({ ctx, onDone }: GateProps) {
  useEffect(() => {
    (async () => {
      await sleep(500);
      await collect();
      await ctx.sample('before');
      const t0 = now();
      for (let r = 0; r < PRESSURE_ROUNDS; r++) {
        // Discard the returned SerializableRef immediately; do NOT call gc().
        createSerializable(makePressurePayload(r));
        if (r % 5 === 4) await sleep(0);
      }
      const createMs = now() - t0;
      await ctx.sample('beforeGc');
      await collect();
      await ctx.sample('afterGc');
      onDone({
        metrics: { rounds: PRESSURE_ROUNDS, objectsPerRound: PRESSURE_OBJECTS, keysPerObject: PRESSURE_KEYS, createMs },
        absolute: { ok: true },
        phases: [
          { name: 'beforeGc', from: 'before', to: 'beforeGc' },
          { name: 'afterGc', from: 'before', to: 'afterGc' },
        ],
      });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);
  return <Text>external memory pressure ({PRESSURE_ROUNDS} rounds)</Text>;
}

// --- device/large-data-tick-churn: structured OHLCV object-array live-tick churn (chart candles) ---

type Candle = { t: number; o: number; h: number; l: number; c: number; v: number };
const TICK_VIEWS = 20;
const TICK_CANDLES = 300;

function freshCandles(seed: number): Candle[] {
  const out = new Array<Candle>(TICK_CANDLES);
  for (let i = 0; i < TICK_CANDLES; i++) {
    const base = 100 + ((seed * 13 + i * 7) % 50);
    out[i] = { t: 1700000000 + seed * 60 + i, o: base, h: base + 2.5, l: base - 1.5, c: base + 1.0, v: 1000 + i };
  }
  return out;
}

function LiveCandleView({ data }: { data: SharedValue<Candle[]> }) {
  const style = useAnimatedStyle(() => {
    const arr = data.value;
    let s = 0;
    for (let i = 0; i < arr.length; i++) s += arr[i].c;
    return { width: 20 + ((s / arr.length) % 250) };
  });
  return <Animated.View style={[styles.liveRow, style]} />;
}

export function LargeDataTickChurnGate({ ctx, onDone }: GateProps) {
  const [values] = useState(() => Array.from({ length: TICK_VIEWS }, (_, i) => makeMutable(freshCandles(i))));
  const measuring = useSharedValue(false);
  const frames = useSharedValue(0);
  const total = useSharedValue(0);
  const worst = useSharedValue(0);
  const histogram = useSharedValue<number[]>(BUCKETS.map(() => 0));

  useFrameCallback((frame) => {
    if (!measuring.value || frame.timeSincePreviousFrame == null) return;
    const dt = frame.timeSincePreviousFrame;
    frames.value += 1;
    total.value += dt;
    if (dt > worst.value) worst.value = dt;
    const h = histogram.value.slice();
    let b = 0;
    while (dt > BUCKETS[b]) b++;
    h[b] += 1;
    histogram.value = h;
  });

  useEffect(() => {
    let tick = 0;
    const interval = setInterval(() => {
      tick++;
      for (let i = 0; i < values.length; i++) values[i].value = freshCandles(tick * TICK_VIEWS + i);
    }, TICK_MS);
    (async () => {
      await sleep(1000);
      await ctx.sample('start');
      runOnUI(() => {
        'worklet';
        measuring.value = true;
      })();
      await sleep(MEASURE_MS);
      const summary = runOnUISync(() => {
        'worklet';
        measuring.value = false;
        return { frames: frames.value, total: total.value, worst: worst.value, histogram: histogram.value.slice() };
      });
      await ctx.sample('end');
      clearInterval(interval);
      const target = summary.frames * 0.95;
      let acc = 0;
      let p95 = BUCKETS[BUCKETS.length - 1];
      for (let b = 0; b < BUCKETS.length; b++) {
        acc += summary.histogram[b];
        if (acc >= target) {
          p95 = b === BUCKETS.length - 1 ? summary.worst : BUCKETS[b];
          break;
        }
      }
      const fps = summary.total > 0 ? (summary.frames * 1000) / summary.total : 0;
      onDone({
        metrics: {
          fps,
          frames: summary.frames,
          avgFrameMs: summary.frames > 0 ? summary.total / summary.frames : 0,
          p95FrameMs: p95,
          worstFrameMs: summary.worst,
          views: TICK_VIEWS,
          candles: TICK_CANDLES,
        },
        absolute: fps > 0 ? { ok: true } : { ok: false, reason: 'no frames measured' },
        phases: [{ name: '', from: 'start', to: 'end' }],
      });
    })();
    return () => clearInterval(interval);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <View style={styles.fill}>
      {values.map((v, i) => (
        <LiveCandleView key={i} data={v} />
      ))}
    </View>
  );
}

// --- device/warm-cache-and-roundtrip: warm serializable cache hits and steady scheduleOnUI <-> scheduleOnRN round-trips ---

const WARM_BATCH = 50;
const WARM_SAMPLES = 400;
const RT_WARMUP = 50;
const RT_SAMPLES = 300;

function medianOf(xs: number[]): number {
  const s = [...xs].sort((a, b) => a - b);
  const m = Math.floor(s.length / 2);
  return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2;
}

function p95Of(xs: number[]): number {
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.max(0, Math.ceil(s.length * 0.95) - 1))];
}

export function WarmCacheAndRoundtripGate({ ctx, onDone }: GateProps) {
  useEffect(() => {
    (async () => {
      await sleep(500);
      await ctx.sample('start');

      // 1. Warm cache hit on a plain JS function
      const jsFn = (x: number) => x + 1;
      for (let i = 0; i < 200; i++) createSerializable(jsFn);
      const jsFnUs: number[] = [];
      for (let i = 0; i < WARM_SAMPLES; i++) {
        const t0 = now();
        for (let b = 0; b < WARM_BATCH; b++) createSerializable(jsFn);
        jsFnUs.push(((now() - t0) * 1000) / WARM_BATCH);
      }

      // 2. Warm cache hit on a plain object
      const plainObj = { a: 1, b: 'two', c: [3, 4, 5] };
      for (let i = 0; i < 200; i++) createSerializable(plainObj);
      const plainUs: number[] = [];
      for (let i = 0; i < WARM_SAMPLES; i++) {
        const t0 = now();
        for (let b = 0; b < WARM_BATCH; b++) createSerializable(plainObj);
        plainUs.push(((now() - t0) * 1000) / WARM_BATCH);
      }

      // 3. Steady scheduleOnUI -> scheduleOnRN round-trips
      const ping = () =>
        new Promise<number>((resolve) => {
          const t0 = now();
          const done = () => resolve((now() - t0) * 1000);
          scheduleOnUI(() => {
            'worklet';
            scheduleOnRN(done);
          });
        });
      for (let i = 0; i < RT_WARMUP; i++) await ping();
      const rtUs: number[] = [];
      for (let i = 0; i < RT_SAMPLES; i++) rtUs.push(await ping());

      await ctx.sample('end');
      onDone({
        metrics: {
          warmHitJsFnUs: medianOf(jsFnUs),
          warmHitPlainUs: medianOf(plainUs),
          roundTripUs: medianOf(rtUs),
          roundTripP95Us: p95Of(rtUs),
        },
        absolute: { ok: true },
        phases: [{ name: '', from: 'start', to: 'end' }],
      });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);
  return <Text>warm cache &amp; round-trip</Text>;
}

// --- device/ui-stall-immunity: 60fps UI animation continues smoothly while RN JS thread is synchronously blocked for 250ms ---

export function UiStallImmunityGate({ ctx, onDone }: GateProps) {
  const widthSv = useSharedValue(20);
  const sampleTs = useSharedValue<number[]>([]);
  const sampleVals = useSharedValue<number[]>([]);

  const animatedStyle = useAnimatedStyle(() => {
    const w = widthSv.value;
    const t =
      typeof (globalThis as any).performance?.now === 'function'
        ? (globalThis as any).performance.now()
        : Date.now();
    sampleTs.modify((arr) => {
      arr.push(t);
      return arr;
    }, false);
    sampleVals.modify((arr) => {
      arr.push(w);
      return arr;
    }, false);
    return { width: w };
  });

  useEffect(() => {
    (async () => {
      await nextFrame();
      await nextFrame();
      await ctx.sample('start');

      // Start a 600ms withTiming animation wholly on the UI runtime.
      widthSv.value = withTiming(300, { duration: 600 });
      await sleep(60);

      // Intentionally block the RN JS thread synchronously for 250ms.
      const uiClockBefore = runOnUISync(() => {
        'worklet';
        return typeof (globalThis as any).performance?.now === 'function'
          ? (globalThis as any).performance.now()
          : Date.now();
      });
      const rnStart = now();
      while (now() - rnStart < 250) {
        // Synchronous RN JS thread stall.
      }
      const stallMs = now() - rnStart;
      const uiClockAfter = runOnUISync(() => {
        'worklet';
        return typeof (globalThis as any).performance?.now === 'function'
          ? (globalThis as any).performance.now()
          : Date.now();
      });

      const stats = runOnUISync(() => {
        'worklet';
        const ts = sampleTs.value;
        const vals = sampleVals.value;
        const inWindowTs: number[] = [];
        const inWindowVals: number[] = [];
        for (let i = 0; i < ts.length; i += 1) {
          if (ts[i]! >= uiClockBefore && ts[i]! <= uiClockAfter) {
            inWindowTs.push(ts[i]!);
            inWindowVals.push(vals[i]!);
          }
        }
        let maxGap = 0;
        for (let i = 1; i < inWindowTs.length; i += 1) {
          const gap = inWindowTs[i]! - inWindowTs[i - 1]!;
          if (gap > maxGap) maxGap = gap;
        }
        const widthAdvance =
          inWindowVals.length >= 2
            ? inWindowVals[inWindowVals.length - 1]! - inWindowVals[0]!
            : 0;
        return {
          framesDuringStall: inWindowTs.length,
          widthAdvanceDuringStall: widthAdvance,
          maxGapMsDuringStall: maxGap,
        };
      });

      await sleep(350);
      await ctx.sample('end');

      const fpsDuringStall = stallMs > 0 ? (stats.framesDuringStall / stallMs) * 1000 : 0;
      const ok =
        stallMs >= 240 &&
        stats.framesDuringStall >= 10 &&
        stats.widthAdvanceDuringStall > 40 &&
        stats.maxGapMsDuringStall < 80;

      onDone({
        metrics: {
          stallMs,
          framesDuringStall: stats.framesDuringStall,
          fpsDuringStall,
          widthAdvanceDuringStall: stats.widthAdvanceDuringStall,
          maxGapMsDuringStall: stats.maxGapMsDuringStall,
        },
        absolute: {
          ok,
          reason: ok
            ? undefined
            : `stallMs=${stallMs.toFixed(1)} frames=${stats.framesDuringStall} advance=${stats.widthAdvanceDuringStall.toFixed(1)} maxGap=${stats.maxGapMsDuringStall.toFixed(1)}`,
        },
        phases: [{ name: '', from: 'start', to: 'end' }],
      });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <View style={styles.fill}>
      <Text>ui-stall-immunity</Text>
      <Animated.View style={[styles.liveRow, animatedStyle]} />
    </View>
  );
}

// ---------------------------------------------------------------------------
// 11. device/phantom-chart-contracts
//
// End-to-end regression gate for real-world Skia + Reanimated chart contracts:
//   1. useFrameCallback(cb, false) -> loop idles -> callback identity changes
//      -> setActive(true) runs the UPDATED closure on UI.
//   2. startMapper(worklet, [sv]) runs reactively on UI as sv animates.
//   3. Easing.* factories (Easing.out(Easing.back(1.2)), Easing.out(Easing.cubic))
//      execute inside UI worklets without Remote Function errors.
//   4. Nested native HostObjects inside a SharedValue array/object survive RN->UI.
//   5. Repeated closure-capturing worklet calls stay fast (one-time closure bind).
// ---------------------------------------------------------------------------
function PhantomChartContractsGate({ ctx, onDone }: GateProps) {
  const [windowSec, setWindowSec] = useState(0);
  const [chartWidth, setChartWidth] = useState(0);
  const revealProgress = useSharedValue(1);
  // Exact LineChartCanvas.tsx pattern: omitted deps array capturing chartWidth (0 -> 390 on layout).
  const revealClip = useDerivedValue(() => ({
    x: 0,
    y: 0,
    width: Math.max(0, Math.min(chartWidth, chartWidth * revealProgress.value)),
    height: 200,
  }));
  const frameHits = useSharedValue(0);
  const frameSeenWindow = useSharedValue(0);
  const mapperHits = useSharedValue(0);
  const mapperLastVal = useSharedValue(0);
  const animDriver = useSharedValue(0);
  const c0 = useSharedValue(1);
  const c1 = useSharedValue(2);
  const c2 = useSharedValue(3);
  const c3 = useSharedValue(4);
  const innerHost = useRef(createSynchronizable(4242)).current;
  const nestedHostPaths = useSharedValue([{ label: 'line0', handle: innerHost, tip: { x: 10, y: 20 } }]);

  const advance = useCallback(
    (_frame: FrameInfo) => {
      'worklet';
      if (windowSec <= 0) return;
      frameHits.value += 1;
      frameSeenWindow.value = windowSec;
    },
    [windowSec, frameHits, frameSeenWindow]
  );
  const frameCb = useFrameCallback(advance, false);

  useEffect(() => {
    if (windowSec > 0) {
      frameCb.setActive(true);
    }
    return () => {
      frameCb.setActive(false);
    };
  }, [frameCb, windowSec]);

  useEffect(() => {
    let cancelled = false;
    (async () => {
      await ctx.sample('start');

      // 1. Let the autostart=false frame callback loop go idle, then update
      //    closure identity + call setActive(true) (exact LineChart/RollingWindowClock flow).
      await sleep(120);
      setWindowSec(300);
      setChartWidth(390);
      await sleep(300);
      if (cancelled) return;

      // 2. Public startMapper(worklet, [sv]) must execute on UI as sv animates.
      const mapperId = startMapper(() => {
        'worklet';
        if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
          mapperHits.value += 1;
        }
        mapperLastVal.value = animDriver.value;
      }, [animDriver]);
      animDriver.value = withDelay(
        20,
        withTiming(100, { duration: 160, easing: Easing.out(Easing.cubic) })
      );
      await sleep(320);
      stopMapper(mapperId);
      if (cancelled) return;

      // 3. Easing.* factories called inside UI worklets.
      const uiEasingResult = runOnUISync(() => {
        'worklet';
        const backOut = Easing.out(Easing.back(1.2))(0.5);
        const cubicOut = Easing.out(Easing.cubic)(0.5);
        const polyInOut = Easing.inOut(Easing.poly(3))(0.5);
        return Number.isFinite(backOut) && Number.isFinite(cubicOut) && Number.isFinite(polyInOut)
          ? 1
          : 0;
      });

      // 4. Nested HostObject inside a SharedValue array survives RN -> UI.
      const nestedHostValue = runOnUISync(() => {
        'worklet';
        const entries = nestedHostPaths.value;
        if (!Array.isArray(entries) || entries.length !== 1) return -1;
        const entry = entries[0];
        if (!entry || !entry.handle) return -2;
        return Number(entry.handle.getBlocking());
      });

      // 5. Closure-capturing worklet invoked 200x in a tight UI loop (guards one-time bind).
      const cfg = { a: 1, b: 2, c: 3, d: 4 };
      const tightWorklet = () => {
        'worklet';
        return c0.value + c1.value + c2.value + c3.value + cfg.a + cfg.b + cfg.c + cfg.d;
      };
      const tightLoopMs = runOnUISync(() => {
        'worklet';
        const t0 =
          typeof (globalThis as any).performance?.now === 'function'
            ? (globalThis as any).performance.now()
            : Date.now();
        let sum = 0;
        for (let i = 0; i < 200; i += 1) {
          sum += tightWorklet();
        }
        const t1 =
          typeof (globalThis as any).performance?.now === 'function'
            ? (globalThis as any).performance.now()
            : Date.now();
        return sum > 0 ? t1 - t0 : 99999;
      });

      // 6. RemoteFunctionTable longevity: 2,500 makeMutable() across 5 GC rounds must not exhaust
      //    RemoteFunctionTable or throw WeakMap key errors.
      let mutableChurnErrors = 0;
      try {
        for (let round = 0; round < 5; round += 1) {
          for (let i = 0; i < 500; i += 1) {
            makeMutable(round * 500 + i);
          }
          if (typeof (globalThis as unknown as { gc?: () => void }).gc === 'function') {
            (globalThis as unknown as { gc: () => void }).gc();
          }
          await sleep(10);
        }
        const checkRef = createSerializable(() => 1, false);
        if (checkRef === undefined || checkRef === null) {
          mutableChurnErrors += 1;
        }
      } catch {
        mutableChurnErrors += 1;
      }

      const results = runOnUISync(() => {
        'worklet';
        return {
          frameHits: frameHits.value,
          frameSeenWindow: frameSeenWindow.value,
          mapperHits: mapperHits.value,
          mapperLastVal: mapperLastVal.value,
          revealClipWidth: revealClip.value.width,
        };
      });

      await ctx.sample('end');

      const failures: string[] = [];
      if (results.frameHits < 5 || results.frameSeenWindow !== 300) {
        failures.push(`frameCb(hits=${results.frameHits},win=${results.frameSeenWindow})`);
      }
      if (results.mapperHits < 3 || results.mapperLastVal < 95) {
        failures.push(`startMapper(hits=${results.mapperHits},val=${results.mapperLastVal.toFixed(1)})`);
      }
      if (uiEasingResult !== 1) {
        failures.push(`uiEasing=${uiEasingResult}`);
      }
      if (nestedHostValue !== 4242) {
        failures.push(`nestedHost=${nestedHostValue}`);
      }
      if (tightLoopMs > 80) {
        failures.push(`tightLoopMs=${tightLoopMs.toFixed(1)}`);
      }
      if (results.revealClipWidth !== 390) {
        failures.push(`revealClipWidth=${results.revealClipWidth}`);
      }
      if (mutableChurnErrors !== 0) {
        failures.push(`mutableChurnErrors=${mutableChurnErrors}`);
      }

      onDone({
        metrics: {
          frameHits: results.frameHits,
          frameSeenWindow: results.frameSeenWindow,
          mapperHits: results.mapperHits,
          mapperLastVal: results.mapperLastVal,
          uiEasingOk: uiEasingResult,
          nestedHostValue,
          tightLoopMs,
          revealClipWidth: results.revealClipWidth,
          mutableChurnErrors,
        },
        absolute: {
          ok: failures.length === 0,
          reason: failures.length === 0 ? undefined : failures.join('; '),
        },
        phases: [{ name: '', from: 'start', to: 'end' }],
      });
    })();
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <View style={styles.fill}>
      <Text>phantom-chart-contracts</Text>
    </View>
  );
}

// ---------------------------------------------------------------------------
// 12. device/gesture-scrub-contracts
//
// End-to-end regression gate for RNGH -> Reanimated UI chart scrubbing:
//   1. Gesture.Pan().runOnJS(false) delivers onStart/onUpdate/onFinalize onto
//      the UI runtime (NodesManager.onEventDispatch -> WorkletEventHandler).
//   2. Writing 5 SharedValues per move event coalesces into 1 mapper flush
//      via runInBatch (mapperHits <= uiUpdateHits * 2 + 8).
//   3. Mid-gesture React re-renders (price ticker updates) do not break or
//      stall the gesture (useEvent honors rebuild=false).
//   4. CSS string `transform: "translateY(...px)"` updates without ViewManager
//      ClassCastException (checked by run-gates.mjs crashLog).
// ---------------------------------------------------------------------------
function GestureScrubContractsGate({ ctx, onDone }: GateProps) {
  const [scrubPrice, setScrubPrice] = useState(100);
  const rnPriceUpdates = useRef(0);
  const uiStartHits = useSharedValue(0);
  const uiUpdateHits = useSharedValue(0);
  const uiFinalizeHits = useSharedValue(0);
  const crosshairX = useSharedValue(0);
  const crosshairY = useSharedValue(0);
  const isActive = useSharedValue(false);
  const selectedInfo = useSharedValue<{ x: number; y: number }>({ x: 0, y: 0 });
  const scrubTick = useSharedValue(0);
  const mapperHits = useSharedValue(0);

  const reportPrice = useCallback((x: number) => {
    rnPriceUpdates.current += 1;
    setScrubPrice(Math.round(100 + x));
  }, []);

  const panGesture = Gesture.Pan()
    .runOnJS(false)
    .onStart((e) => {
      'worklet';
      if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
        uiStartHits.value += 1;
      }
      isActive.value = true;
      crosshairX.value = e.x;
      crosshairY.value = e.y;
      selectedInfo.value = { x: e.x, y: e.y };
      scrubTick.value += 1;
      scheduleOnRN(reportPrice, e.x);
    })
    .onUpdate((e) => {
      'worklet';
      if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
        uiUpdateHits.value += 1;
      }
      crosshairX.value = e.x;
      crosshairY.value = e.y;
      isActive.value = true;
      selectedInfo.value = { x: e.x, y: e.y };
      scrubTick.value += 1;
      if (scrubTick.value % 4 === 0) {
        scheduleOnRN(reportPrice, e.x);
      }
    })
    .onFinalize(() => {
      'worklet';
      if ((globalThis as unknown as { _WORKLET?: boolean })._WORKLET === true) {
        uiFinalizeHits.value += 1;
      }
      isActive.value = false;
    });

  // Exercises CSS string transform (like Phantom's Ticker odometer) during scrub.
  const tickerStyle = useAnimatedStyle(() => {
    const dy = -((crosshairX.value % 24) | 0);
    return {
      transform: `translateY(${dy}px)` as unknown as [],
    };
  });

  useEffect(() => {
    let cancelled = false;
    const mapperId = startMapper(() => {
      'worklet';
      void crosshairX.value;
      void crosshairY.value;
      void isActive.value;
      void selectedInfo.value;
      void scrubTick.value;
      mapperHits.value += 1;
    }, [crosshairX, crosshairY, isActive, selectedInfo, scrubTick]);

    (async () => {
      await sleep(250);
      await ctx.sample('start');

      if (ctx.swipe) {
        await ctx.swipe(250, 900, 800, 900, 1200);
        await sleep(150);
        await ctx.swipe(800, 900, 250, 900, 1200);
        await sleep(200);
      }
      if (cancelled) return;

      await ctx.sample('end');
      stopMapper(mapperId);

      const stats = runOnUISync(() => {
        'worklet';
        return {
          uiStartHits: uiStartHits.value,
          uiUpdateHits: uiUpdateHits.value,
          uiFinalizeHits: uiFinalizeHits.value,
          mapperHits: mapperHits.value,
        };
      });

      const failures: string[] = [];
      if (stats.uiStartHits < 2) failures.push(`uiStartHits=${stats.uiStartHits}`);
      if (stats.uiUpdateHits < 10) failures.push(`uiUpdateHits=${stats.uiUpdateHits}`);
      if (stats.uiFinalizeHits < 2) failures.push(`uiFinalizeHits=${stats.uiFinalizeHits}`);
      if (rnPriceUpdates.current < 2) failures.push(`rnPriceUpdates=${rnPriceUpdates.current}`);
      // 5 SharedValue writes per move must coalesce via runInBatch (not 5x mapper runs).
      const maxCoalescedMappers = (stats.uiStartHits + stats.uiUpdateHits + stats.uiFinalizeHits) * 2 + 12;
      if (stats.mapperHits > maxCoalescedMappers) {
        failures.push(`mapperHits=${stats.mapperHits}>${maxCoalescedMappers}`);
      }

      onDone({
        metrics: {
          uiStartHits: stats.uiStartHits,
          uiUpdateHits: stats.uiUpdateHits,
          uiFinalizeHits: stats.uiFinalizeHits,
          mapperHits: stats.mapperHits,
          rnPriceUpdates: rnPriceUpdates.current,
        },
        absolute: {
          ok: failures.length === 0,
          reason: failures.length === 0 ? undefined : failures.join('; '),
        },
        phases: [{ name: '', from: 'start', to: 'end' }],
      });
    })();
    return () => {
      cancelled = true;
      stopMapper(mapperId);
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <GestureDetector gesture={panGesture}>
      <View style={[styles.fill, { backgroundColor: '#111' }]}>
        <Animated.View style={[styles.liveRow, tickerStyle]}>
          <Text style={{ color: '#fff' }}>scrubPrice={scrubPrice}</Text>
        </Animated.View>
      </View>
    </GestureDetector>
  );
}

export const GATES: Array<{ id: string; Component: React.ComponentType<GateProps> }> = [
  { id: 'device/events-during-sync', Component: EventsDuringSyncGate },
  { id: 'device/many-worklets', Component: ManyWorkletsGate },
  { id: 'device/mount-churn', Component: MountChurnGate },
  { id: 'device/live-data', Component: LiveDataGate },
  { id: 'device/code-cache-after-gc', Component: CodeCacheAfterGcGate },
  { id: 'device/external-memory-pressure', Component: ExternalMemoryPressureGate },
  { id: 'device/large-data-tick-churn', Component: LargeDataTickChurnGate },
  { id: 'device/warm-cache-and-roundtrip', Component: WarmCacheAndRoundtripGate },
  { id: 'device/ui-stall-immunity', Component: UiStallImmunityGate },
  { id: 'device/mount-churn-curve', Component: MountChurnCurveGate },
  { id: 'device/phantom-chart-contracts', Component: PhantomChartContractsGate },
  { id: 'device/gesture-scrub-contracts', Component: GestureScrubContractsGate },
];

const styles = StyleSheet.create({
  fill: { flex: 1, alignSelf: 'stretch' },
  row: { height: 120 },
  churnRow: { backgroundColor: '#88a', marginVertical: 1 },
  liveRow: { height: 14, backgroundColor: '#a88', marginVertical: 2 },
});
