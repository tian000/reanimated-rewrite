import React, { useEffect, useState } from 'react';
import { SafeAreaView, StyleSheet, Text, View } from 'react-native';
import {
  createSynchronizable,
  createWorkletRuntime,
  runOnRuntimeAsync,
  runOnRuntimeSync,
} from 'react-native-worklets';

type Mode = 'collab-canvas' | 'fleet-tracker' | 'audio-mixer' | 'virtualized-feed';

function heapMB(): number {
  const stats = (globalThis as any).HermesInternal?.getInstrumentedStats?.();
  return stats ? stats.js_heapSize / (1024 * 1024) : 0;
}

function Hud({
  title,
  subtitle,
  tick,
  totalTicks,
  elapsedMs,
  lastTickMs,
  heapDeltaMB,
  done,
  isFrameCore,
}: {
  title: string;
  subtitle: string;
  tick: number;
  totalTicks: number;
  elapsedMs: number;
  lastTickMs: number;
  heapDeltaMB: number;
  done: boolean;
  isFrameCore: boolean;
}) {
  const progress = tick / totalTicks;
  const avgMs = tick > 0 ? elapsedMs / tick : 0;
  const tps = elapsedMs > 0 ? (tick * 1000) / elapsedMs : 0;
  const accent = isFrameCore ? '#10B981' : '#F59E0B';
  return (
    <>
      <View style={styles.header}>
        <View style={[styles.badge, { borderColor: accent }]}>
          <Text style={[styles.badgeText, { color: accent }]}>
            {isFrameCore ? 'FRAME-CORE' : 'BASELINE 0.14.0'} · {title}
          </Text>
        </View>
        <Text style={styles.subtitle}>{subtitle}</Text>
      </View>

      <View style={styles.progressSection}>
        <View style={styles.progressLabels}>
          <Text style={styles.progressTitle}>
            {done ? 'DONE' : tick === 0 ? 'WARMING UP…' : `TICK ${tick} / ${totalTicks}`}
          </Text>
          <Text style={[styles.timer, { color: accent }]}>{(elapsedMs / 1000).toFixed(2)}s</Text>
        </View>
        <View style={styles.progressTrack}>
          <View style={[styles.progressFill, { width: `${Math.round(progress * 100)}%`, backgroundColor: accent }]} />
        </View>
      </View>

      <View style={styles.kpiRow}>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>AVG MS/TICK</Text>
          <Text style={[styles.kpiValue, { color: avgMs <= 16.67 ? '#10B981' : '#EF4444' }]}>{avgMs.toFixed(1)}</Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>TICKS/SEC</Text>
          <Text style={styles.kpiValue}>{tps.toFixed(0)}</Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>WORKLET</Text>
          <Text style={styles.kpiValue}>{lastTickMs.toFixed(1)}ms</Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>HEAP Δ</Text>
          <Text style={styles.kpiValue}>+{heapDeltaMB.toFixed(1)}M</Text>
        </View>
      </View>
    </>
  );
}

function DoneBanner({ done, totalTicks, elapsedMs, isFrameCore }: { done: boolean; totalTicks: number; elapsedMs: number; isFrameCore: boolean }) {
  if (!done) return null;
  const accent = isFrameCore ? '#10B981' : '#F59E0B';
  return (
    <View style={[styles.doneBanner, { backgroundColor: accent }]}>
      <Text style={styles.doneText}>
        FINISHED {totalTicks} TICKS IN {(elapsedMs / 1000).toFixed(2)}s ({(elapsedMs / totalTicks).toFixed(1)} ms/tick)
      </Text>
    </View>
  );
}

/* ========================================================================== *
 * 1. COLLAB CANVAS (180 users x 4 nested nodes = 720 nodes/tick, 4 workers)
 * ========================================================================== */
function CollabCanvasDemo({ isFrameCore }: { isFrameCore: boolean }) {
  const TOTAL = 120;
  const USERS = 180;
  const NODES = 4;
  const WORKERS = 4;
  const [tick, setTick] = useState(0);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [lastTickMs, setLastTickMs] = useState(0);
  const [heapDeltaMB, setHeapDeltaMB] = useState(0);
  const [done, setDone] = useState(false);
  const [boxes, setBoxes] = useState<{ x: number; y: number; w: number; h: number; c: string }[]>([]);

  useEffect(() => {
    let cancelled = false;
    const palette = { gridSize: 16, colors: ['#38BDF8', '#34D399', '#F472B6', '#FBBF24', '#A78BFA', '#FB7185'] };
    type Patch = { userId: number; cursorX: number; cursorY: number; nodes: { id: number; x: number; y: number; w: number; h: number; rot: number }[] };
    const makePatches = (shardIdx: number, t: number): Patch[] => {
      const out: Patch[] = [];
      for (let u = shardIdx; u < USERS; u += WORKERS) {
        const nodes = new Array(NODES);
        for (let k = 0; k < NODES; k++) {
          const id = u * 10 + k;
          nodes[k] = { id, x: (id * 37 + t * 9) % 300, y: (id * 53 + t * 6) % 280, w: 28 + (id % 36), h: 20 + (id % 28), rot: (t + id) * 0.02 };
        }
        out.push({ userId: u, cursorX: (u * 29 + t * 11) % 300, cursorY: (u * 41 + t * 7) % 280, nodes });
      }
      return out;
    };
    const mergePatches = (patches: Patch[]): Float32Array => {
      'worklet';
      const grid = palette.gridSize;
      const buf = new Float32Array(patches.length * 4);
      for (let i = 0; i < patches.length; i++) {
        const p = patches[i];
        let minX = p.cursorX, minY = p.cursorY, maxX = p.cursorX, maxY = p.cursorY;
        for (let k = 0; k < p.nodes.length; k++) {
          const nd = p.nodes[k];
          const sx = Math.round(nd.x / grid) * grid;
          const sy = Math.round(nd.y / grid) * grid;
          if (sx < minX) minX = sx;
          if (sy < minY) minY = sy;
          if (sx + nd.w > maxX) maxX = sx + nd.w;
          if (sy + nd.h > maxY) maxY = sy + nd.h;
        }
        const o = i * 4;
        buf[o] = minX; buf[o + 1] = minY; buf[o + 2] = Math.min(80, maxX - minX); buf[o + 3] = Math.min(60, maxY - minY);
      }
      return buf;
    };
    const revCell = createSynchronizable(0);
    const hitTest = (qx: number, qy: number, rects: Float32Array) => {
      'worklet';
      const rev = revCell.getBlocking();
      let hits = 0;
      for (let i = 0; i < rects.length; i += 4) {
        if (qx >= rects[i] && qx <= rects[i] + rects[i + 2] && qy >= rects[i + 1] && qy <= rects[i + 1] + rects[i + 3]) hits++;
      }
      return { rev, hits };
    };

    (async () => {
      const uiRt = createWorkletRuntime({ name: 'cc-ui' });
      const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `cc-w${i}` }));
      await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, mergePatches, makePatches(idx, 0))));
      await new Promise((r) => setTimeout(r, 500));
      if (cancelled) return;
      const heapStart = heapMB();
      const t0 = performance.now();
      for (let t = 1; t <= TOTAL; t++) {
        if (cancelled) return;
        const ts = performance.now();
        const rects = await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, mergePatches, makePatches(idx, t))));
        revCell.setBlocking(t);
        for (let w = 0; w < WORKERS; w++) runOnRuntimeSync(uiRt, hitTest, (t * 17) % 300, (t * 23) % 280, rects[w]);
        const te = performance.now();
        const sample = rects[0];
        const next: { x: number; y: number; w: number; h: number; c: string }[] = [];
        for (let i = 0; i < 18 && i * 4 + 3 < sample.length; i++) {
          next.push({ x: sample[i * 4], y: sample[i * 4 + 1], w: Math.max(18, sample[i * 4 + 2] * 0.6), h: Math.max(14, sample[i * 4 + 3] * 0.6), c: palette.colors[i % palette.colors.length] });
        }
        setTick(t); setElapsedMs(te - t0); setLastTickMs(te - ts); setHeapDeltaMB(Math.max(0, heapMB() - heapStart)); setBoxes(next);
        await new Promise((r) => setTimeout(r, 0));
      }
      if (!cancelled) setDone(true);
    })();
    return () => { cancelled = true; };
  }, []);

  return (
    <SafeAreaView style={styles.root}>
      <Hud title="COLLAB CANVAS" subtitle="180 users · 720 nested nodes · 4 workers · 4 sync hit-tests" tick={tick} totalTicks={TOTAL} elapsedMs={elapsedMs} lastTickMs={lastTickMs} heapDeltaMB={heapDeltaMB} done={done} isFrameCore={isFrameCore} />
      <View style={styles.canvasBox}>
        {boxes.map((b, i) => (
          <View key={i} style={{ position: 'absolute', left: b.x, top: b.y, width: b.w, height: b.h, borderWidth: 1.5, borderColor: b.c, backgroundColor: `${b.c}22`, borderRadius: 4 }} />
        ))}
      </View>
      <DoneBanner done={done} totalTicks={TOTAL} elapsedMs={elapsedMs} isFrameCore={isFrameCore} />
    </SafeAreaView>
  );
}

/* ========================================================================== *
 * 2. FLEET TRACKER (3,000 moving vehicles culled across 4 workers)
 * ========================================================================== */
function FleetTrackerDemo({ isFrameCore }: { isFrameCore: boolean }) {
  const TOTAL = 120;
  const VEHICLES = 3000;
  const WORKERS = 4;
  const SHARD = VEHICLES / WORKERS;
  const [tick, setTick] = useState(0);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [lastTickMs, setLastTickMs] = useState(0);
  const [heapDeltaMB, setHeapDeltaMB] = useState(0);
  const [done, setDone] = useState(false);
  const [dots, setDots] = useState<{ x: number; y: number; s: number }[]>([]);

  useEffect(() => {
    let cancelled = false;
    type Vehicle = { id: number; lat: number; lng: number; speed: number; heading: number; status: number };
    const makeShard = (shardIdx: number, t: number): Vehicle[] => {
      const base = shardIdx * SHARD;
      const list: Vehicle[] = new Array(SHARD);
      for (let i = 0; i < SHARD; i++) {
        const id = base + i;
        list[i] = { id, lat: 37.70 + ((id * 17 + t * 3) % 160) * 0.001, lng: -122.52 + ((id * 29 + t * 5) % 160) * 0.001, speed: 5 + ((id + t) % 45), heading: (id * 13 + t * 7) % 360, status: (id + t) % 3 };
      }
      return list;
    };
    const camCell = createSynchronizable(37.74);
    const cull = (vehicles: Vehicle[]): Float32Array => {
      'worklet';
      const minLat = camCell.getBlocking();
      const maxLat = minLat + 0.08;
      const out = new Float32Array(vehicles.length * 4);
      let c = 0;
      for (let i = 0; i < vehicles.length; i++) {
        const v = vehicles[i];
        if (v.lat >= minLat && v.lat <= maxLat && v.lng >= -122.48 && v.lng <= -122.40) {
          const o = c * 4;
          out[o] = (v.lng + 122.48) / 0.08;
          out[o + 1] = (v.lat - minLat) / 0.08;
          out[o + 2] = v.speed;
          out[o + 3] = v.status;
          c++;
        }
      }
      return out.subarray(0, c * 4);
    };
    const tapTest = (tx: number, ty: number, packed: Float32Array) => {
      'worklet';
      const minLat = camCell.getBlocking();
      let best = 999;
      for (let i = 0; i < packed.length; i += 4) {
        const d = (packed[i] - tx) ** 2 + (packed[i + 1] - ty) ** 2;
        if (d < best) best = d;
      }
      return { minLat, best };
    };

    (async () => {
      const uiRt = createWorkletRuntime({ name: 'fl-ui' });
      const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `fl-w${i}` }));
      await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, cull, makeShard(idx, 0))));
      await new Promise((r) => setTimeout(r, 500));
      if (cancelled) return;
      const heapStart = heapMB();
      const t0 = performance.now();
      for (let t = 1; t <= TOTAL; t++) {
        if (cancelled) return;
        const ts = performance.now();
        camCell.setBlocking(37.72 + (t % 20) * 0.002);
        const vis = await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, cull, makeShard(idx, t))));
        for (let w = 0; w < WORKERS; w++) runOnRuntimeSync(uiRt, tapTest, 0.5, 0.5, vis[w]);
        const te = performance.now();
        const sample = vis[0];
        const next: { x: number; y: number; s: number }[] = [];
        for (let i = 0; i < 40 && i * 4 + 3 < sample.length; i++) {
          next.push({ x: sample[i * 4] * 330, y: sample[i * 4 + 1] * 300, s: sample[i * 4 + 3] });
        }
        setTick(t); setElapsedMs(te - t0); setLastTickMs(te - ts); setHeapDeltaMB(Math.max(0, heapMB() - heapStart)); setDots(next);
        await new Promise((r) => setTimeout(r, 0));
      }
      if (!cancelled) setDone(true);
    })();
    return () => { cancelled = true; };
  }, []);

  const colors = ['#10B981', '#38BDF8', '#F59E0B'];
  return (
    <SafeAreaView style={styles.root}>
      <Hud title="FLEET TRACKER" subtitle="3,000 live vehicles · 4 workers · Synchronizable camera · 4 hit-tests" tick={tick} totalTicks={TOTAL} elapsedMs={elapsedMs} lastTickMs={lastTickMs} heapDeltaMB={heapDeltaMB} done={done} isFrameCore={isFrameCore} />
      <View style={styles.canvasBox}>
        {dots.map((d, i) => (
          <View key={i} style={{ position: 'absolute', left: d.x, top: d.y, width: 7, height: 7, borderRadius: 3.5, backgroundColor: colors[d.s % 3] }} />
        ))}
      </View>
      <DoneBanner done={done} totalTicks={TOTAL} elapsedMs={elapsedMs} isFrameCore={isFrameCore} />
    </SafeAreaView>
  );
}

/* ========================================================================== *
 * 3. AUDIO MIXER (8 stems x Float32Array(2048) PCM + EQ across 4 workers)
 * ========================================================================== */
function AudioMixerDemo({ isFrameCore }: { isFrameCore: boolean }) {
  const TOTAL = 120;
  const STEMS = 8;
  const SAMPLES = 2048;
  const WORKERS = 4;
  const [tick, setTick] = useState(0);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [lastTickMs, setLastTickMs] = useState(0);
  const [heapDeltaMB, setHeapDeltaMB] = useState(0);
  const [done, setDone] = useState(false);
  const [levels, setLevels] = useState<number[]>(Array(STEMS).fill(0.1));

  useEffect(() => {
    let cancelled = false;
    type StemFrame = { stemId: number; pcm: Float32Array; eq: { gain: number; low: number; mid: number; high: number; pan: number; mute: number } };
    const makeBatch = (wIdx: number, t: number): StemFrame[] => {
      const batch: StemFrame[] = [];
      for (let s = wIdx; s < STEMS; s += WORKERS) {
        const pcm = new Float32Array(SAMPLES);
        const phase = t * 0.35 + s * 0.9;
        const amp = 0.25 + ((t + s * 3) % 7) * 0.1;
        for (let i = 0; i < SAMPLES; i++) pcm[i] = amp * Math.sin(phase + i * 0.04 * (s + 1));
        batch.push({ stemId: s, pcm, eq: { gain: 0.8 + (s % 3) * 0.1, low: 1, mid: 0.95, high: 1.05, pan: (s - 3.5) * 0.2, mute: 0 } });
      }
      return batch;
    };
    const gainCell = createSynchronizable(1.0);
    const meter = (batch: StemFrame[]): Float32Array => {
      'worklet';
      const master = gainCell.getBlocking();
      const out = new Float32Array(batch.length * 2);
      for (let b = 0; b < batch.length; b++) {
        const pcm = batch[b].pcm;
        const g = batch[b].eq.gain * master;
        let peak = 0, sq = 0;
        for (let i = 0; i < pcm.length; i++) {
          const v = pcm[i] * g;
          const a = v < 0 ? -v : v;
          if (a > peak) peak = a;
          sq += v * v;
        }
        out[b * 2] = peak;
        out[b * 2 + 1] = Math.sqrt(sq / pcm.length);
      }
      return out;
    };

    (async () => {
      const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `au-w${i}` }));
      await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, meter, makeBatch(idx, 0))));
      await new Promise((r) => setTimeout(r, 500));
      if (cancelled) return;
      const heapStart = heapMB();
      const t0 = performance.now();
      for (let t = 1; t <= TOTAL; t++) {
        if (cancelled) return;
        const ts = performance.now();
        gainCell.setBlocking(0.75 + (t % 10) * 0.025);
        const res = await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, meter, makeBatch(idx, t))));
        const te = performance.now();
        const next = Array(STEMS).fill(0);
        for (let w = 0; w < WORKERS; w++) {
          next[w] = Math.min(1, res[w][0]);
          next[w + WORKERS] = Math.min(1, res[w][2]);
        }
        setTick(t); setElapsedMs(te - t0); setLastTickMs(te - ts); setHeapDeltaMB(Math.max(0, heapMB() - heapStart)); setLevels(next);
        await new Promise((r) => setTimeout(r, 0));
      }
      if (!cancelled) setDone(true);
    })();
    return () => { cancelled = true; };
  }, []);

  const names = ['DRUMS', 'BASS', 'SYNTH', 'VOX', 'KEYS', 'GUIT', 'FX', 'MSTR'];
  return (
    <SafeAreaView style={styles.root}>
      <Hud title="AUDIO MIXER" subtitle="8 stems · 64 KB Float32Array PCM/tick · 4 workers · Synchronizable fader" tick={tick} totalTicks={TOTAL} elapsedMs={elapsedMs} lastTickMs={lastTickMs} heapDeltaMB={heapDeltaMB} done={done} isFrameCore={isFrameCore} />
      <View style={[styles.canvasBox, { flexDirection: 'row', alignItems: 'flex-end', justifyContent: 'space-around', padding: 16 }]}>
        {levels.map((lv, i) => (
          <View key={i} style={{ alignItems: 'center', height: '100%', justifyContent: 'flex-end' }}>
            <View style={{ width: 26, height: 220, backgroundColor: '#1E293B', borderRadius: 6, justifyContent: 'flex-end', overflow: 'hidden' }}>
              <View style={{ width: 26, height: Math.max(8, lv * 220), backgroundColor: lv > 0.8 ? '#EF4444' : lv > 0.55 ? '#F59E0B' : '#10B981', borderRadius: 4 }} />
            </View>
            <Text style={{ color: '#94A3B8', fontSize: 10, fontWeight: '700', marginTop: 6 }}>{names[i]}</Text>
          </View>
        ))}
      </View>
      <DoneBanner done={done} totalTicks={TOTAL} elapsedMs={elapsedMs} isFrameCore={isFrameCore} />
    </SafeAreaView>
  );
}

/* ========================================================================== *
 * 4. VIRTUALIZED FEED (100 pages x 60 freshly mounted row worklets)
 * ========================================================================== */
function VirtualizedFeedDemo({ isFrameCore }: { isFrameCore: boolean }) {
  const TOTAL = 80;
  const ROWS_PER_PAGE = 60;
  const [tick, setTick] = useState(0);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [lastTickMs, setLastTickMs] = useState(0);
  const [heapDeltaMB, setHeapDeltaMB] = useState(0);
  const [done, setDone] = useState(false);
  const [feedRows, setFeedRows] = useState<{ id: number; opacity: number; scale: number }[]>([]);

  useEffect(() => {
    let cancelled = false;
    const clamp01 = (v: number) => { 'worklet'; return v < 0 ? 0 : v > 1 ? 1 : v; };
    const easeOut = (t: number) => { 'worklet'; const u = 1 - clamp01(t); return 1 - u * u * u; };
    const lerp = (a: number, b: number, t: number) => { 'worklet'; return a + (b - a) * t; };
    const computeOpacity = (sy: number, top: number) => { 'worklet'; return easeOut((sy - top + 400) / 400); };
    const computeScale = (sy: number, top: number) => { 'worklet'; return lerp(0.92, 1.0, computeOpacity(sy, top)); };
    const makeRow = (id: number, top: number, meta: { tag: string; accent: number }) => (sy: number) => {
      'worklet';
      return computeOpacity(sy, top) + computeScale(sy, top) + meta.accent * 0.01 + (id % 5) * 0.001;
    };

    (async () => {
      const rt = createWorkletRuntime({ name: 'feed-rt' });
      await runOnRuntimeAsync(rt, makeRow(0, 0, { tag: 'w', accent: 1 }), 100);
      await new Promise((r) => setTimeout(r, 500));
      if (cancelled) return;
      const heapStart = heapMB();
      const t0 = performance.now();
      for (let page = 1; page <= TOTAL; page++) {
        if (cancelled) return;
        const ts = performance.now();
        const sy = page * 600;
        const batch: Promise<number>[] = new Array(ROWS_PER_PAGE);
        for (let r = 0; r < ROWS_PER_PAGE; r++) {
          const id = page * ROWS_PER_PAGE + r;
          batch[r] = runOnRuntimeAsync(rt, makeRow(id, id * 72, { tag: `row-${id}`, accent: r % 4 }), sy);
        }
        const res = await Promise.all(batch);
        const te = performance.now();
        const visible = [];
        for (let r = 0; r < 10; r++) {
          visible.push({ id: page * ROWS_PER_PAGE + r, opacity: Math.min(1, Math.max(0.4, res[r] - 0.9)), scale: 0.95 + (r % 5) * 0.01 });
        }
        setTick(page); setElapsedMs(te - t0); setLastTickMs(te - ts); setHeapDeltaMB(Math.max(0, heapMB() - heapStart)); setFeedRows(visible);
        await new Promise((r) => setTimeout(r, 0));
      }
      if (!cancelled) setDone(true);
    })();
    return () => { cancelled = true; };
  }, []);

  return (
    <SafeAreaView style={styles.root}>
      <Hud title="VIRTUALIZED FEED" subtitle="60 fresh row closures/page · shared helper worklet graph · 4,800 rows" tick={tick} totalTicks={TOTAL} elapsedMs={elapsedMs} lastTickMs={lastTickMs} heapDeltaMB={heapDeltaMB} done={done} isFrameCore={isFrameCore} />
      <View style={styles.canvasBox}>
        {feedRows.map((r) => (
          <View key={r.id} style={styles.feedRow}>
            <Text style={styles.feedId}>#{r.id}</Text>
            <View style={{ flex: 1, height: 8, backgroundColor: '#1E293B', borderRadius: 4, overflow: 'hidden' }}>
              <View style={{ width: `${Math.round(r.opacity * 100)}%`, height: 8, backgroundColor: isFrameCore ? '#10B981' : '#F59E0B' }} />
            </View>
            <Text style={styles.feedMeta}>scale {r.scale.toFixed(2)}</Text>
          </View>
        ))}
      </View>
      <DoneBanner done={done} totalTicks={TOTAL} elapsedMs={elapsedMs} isFrameCore={isFrameCore} />
    </SafeAreaView>
  );
}

export default function ShowcaseApp() {
  const version: string = require('react-native-worklets/package.json').version;
  const isFrameCore = version.includes('frame-core');
  const [mode, setMode] = useState<Mode | null>(null);

  useEffect(() => {
    fetch('http://127.0.0.1:8099/mode')
      .then((r) => r.text())
      .then((t) => setMode((t.trim() as Mode) || 'collab-canvas'))
      .catch(() => setMode('collab-canvas'));
  }, []);

  if (!mode) return <SafeAreaView style={styles.root} />;
  if (mode === 'fleet-tracker') return <FleetTrackerDemo isFrameCore={isFrameCore} />;
  if (mode === 'audio-mixer') return <AudioMixerDemo isFrameCore={isFrameCore} />;
  if (mode === 'virtualized-feed') return <VirtualizedFeedDemo isFrameCore={isFrameCore} />;
  return <CollabCanvasDemo isFrameCore={isFrameCore} />;
}

const styles = StyleSheet.create({
  root: { flex: 1, backgroundColor: '#0B0F17', paddingHorizontal: 14, paddingTop: 8 },
  header: { alignItems: 'center', marginBottom: 10 },
  badge: { borderWidth: 1.5, borderRadius: 8, paddingHorizontal: 12, paddingVertical: 4, marginBottom: 4 },
  badgeText: { fontSize: 13, fontWeight: '800', letterSpacing: 0.8 },
  subtitle: { color: '#94A3B8', fontSize: 10.5 },
  progressSection: { marginBottom: 10 },
  progressLabels: { flexDirection: 'row', justifyContent: 'space-between', alignItems: 'baseline', marginBottom: 4 },
  progressTitle: { color: '#F8FAFC', fontSize: 15, fontWeight: '700' },
  timer: { fontSize: 22, fontWeight: '800', fontVariant: ['tabular-nums'] },
  progressTrack: { height: 10, backgroundColor: '#1E293B', borderRadius: 5, overflow: 'hidden' },
  progressFill: { height: 10, borderRadius: 5 },
  kpiRow: { flexDirection: 'row', gap: 6, marginBottom: 10 },
  kpiCard: { flex: 1, backgroundColor: '#111827', borderRadius: 8, paddingVertical: 8, paddingHorizontal: 6, alignItems: 'center', borderWidth: 1, borderColor: '#1F2937' },
  kpiLabel: { color: '#64748B', fontSize: 9, fontWeight: '700', marginBottom: 2 },
  kpiValue: { color: '#F8FAFC', fontSize: 14, fontWeight: '800', fontVariant: ['tabular-nums'] },
  canvasBox: { height: 320, backgroundColor: '#111827', borderRadius: 10, borderWidth: 1, borderColor: '#1F2937', overflow: 'hidden', padding: 8 },
  feedRow: { flexDirection: 'row', alignItems: 'center', gap: 10, paddingVertical: 6, borderBottomWidth: StyleSheet.hairlineWidth, borderBottomColor: '#1E293B' },
  feedId: { color: '#E2E8F0', fontSize: 11, fontWeight: '700', width: 46, fontVariant: ['tabular-nums'] },
  feedMeta: { color: '#94A3B8', fontSize: 10, width: 62, textAlign: 'right', fontVariant: ['tabular-nums'] },
  doneBanner: { marginTop: 12, borderRadius: 10, paddingVertical: 10, paddingHorizontal: 12, alignItems: 'center' },
  doneText: { color: '#0B0F17', fontSize: 12.5, fontWeight: '900' },
});
