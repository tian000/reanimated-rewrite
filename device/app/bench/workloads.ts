/**
 * Device workloads on the upstream react-native-worklets API. Same matrix and
 * payloads as the host harness (src/workloads), so results compare across
 * levels. Inputs for "fresh" cases are pre-built in pools outside the timer.
 */
import {
  createSerializable,
  createSynchronizable,
  createWorkletRuntime,
  runOnRuntimeAsync,
  runOnRuntimeSync,
  type WorkletRuntime,
} from 'react-native-worklets';

import { distribution, type Distribution } from '../../../src/harness/stats';
import { mixedPayload, tinyCapture, wideObject } from '../../../src/workloads/payloads';

export interface DeviceRecordBody {
  workload: { id: string; kind: 'latency' | 'scenario'; mode?: 'sync' | 'async'; captures?: 'fresh' | 'reused' | 'none'; description: string };
  method: { warmupSamples: number; samples: number; opsPerSample: number; timer: string };
  msPerOp: Distribution | null;
  rawSampleMs: number[];
  metrics: Record<string, number>;
  notes: string[];
}

export interface RunOptions {
  samples: number;
  warmup: number;
  only?: string[];
}

const SYNC_OPS = 10;
const ASYNC_OPS = 1;

const noop = () => {
  'worklet';
};
const echo = (value: unknown) => {
  'worklet';
  return value;
};
const captureWorklet = (value: unknown) => () => {
  'worklet';
  return value;
};
const captureVoidWorklet = (value: unknown) => () => {
  'worklet';
  return value !== undefined ? 1 : 0;
};
const consumeOnly = (value: unknown) => {
  'worklet';
  return value !== undefined ? 1 : 0;
};
const sumWideObject = (obj: Record<string, number>) => {
  'worklet';
  let sum = 0;
  for (const k in obj) {
    sum += obj[k];
  }
  return sum;
};

type Op = { work: (...args: any[]) => unknown; args: unknown[] };

interface Latency {
  id: string;
  mode: 'sync' | 'async';
  captures: 'fresh' | 'reused' | 'none';
  description: string;
  /** Build all inputs for `count` operations before timing. */
  prepare(count: number): (i: number) => Op;
}

function matrix(): Latency[] {
  const out: Latency[] = [];
  for (const mode of ['sync', 'async'] as const) {
    const L = (id: string, captures: Latency['captures'], description: string, prepare: Latency['prepare']) =>
      out.push({ id: `${mode}/${id}/${captures}`, mode, captures, description, prepare });

    L('noop', 'none', 'Empty worklet, no arguments. Fixed per-call cost.', () => () => ({ work: noop, args: [] }));
    L('tiny-capture', 'fresh', 'New one-number capture per call.', (n) => {
      const pool = Array.from({ length: n }, (_, i) => captureWorklet(tinyCapture(i).value));
      return (i) => ({ work: pool[i], args: [] });
    });
    for (const captures of ['fresh', 'reused'] as const) {
      L('arguments-roundtrip', captures, 'Mixed payload passed as an argument and returned.', (n) => {
        const reused = mixedPayload(1);
        const pool = captures === 'fresh' ? Array.from({ length: n }, (_, i) => mixedPayload(1000 + i)) : [];
        return (i) => ({ work: echo, args: [captures === 'fresh' ? pool[i] : reused] });
      });
      L('closure-roundtrip', captures, 'Mixed payload captured by the worklet and returned.', (n) => {
        const reused = captureWorklet(mixedPayload(2));
        const pool = captures === 'fresh' ? Array.from({ length: n }, (_, i) => captureWorklet(mixedPayload(5000 + i))) : [];
        return (i) => ({ work: captures === 'fresh' ? pool[i] : reused, args: [] });
      });
      L('wide-object', captures, '256-key flat object passed as an argument and returned.', (n) => {
        const reused = wideObject(256, 1);
        const pool = captures === 'fresh' ? Array.from({ length: n }, (_, i) => wideObject(256, 1000 + i)) : [];
        return (i) => ({ work: echo, args: [captures === 'fresh' ? pool[i] : reused] });
      });
    }
    if (mode === 'sync') {
      L('wide-object-read-all', 'fresh', '256-key flat object passed as argument, all 256 keys read on worker.', (n) => {
        const pool = Array.from({ length: n }, (_, i) => wideObject(256, 2000 + i));
        return (i) => ({ work: sumWideObject, args: [pool[i]] });
      });
    }
  }
  return out;
}

interface PhaseBench {
  id: string;
  description: string;
  opsPerSample: number;
  prepare(count: number): (i: number) => void;
}

function phaseBenchmarks(rt: WorkletRuntime): PhaseBench[] {
  return [
    {
      id: 'phase/encode-mixed-fresh',
      description: 'RN-side createSerializable(fresh mixedPayload) only.',
      opsPerSample: SYNC_OPS,
      prepare(n) {
        const pool = Array.from({ length: n }, (_, i) => mixedPayload(7000 + i));
        return (i) => {
          createSerializable(pool[i]);
        };
      },
    },
    {
      id: 'phase/encode-wide-fresh',
      description: 'RN-side createSerializable(fresh 256-key object) only.',
      opsPerSample: SYNC_OPS,
      prepare(n) {
        const pool = Array.from({ length: n }, (_, i) => wideObject(256, 7000 + i));
        return (i) => {
          createSerializable(pool[i]);
        };
      },
    },
    {
      id: 'phase/encode-tiny-worklet-fresh',
      description: 'RN-side createSerializable(fresh 1-number capture worklet) only.',
      opsPerSample: SYNC_OPS,
      prepare(n) {
        const pool = Array.from({ length: n }, (_, i) => captureWorklet(tinyCapture(7000 + i).value));
        return (i) => {
          createSerializable(pool[i]);
        };
      },
    },
    {
      id: 'phase/sync-mixed-fresh-oneway',
      description: 'runOnRuntimeSync with fresh mixedPayload arg, returning primitive 1 (isolates RN->Worker).',
      opsPerSample: SYNC_OPS,
      prepare(n) {
        const pool = Array.from({ length: n }, (_, i) => mixedPayload(9000 + i));
        return (i) => {
          runOnRuntimeSync(rt, consumeOnly, pool[i]);
        };
      },
    },
    {
      id: 'phase/sync-closure-reused-oneway',
      description: 'runOnRuntimeSync with reused mixedPayload closure returning 1 (isolates RN->Worker vs return).',
      opsPerSample: SYNC_OPS,
      prepare() {
        const reused = captureVoidWorklet(mixedPayload(3));
        return () => {
          runOnRuntimeSync(rt, reused);
        };
      },
    },
  ];
}

function runPhase(b: PhaseBench, opts: RunOptions): DeviceRecordBody {
  const ops = b.opsPerSample;
  const total = (opts.warmup + opts.samples) * ops;
  const step = b.prepare(total);
  const raw: number[] = [];
  let k = 0;
  for (let s = 0; s < opts.warmup + opts.samples; s++) {
    const start = performance.now();
    for (let i = 0; i < ops; i++) {
      step(k++);
    }
    const elapsed = performance.now() - start;
    if (s >= opts.warmup) raw.push(elapsed);
  }
  return {
    workload: { id: b.id, kind: 'latency', mode: 'sync', captures: 'fresh', description: b.description },
    method: { warmupSamples: opts.warmup, samples: opts.samples, opsPerSample: ops, timer: 'performance.now' },
    msPerOp: distribution(raw.map((ms) => ms / ops)),
    rawSampleMs: raw,
    metrics: {},
    notes: [`Each sample is ${ops} calls; isolates a single serialization/crossing phase.`],
  };
}

async function runLatency(rt: WorkletRuntime, w: Latency, opts: RunOptions): Promise<DeviceRecordBody> {
  const ops = w.mode === 'sync' ? SYNC_OPS : ASYNC_OPS;
  const total = (opts.warmup + opts.samples) * ops;
  const next = w.prepare(total);
  const raw: number[] = [];
  let k = 0;
  for (let s = 0; s < opts.warmup + opts.samples; s++) {
    const start = performance.now();
    if (w.mode === 'sync') {
      for (let i = 0; i < ops; i++) {
        const { work, args } = next(k++);
        runOnRuntimeSync(rt, work, ...args);
      }
    } else {
      for (let i = 0; i < ops; i++) {
        const { work, args } = next(k++);
        await runOnRuntimeAsync(rt, work, ...args);
      }
    }
    const elapsed = performance.now() - start;
    if (s >= opts.warmup) raw.push(elapsed);
  }
  return {
    workload: { id: w.id, kind: 'latency', mode: w.mode, captures: w.captures, description: w.description },
    method: { warmupSamples: opts.warmup, samples: opts.samples, opsPerSample: ops, timer: 'performance.now' },
    msPerOp: distribution(raw.map((ms) => ms / ops)),
    rawSampleMs: raw,
    metrics: {},
    notes: [
      w.mode === 'sync' ? `Each sample is ${ops} runOnRuntimeSync calls; the distribution describes batch averages.` : 'Each sample is one runOnRuntimeAsync call with one request outstanding.',
      'Fresh inputs are pre-built in a pool before timing.',
    ],
  };
}

function heapBytes(): number {
  const stats = (globalThis as { HermesInternal?: { getInstrumentedStats?: () => Record<string, number> } }).HermesInternal?.getInstrumentedStats?.();
  return stats?.js_heapSize ?? NaN;
}

function gc() {
  (globalThis as { gc?: () => void }).gc?.();
}

async function scenarios(rt: WorkletRuntime, wanted: (id: string) => boolean): Promise<DeviceRecordBody[]> {
  const out: DeviceRecordBody[] = [];
  const scenario = (id: string, description: string, metrics: Record<string, number>, notes: string[]): DeviceRecordBody => ({
    workload: { id, kind: 'scenario', description },
    method: { warmupSamples: 0, samples: 1, opsPerSample: 1, timer: 'performance.now' },
    msPerOp: null,
    rawSampleMs: [],
    metrics,
    notes,
  });

  if (wanted('scenario/closure-churn-retention')) {
    gc();
    const before = heapBytes();
    const start = performance.now();
    for (let i = 0; i < 20_000; i++) {
      await runOnRuntimeAsync(rt, captureWorklet({ i, label: `item-${i}`, list: [i, i + 1] }));
    }
    const elapsed = performance.now() - start;
    gc();
    out.push(
      scenario(
        'scenario/closure-churn-retention',
        'Family 1 (leaks): 20,000 one-shot worklets with fresh captures, then GC. Reports RN-runtime heap growth.',
        { calls: 20_000, totalMs: elapsed, rnHeapBefore: before, rnHeapAfter: heapBytes(), rnHeapDeltaBytes: heapBytes() - before },
        ['Heap is the React Native runtime only (Hermes js_heapSize); native memory and the worker runtime are not included.', typeof (globalThis as { gc?: unknown }).gc === 'function' ? 'GC forced.' : 'gc() unavailable; heap numbers include garbage.']
      )
    );
  }

  if (wanted('scenario/shared-write-storm')) {
    const cell = createSynchronizable(0);
    const read = () => {
      'worklet';
      return cell.getBlocking();
    };
    let stale = 0;
    const start = performance.now();
    for (let i = 1; i <= 100_000; i++) {
      cell.setBlocking(i);
      if (i % 1000 === 0 && runOnRuntimeSync(rt, read) !== i) stale++;
    }
    const elapsed = performance.now() - start;
    out.push(
      scenario(
        'scenario/shared-write-storm',
        'Family 2: 100,000 setBlocking writes to a Synchronizable from RN, a worklet reading it every 1,000 writes.',
        { writes: 100_000, totalMs: elapsed, nsPerWriteIncludingReads: (elapsed * 1e6) / 100_000, staleReads: stale },
        ['staleReads must be 0.']
      )
    );
  }

  if (wanted('scenario/error-containment')) {
    const thrower = (msg: string) => {
      'worklet';
      throw new TypeError(msg);
    };
    const double = (n: number) => {
      'worklet';
      return n * 2;
    };
    let intact = 0;
    let healthy = 0;
    for (let i = 0; i < 1000; i++) {
      try {
        await runOnRuntimeAsync(rt, thrower, 'boom');
      } catch (e) {
        if (e instanceof Error && e.message.includes('boom')) intact++;
      }
      if ((await runOnRuntimeAsync(rt, double, i)) === i * 2) healthy++;
    }
    out.push(
      scenario('scenario/error-containment', 'Family 5: 1,000 throwing worklets interleaved with normal ones.', { errorsIntact: intact, healthyAfterError: healthy }, ['Both should be 1000.'])
    );
  }

  if (wanted('scenario/mandelbrot-tiles')) {
    // Tile-based Mandelbrot zoom: 8 frames x 256x256 split into 16 tiles (64x64 Uint8Array),
    // comparing 1-worker sequential vs 4-worker parallel fan-out.
    const WIDTH = 256;
    const HEIGHT = 256;
    const TILE = 64;
    const TILES_X = WIDTH / TILE;
    const TILES_Y = HEIGHT / TILE;
    const FRAMES = 8;
    const MAX_ITER = 64;

    type TileSpec = {
      x0: number;
      y0: number;
      tw: number;
      th: number;
      minRe: number;
      minIm: number;
      stepRe: number;
      stepIm: number;
      maxIter: number;
    };

    const renderTile = (spec: TileSpec): Uint8Array => {
      'worklet';
      const { x0, y0, tw, th, minRe, minIm, stepRe, stepIm, maxIter } = spec;
      const outBuf = new Uint8Array(tw * th);
      let idx = 0;
      for (let py = 0; py < th; py++) {
        const ci = minIm + (y0 + py) * stepIm;
        for (let px = 0; px < tw; px++) {
          const cr = minRe + (x0 + px) * stepRe;
          let zr = 0.0;
          let zi = 0.0;
          let iter = 0;
          while (zr * zr + zi * zi <= 4.0 && iter < maxIter) {
            const nextZr = zr * zr - zi * zi + cr;
            zi = 2.0 * zr * zi + ci;
            zr = nextZr;
            iter++;
          }
          outBuf[idx++] = iter;
        }
      }
      return outBuf;
    };

    const makeFrameSpecs = (frameIdx: number): TileSpec[] => {
      const zoom = Math.pow(0.82, frameIdx);
      const cx = -0.743643887037151;
      const cy = 0.13182590420533;
      const spanRe = 2.8 * zoom;
      const spanIm = 2.4 * zoom;
      const minRe = cx - spanRe * 0.5;
      const minIm = cy - spanIm * 0.5;
      const stepRe = spanRe / WIDTH;
      const stepIm = spanIm / HEIGHT;
      const specs: TileSpec[] = [];
      for (let ty = 0; ty < TILES_Y; ty++) {
        for (let tx = 0; tx < TILES_X; tx++) {
          specs.push({ x0: tx * TILE, y0: ty * TILE, tw: TILE, th: TILE, minRe, minIm, stepRe, stepIm, maxIter: MAX_ITER });
        }
      }
      return specs;
    };

    const sumTile = (buf: Uint8Array): number => {
      if (buf.length !== TILE * TILE) throw new Error(`mandelbrot-tiles bad tile length: ${buf.length}`);
      let s = 0;
      for (let i = 0; i < buf.length; i++) s = (s + buf[i]) | 0;
      return s;
    };

    const allFrames = Array.from({ length: FRAMES }, (_, f) => makeFrameSpecs(f));
    const WORKERS = 4;
    const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `mandelbrot-w${i}` }));

    // Warm up
    await runOnRuntimeAsync(rt, renderTile, allFrames[0][0]);
    await Promise.all(workers.map((w) => runOnRuntimeAsync(w, renderTile, allFrames[0][0])));

    gc();
    const heapBefore = heapBytes();

    // 1-worker sequential
    let seqChecksum = 0;
    const seqStart = performance.now();
    for (let f = 0; f < FRAMES; f++) {
      for (const spec of allFrames[f]) {
        const tile = await runOnRuntimeAsync(rt, renderTile, spec);
        seqChecksum = (seqChecksum + sumTile(tile)) | 0;
      }
    }
    const seqMs = performance.now() - seqStart;

    // 4-worker parallel fan-out
    let parChecksum = 0;
    const parStart = performance.now();
    for (let f = 0; f < FRAMES; f++) {
      const tiles = await Promise.all(
        allFrames[f].map((spec, idx) => runOnRuntimeAsync(workers[idx % WORKERS], renderTile, spec))
      );
      for (const tile of tiles) parChecksum = (parChecksum + sumTile(tile)) | 0;
    }
    const parMs = performance.now() - parStart;

    gc();
    const heapAfter = heapBytes();
    const totalPixels = FRAMES * WIDTH * HEIGHT;
    const checksumOk = seqChecksum !== 0 && seqChecksum === parChecksum ? 1 : 0;

    out.push(
      scenario(
        'scenario/mandelbrot-tiles',
        'Tile-based Mandelbrot zoom (8 frames x 256x256, 16x 64x64 Uint8Array tiles): 1-worker sequential vs 4-worker parallel.',
        {
          frames: FRAMES,
          tilesPerFrame: TILES_X * TILES_Y,
          pixelsPerFrame: WIDTH * HEIGHT,
          singleWorkerMs: seqMs,
          parallel4WorkersMs: parMs,
          parallelSpeedup: seqMs / parMs,
          megapixelsPerSecSingle: (totalPixels / 1e6) / (seqMs / 1000),
          megapixelsPerSecParallel: (totalPixels / 1e6) / (parMs / 1000),
          checksumOk,
          rnHeapDeltaBytes: heapAfter - heapBefore,
        },
        ['Exercises parallel WorkletRuntime fan-out and Uint8Array tile transfer across runtimes. checksumOk must be 1.']
      )
    );
  }

  if (wanted('scenario/live-trading-grid')) {
    // 60 ticks x 100 instruments (L2 orderbook deltas + 64-key wide state objects),
    // sharded across 4 parallel worker runtimes returning Float32Array(25 * 5) summaries,
    // plus Synchronizable tick commit + 4 synchronous crosshair hover queries per tick.
    const TICKS = 60;
    const INSTRUMENTS = 100;
    const WORKERS = 4;
    const SHARD_SIZE = INSTRUMENTS / WORKERS;

    const feeSchedule = {
      makerBps: 1.5,
      takerBps: 4.5,
      alertSpreadBps: 12.0,
      tiers: { retail: 1.0, pro: 0.7, mm: 0.35 },
    };

    type OrderbookItem = {
      state: Record<string, number | string>;
      bids: [number, number][];
      asks: [number, number][];
    };

    const makeState = (instId: number, tick: number): Record<string, number | string> => ({
      id: instId,
      symbol: `ASSET${instId}-PERP`,
      venue: instId % 2 === 0 ? 'PERP_A' : 'PERP_B',
      tick,
      mid: 100 + instId * 7.25 + ((tick * 13 + instId) % 17) * 0.05,
      spreadLimitBps: 10 + (instId % 8),
      openInterest: 100000 + instId * 4321 + tick * 19,
      fundingBps: ((instId + tick) % 9) - 4,
    });

    const makeShardDelta = (shardIdx: number, tick: number): OrderbookItem[] => {
      const base = shardIdx * SHARD_SIZE;
      const items: OrderbookItem[] = new Array(SHARD_SIZE);
      for (let i = 0; i < SHARD_SIZE; i++) {
        const id = base + i;
        const mid = 100 + id * 7.25 + ((tick * 13 + id) % 17) * 0.05;
        items[i] = {
          state: makeState(id, tick),
          bids: [
            [mid - 0.02, 12 + (tick % 5)],
            [mid - 0.05, 25 + (id % 7)],
            [mid - 0.09, 40],
            [mid - 0.14, 60],
            [mid - 0.21, 90],
          ],
          asks: [
            [mid + 0.02, 11 + (id % 4)],
            [mid + 0.06, 28 + (tick % 6)],
            [mid + 0.11, 45],
            [mid + 0.17, 65],
            [mid + 0.25, 95],
          ],
        };
      }
      return items;
    };

    const processShard = (items: OrderbookItem[]): Float32Array => {
      'worklet';
      const n = items.length;
      const outBuf = new Float32Array(n * 5);
      const alertLimit = feeSchedule.alertSpreadBps;
      const taker = feeSchedule.takerBps;
      for (let i = 0; i < n; i++) {
        const it = items[i];
        const st = it.state;
        const bids = it.bids;
        const asks = it.asks;
        const bestBid = bids[0][0];
        const bestAsk = asks[0][0];
        const mid = (bestBid + bestAsk) * 0.5;
        const spreadBps = ((bestAsk - bestBid) / mid) * 10000.0;
        let num = 0.0;
        let den = 0.0;
        for (let l = 0; l < 5; l++) {
          num += bids[l][0] * bids[l][1] + asks[l][0] * asks[l][1];
          den += bids[l][1] + asks[l][1];
        }
        const vwap = num / den;
        const alert = spreadBps + taker > (st.spreadLimitBps as number) + alertLimit ? 1.0 : 0.0;
        const o = i * 5;
        outBuf[o] = bestBid;
        outBuf[o + 1] = bestAsk;
        outBuf[o + 2] = spreadBps;
        outBuf[o + 3] = vwap;
        outBuf[o + 4] = alert;
      }
      return outBuf;
    };

    const tickCell = createSynchronizable(0);
    const hoverQuery = (instIdx: number, summary: Float32Array) => {
      'worklet';
      const tick = tickCell.getBlocking();
      const o = instIdx * 5;
      return { tick, spreadBps: summary[o + 2], vwap: summary[o + 3] };
    };

    const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `trader-w${i}` }));
    await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, processShard, makeShardDelta(idx, 0))));

    gc();
    const heapBefore = heapBytes();

    let staleSyncReads = 0;
    let checksum = 0;
    const start = performance.now();
    for (let tick = 1; tick <= TICKS; tick++) {
      const summaries = await Promise.all(
        workers.map((w, idx) => runOnRuntimeAsync(w, processShard, makeShardDelta(idx, tick)))
      );
      tickCell.setBlocking(tick);
      for (let w = 0; w < WORKERS; w++) {
        const f32 = summaries[w];
        if (f32.length !== SHARD_SIZE * 5) throw new Error(`live-trading-grid bad summary len: ${f32.length}`);
        const hover = runOnRuntimeSync(rt, hoverQuery, tick % SHARD_SIZE, f32);
        if (hover.tick !== tick) staleSyncReads++;
        checksum += Math.round(hover.vwap * 100);
      }
    }
    const totalMs = performance.now() - start;

    gc();
    const heapAfter = heapBytes();
    const checksumOk = checksum > 0 && staleSyncReads === 0 ? 1 : 0;

    out.push(
      scenario(
        'scenario/live-trading-grid',
        'Live Trading Grid: 60 ticks x 100 instruments (L2 orderbook + 64-key wide state) across 4 workers + Float32Array summaries + 240 sync crosshair queries.',
        {
          ticks: TICKS,
          instruments: INSTRUMENTS,
          totalMs,
          msPerTick: totalMs / TICKS,
          ticksPerSec: TICKS / (totalMs / 1000),
          syncQueries: TICKS * WORKERS,
          staleSyncReads,
          checksumOk,
          rnHeapDeltaBytes: heapAfter - heapBefore,
        },
        ['Target < 16.67 ms/tick for 60 Hz. staleSyncReads must be 0, checksumOk must be 1.']
      )
    );
  }

  if (wanted('scenario/collab-canvas')) {
    // 60 ticks x 30 remote users pushing nested scene-graph patches across 4 parallel workers
    // returning Float32Array dirty rects + Synchronizable version + 4 sync cursor hit-tests/tick.
    const TICKS = 60;
    const USERS = 30;
    const NODES_PER_USER = 4;
    const WORKERS = 4;

    const palette = {
      gridSize: 16,
      snapTolerance: 4,
      colors: ['#38BDF8', '#34D399', '#F472B6', '#FBBF24'],
    };

    type CanvasPatch = {
      userId: number;
      cursorX: number;
      cursorY: number;
      nodes: { id: number; x: number; y: number; w: number; h: number; rot: number; opacity: number }[];
    };

    const makePatches = (shardIdx: number, tick: number): CanvasPatch[] => {
      const patches: CanvasPatch[] = [];
      for (let u = shardIdx; u < USERS; u += WORKERS) {
        const nodes = new Array(NODES_PER_USER);
        for (let k = 0; k < NODES_PER_USER; k++) {
          const id = u * 10 + k;
          nodes[k] = {
            id,
            x: ((id * 37 + tick * 5) % 800),
            y: ((id * 53 + tick * 3) % 600),
            w: 40 + (id % 60),
            h: 30 + (id % 50),
            rot: ((tick + id) % 360) * 0.01745,
            opacity: 0.5 + ((id % 5) * 0.1),
          };
        }
        patches.push({
          userId: u,
          cursorX: (u * 29 + tick * 7) % 800,
          cursorY: (u * 41 + tick * 4) % 600,
          nodes,
        });
      }
      return patches;
    };

    const mergePatches = (patches: CanvasPatch[]): Float32Array => {
      'worklet';
      const grid = palette.gridSize;
      const outBuf = new Float32Array(patches.length * 4);
      for (let i = 0; i < patches.length; i++) {
        const p = patches[i];
        let minX = p.cursorX;
        let minY = p.cursorY;
        let maxX = p.cursorX;
        let maxY = p.cursorY;
        const nodes = p.nodes;
        for (let k = 0; k < nodes.length; k++) {
          const nd = nodes[k];
          const sx = Math.round(nd.x / grid) * grid;
          const sy = Math.round(nd.y / grid) * grid;
          if (sx < minX) minX = sx;
          if (sy < minY) minY = sy;
          if (sx + nd.w > maxX) maxX = sx + nd.w;
          if (sy + nd.h > maxY) maxY = sy + nd.h;
        }
        const o = i * 4;
        outBuf[o] = minX;
        outBuf[o + 1] = minY;
        outBuf[o + 2] = maxX - minX;
        outBuf[o + 3] = maxY - minY;
      }
      return outBuf;
    };

    const revCell = createSynchronizable(0);
    const hitTest = (qx: number, qy: number, rects: Float32Array) => {
      'worklet';
      const rev = revCell.getBlocking();
      let hits = 0;
      for (let i = 0; i < rects.length; i += 4) {
        const rx = rects[i];
        const ry = rects[i + 1];
        if (qx >= rx && qx <= rx + rects[i + 2] && qy >= ry && qy <= ry + rects[i + 3]) hits++;
      }
      return { rev, hits };
    };

    const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `canvas-w${i}` }));
    await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, mergePatches, makePatches(idx, 0))));

    gc();
    const heapBefore = heapBytes();
    let staleSyncReads = 0;
    let checksum = 0;
    const start = performance.now();
    for (let tick = 1; tick <= TICKS; tick++) {
      const dirtyRects = await Promise.all(
        workers.map((w, idx) => runOnRuntimeAsync(w, mergePatches, makePatches(idx, tick)))
      );
      revCell.setBlocking(tick);
      for (let w = 0; w < WORKERS; w++) {
        const res = runOnRuntimeSync(rt, hitTest, (tick * 19 + w * 97) % 800, (tick * 23 + w * 61) % 600, dirtyRects[w]);
        if (res.rev !== tick) staleSyncReads++;
        checksum += res.hits + dirtyRects[w].length;
      }
    }
    const totalMs = performance.now() - start;
    gc();
    const heapAfter = heapBytes();
    out.push(
      scenario(
        'scenario/collab-canvas',
        'Multiplayer Collaborative Canvas: 60 ticks x 30 users (120 nested nodes/tick) across 4 workers + Float32Array dirty rects + 240 sync hit-tests.',
        {
          ticks: TICKS,
          users: USERS,
          totalMs,
          msPerTick: totalMs / TICKS,
          ticksPerSec: TICKS / (totalMs / 1000),
          syncQueries: TICKS * WORKERS,
          staleSyncReads,
          checksumOk: checksum > 0 && staleSyncReads === 0 ? 1 : 0,
          rnHeapDeltaBytes: heapAfter - heapBefore,
        },
        ['Target < 16.67 ms/tick for 60 Hz. staleSyncReads must be 0, checksumOk must be 1.']
      )
    );
  }

  if (wanted('scenario/fleet-tracker')) {
    // 60 ticks x 2,000 moving vehicles (6 natural fields) sharded across 4 parallel workers
    // culling against a Synchronizable viewport into Float32Array visible markers + 4 sync tap hit-tests/tick.
    const TICKS = 60;
    const VEHICLES = 2000;
    const WORKERS = 4;
    const SHARD = VEHICLES / WORKERS;

    type Vehicle = { id: number; lat: number; lng: number; speed: number; heading: number; status: number };

    const makeFleetShard = (shardIdx: number, tick: number): Vehicle[] => {
      const base = shardIdx * SHARD;
      const list: Vehicle[] = new Array(SHARD);
      for (let i = 0; i < SHARD; i++) {
        const id = base + i;
        list[i] = {
          id,
          lat: 37.70 + ((id * 17 + tick * 3) % 160) * 0.001,
          lng: -122.52 + ((id * 29 + tick * 5) % 160) * 0.001,
          speed: 5 + ((id + tick) % 45),
          heading: (id * 13 + tick * 7) % 360,
          status: (id + tick) % 3,
        };
      }
      return list;
    };

    const viewportLatCell = createSynchronizable(37.74);

    const cullShard = (vehicles: Vehicle[]): Float32Array => {
      'worklet';
      const minLat = viewportLatCell.getBlocking();
      const maxLat = minLat + 0.08;
      const minLng = -122.48;
      const maxLng = -122.40;
      const outBuf = new Float32Array(vehicles.length * 4);
      let count = 0;
      for (let i = 0; i < vehicles.length; i++) {
        const v = vehicles[i];
        if (v.lat >= minLat && v.lat <= maxLat && v.lng >= minLng && v.lng <= maxLng) {
          const o = count * 4;
          outBuf[o] = (v.lng - minLng) / 0.08;
          outBuf[o + 1] = (v.lat - minLat) / 0.08;
          outBuf[o + 2] = v.speed;
          outBuf[o + 3] = v.status;
          count++;
        }
      }
      return outBuf.subarray(0, count * 4);
    };

    const tapHitTest = (tx: number, ty: number, packed: Float32Array) => {
      'worklet';
      const minLat = viewportLatCell.getBlocking();
      let bestDist = 999;
      for (let i = 0; i < packed.length; i += 4) {
        const dx = packed[i] - tx;
        const dy = packed[i + 1] - ty;
        const d = dx * dx + dy * dy;
        if (d < bestDist) bestDist = d;
      }
      return { minLat, bestDist, visible: packed.length >> 2 };
    };

    const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `fleet-w${i}` }));
    await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, cullShard, makeFleetShard(idx, 0))));

    gc();
    const heapBefore = heapBytes();
    let staleSyncReads = 0;
    let totalVisible = 0;
    const start = performance.now();
    for (let tick = 1; tick <= TICKS; tick++) {
      const camLat = 37.72 + (tick % 20) * 0.002;
      viewportLatCell.setBlocking(camLat);
      const visibleShards = await Promise.all(
        workers.map((w, idx) => runOnRuntimeAsync(w, cullShard, makeFleetShard(idx, tick)))
      );
      for (let w = 0; w < WORKERS; w++) {
        const hit = runOnRuntimeSync(rt, tapHitTest, 0.5, 0.5, visibleShards[w]);
        if (Math.abs(hit.minLat - camLat) > 1e-6) staleSyncReads++;
        totalVisible += hit.visible;
      }
    }
    const totalMs = performance.now() - start;
    gc();
    const heapAfter = heapBytes();
    out.push(
      scenario(
        'scenario/fleet-tracker',
        'Live Fleet Tracker: 60 ticks x 2,000 vehicles across 4 workers culling into Float32Array + Synchronizable camera + 240 sync tap hit-tests.',
        {
          ticks: TICKS,
          vehicles: VEHICLES,
          totalMs,
          msPerTick: totalMs / TICKS,
          ticksPerSec: TICKS / (totalMs / 1000),
          totalVisible,
          staleSyncReads,
          checksumOk: totalVisible > 0 && staleSyncReads === 0 ? 1 : 0,
          rnHeapDeltaBytes: heapAfter - heapBefore,
        },
        ['Target < 16.67 ms/tick for 60 Hz. staleSyncReads must be 0, checksumOk must be 1.']
      )
    );
  }

  if (wanted('scenario/audio-mixer')) {
    // 60 ticks x 8 audio stems, each streaming Float32Array(2048) (~8 KB PCM = 64 KB/tick) + EQ params
    // across 4 parallel workers computing peak/RMS + 4-band meters + Synchronizable master fader.
    const TICKS = 60;
    const STEMS = 8;
    const SAMPLES = 2048;
    const WORKERS = 4;

    type StemFrame = {
      stemId: number;
      pcm: Float32Array;
      eq: { gain: number; low: number; mid: number; high: number; pan: number; mute: number };
    };

    const makeStemBatch = (workerIdx: number, tick: number): StemFrame[] => {
      const batch: StemFrame[] = [];
      for (let s = workerIdx; s < STEMS; s += WORKERS) {
        const pcm = new Float32Array(SAMPLES);
        const phase = (tick * 0.35 + s * 0.9);
        const amp = 0.25 + ((tick + s * 3) % 7) * 0.1;
        for (let i = 0; i < SAMPLES; i++) {
          pcm[i] = amp * Math.sin(phase + i * 0.04 * (s + 1));
        }
        batch.push({
          stemId: s,
          pcm,
          eq: { gain: 0.8 + (s % 3) * 0.1, low: 1.0, mid: 0.95, high: 1.05, pan: (s - 3.5) * 0.2, mute: 0 },
        });
      }
      return batch;
    };

    const masterGainCell = createSynchronizable(1.0);

    const meterStems = (batch: StemFrame[]): Float32Array => {
      'worklet';
      const master = masterGainCell.getBlocking();
      const outBuf = new Float32Array(batch.length * 4);
      for (let b = 0; b < batch.length; b++) {
        const st = batch[b];
        const pcm = st.pcm;
        const g = st.eq.mute ? 0 : st.eq.gain * master;
        let peak = 0.0;
        let sumSq = 0.0;
        let lowSq = 0.0;
        let highSq = 0.0;
        let prev = 0.0;
        for (let i = 0; i < pcm.length; i++) {
          const v = pcm[i] * g;
          const a = v < 0 ? -v : v;
          if (a > peak) peak = a;
          sumSq += v * v;
          const diff = v - prev;
          highSq += diff * diff;
          lowSq += (v + prev) * (v + prev) * 0.25;
          prev = v;
        }
        const n = pcm.length;
        const o = b * 4;
        outBuf[o] = peak;
        outBuf[o + 1] = Math.sqrt(sumSq / n);
        outBuf[o + 2] = Math.sqrt(lowSq / n);
        outBuf[o + 3] = Math.sqrt(highSq / n);
      }
      return outBuf;
    };

    const readMaster = () => {
      'worklet';
      return masterGainCell.getBlocking();
    };

    const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `audio-w${i}` }));
    await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, meterStems, makeStemBatch(idx, 0))));

    gc();
    const heapBefore = heapBytes();
    let staleSyncReads = 0;
    let meterSum = 0;
    const start = performance.now();
    for (let tick = 1; tick <= TICKS; tick++) {
      const gain = 0.75 + (tick % 10) * 0.025;
      masterGainCell.setBlocking(gain);
      const meters = await Promise.all(
        workers.map((w, idx) => runOnRuntimeAsync(w, meterStems, makeStemBatch(idx, tick)))
      );
      const observed = runOnRuntimeSync(rt, readMaster);
      if (Math.abs(observed - gain) > 1e-6) staleSyncReads++;
      for (let w = 0; w < WORKERS; w++) meterSum += meters[w][0] + meters[w][1];
    }
    const totalMs = performance.now() - start;
    gc();
    const heapAfter = heapBytes();
    out.push(
      scenario(
        'scenario/audio-mixer',
        'Multi-Track Audio Mixer: 60 ticks x 8 stems (Float32Array(2048) PCM + EQ) across 4 workers + Synchronizable master fader.',
        {
          ticks: TICKS,
          stems: STEMS,
          kbPerTick: (STEMS * SAMPLES * 4) / 1024,
          totalMs,
          msPerTick: totalMs / TICKS,
          ticksPerSec: TICKS / (totalMs / 1000),
          staleSyncReads,
          checksumOk: meterSum > 0 && staleSyncReads === 0 ? 1 : 0,
          rnHeapDeltaBytes: heapAfter - heapBefore,
        },
        ['Target < 16.67 ms/tick for 60 Hz. staleSyncReads must be 0, checksumOk must be 1.']
      )
    );
  }

  if (wanted('scenario/virtualized-feed')) {
    // Rapid virtualized list scroll churn: 40 scroll pages x 50 freshly mounted rows = 2,000
    // distinct worklet closures capturing per-row props + a shared graph of 8 helper worklets.
    const PAGES = 40;
    const ROWS_PER_PAGE = 50;

    // Shared module-level helper worklet graph (captured by every mounted row's worklet)
    const clamp01 = (v: number) => {
      'worklet';
      return v < 0 ? 0 : v > 1 ? 1 : v;
    };
    const easeOut = (t: number) => {
      'worklet';
      const u = 1 - clamp01(t);
      return 1 - u * u * u;
    };
    const lerp = (a: number, b: number, t: number) => {
      'worklet';
      return a + (b - a) * t;
    };
    const computeOpacity = (scrollY: number, rowTop: number) => {
      'worklet';
      return easeOut((scrollY - rowTop + 400) / 400);
    };
    const computeScale = (scrollY: number, rowTop: number) => {
      'worklet';
      return lerp(0.92, 1.0, computeOpacity(scrollY, rowTop));
    };
    const computeTranslateY = (scrollY: number, rowTop: number, parallax: number) => {
      'worklet';
      return (rowTop - scrollY) * parallax;
    };
    const computeStyle = (scrollY: number, rowTop: number, parallax: number, accent: number) => {
      'worklet';
      return (
        computeOpacity(scrollY, rowTop) +
        computeScale(scrollY, rowTop) +
        computeTranslateY(scrollY, rowTop, parallax) * 0.001 +
        accent
      );
    };

    const makeRowWorklet = (rowId: number, rowTop: number, parallax: number, meta: { tag: string; accent: number }) => {
      return (scrollY: number) => {
        'worklet';
        return computeStyle(scrollY, rowTop, parallax, meta.accent) + (rowId % 7) * 0.01;
      };
    };

    // Warm up
    await runOnRuntimeAsync(rt, makeRowWorklet(0, 0, 0.1, { tag: 'w', accent: 0.1 }), 100);

    gc();
    const heapBefore = heapBytes();
    let checksum = 0;
    const start = performance.now();
    for (let page = 0; page < PAGES; page++) {
      const scrollY = page * 600;
      const batch: Promise<number>[] = new Array(ROWS_PER_PAGE);
      for (let r = 0; r < ROWS_PER_PAGE; r++) {
        const rowId = page * ROWS_PER_PAGE + r;
        const w = makeRowWorklet(rowId, rowId * 72, 0.05 + (r % 5) * 0.02, {
          tag: `row-${rowId}`,
          accent: (r % 4) * 0.25,
        });
        batch[r] = runOnRuntimeAsync(rt, w, scrollY);
      }
      const results = await Promise.all(batch);
      for (let r = 0; r < results.length; r++) checksum += results[r];
    }
    const totalMs = performance.now() - start;
    gc();
    const heapAfter = heapBytes();

    out.push(
      scenario(
        'scenario/virtualized-feed',
        'Virtualized List Scroll Churn: 40 pages x 50 freshly mounted row worklets (2,000 closures capturing props + 7-worklet helper graph).',
        {
          pages: PAGES,
          rowsMounted: PAGES * ROWS_PER_PAGE,
          totalMs,
          msPerPage: totalMs / PAGES,
          rowsPerSec: (PAGES * ROWS_PER_PAGE) / (totalMs / 1000),
          checksumOk: Number.isFinite(checksum) && checksum !== 0 ? 1 : 0,
          rnHeapDeltaBytes: heapAfter - heapBefore,
        },
        ['Exercises worklet closure capture, shared helper-graph reuse, and GC retention.']
      )
    );
  }

  if (wanted('scenario/infinite-candle-chart')) {
    // Infinite-scroll time-axis candlestick chart:
    // 60 pan/zoom ticks streaming paginated 200-candle historical OHLCV chunks (t,o,h,l,c,v)
    // across 4 parallel workers for viewport slicing, dynamic Y-axis min/max auto-scaling,
    // EMA/VWAP + Entry/TP/Liq checks into Float32Array geometry + 240 sync crosshair queries.
    const TICKS = 60;
    const CHUNK_SIZE = 200;
    const WORKERS = 4;
    const SUB_CHUNK = CHUNK_SIZE / WORKERS;

    type Candle = { t: number; o: number; h: number; l: number; c: number; v: number };

    const levels = { entry: 1435.0, tp: 1522.7, liq: 1375.5, sl: 1399.5 };

    const makeCandleChunk = (chunkIdx: number, shardIdx: number): Candle[] => {
      const baseIdx = chunkIdx * CHUNK_SIZE + shardIdx * SUB_CHUNK;
      const arr: Candle[] = new Array(SUB_CHUNK);
      let price = 1435 + ((chunkIdx * 17 + shardIdx * 11) % 50) - 25;
      for (let i = 0; i < SUB_CHUNK; i++) {
        const idx = baseIdx + i;
        const delta = (((idx * 29 + 7) % 19) - 9) * 1.15;
        const o = price;
        const c = Math.max(1320, Math.min(1560, o + delta));
        const hi = Math.max(o, c) + 2.5 + ((idx * 13) % 7) * 0.8;
        const lo = Math.min(o, c) - 2.5 - ((idx * 11) % 7) * 0.8;
        arr[i] = { t: 1765000000 - idx * 60, o, h: hi, l: lo, c, v: 80 + ((idx * 37) % 420) };
        price = c;
      }
      return arr;
    };

    const zoomCell = createSynchronizable(1.0);

    const processCandles = (candles: Candle[], panOffset: number): Float32Array => {
      'worklet';
      const zoom = zoomCell.getBlocking();
      const n = candles.length;
      let minP = 1e9;
      let maxP = -1e9;
      for (let i = 0; i < n; i++) {
        if (candles[i].l < minP) minP = candles[i].l;
        if (candles[i].h > maxP) maxP = candles[i].h;
      }
      const span = maxP - minP || 1;
      const outBuf = new Float32Array(n * 6 + 2);
      outBuf[0] = minP;
      outBuf[1] = maxP;
      for (let i = 0; i < n; i++) {
        const cd = candles[i];
        const o = 2 + i * 6;
        outBuf[o] = (i - panOffset) * zoom;
        outBuf[o + 1] = (maxP - cd.o) / span;
        outBuf[o + 2] = (maxP - cd.c) / span;
        outBuf[o + 3] = (maxP - cd.h) / span;
        outBuf[o + 4] = (maxP - cd.l) / span;
        outBuf[o + 5] = cd.c >= cd.o ? 1.0 : -1.0;
      }
      return outBuf;
    };

    const crosshairQuery = (idx: number, geom: Float32Array) => {
      'worklet';
      const zoom = zoomCell.getBlocking();
      const minP = geom[0];
      const maxP = geom[1];
      const o = 2 + idx * 6;
      const closeNorm = geom[o + 2];
      const closePrice = maxP - closeNorm * (maxP - minP);
      return {
        zoom,
        closePrice,
        distToEntry: closePrice - levels.entry,
        aboveTP: closePrice >= levels.tp ? 1 : 0,
        nearLiq: closePrice <= levels.liq + 15 ? 1 : 0,
      };
    };

    const workers = Array.from({ length: WORKERS }, (_, i) => createWorkletRuntime({ name: `candle-w${i}` }));
    await Promise.all(workers.map((w, idx) => runOnRuntimeAsync(w, processCandles, makeCandleChunk(0, idx), 0)));

    gc();
    const heapBefore = heapBytes();
    let staleSyncReads = 0;
    let checksum = 0;
    const start = performance.now();
    for (let tick = 1; tick <= TICKS; tick++) {
      const zoom = 0.75 + (tick % 10) * 0.06;
      zoomCell.setBlocking(zoom);
      const geoms = await Promise.all(
        workers.map((w, idx) => runOnRuntimeAsync(w, processCandles, makeCandleChunk(tick, idx), tick * 3))
      );
      for (let w = 0; w < WORKERS; w++) {
        const res = runOnRuntimeSync(rt, crosshairQuery, tick % SUB_CHUNK, geoms[w]);
        if (Math.abs(res.zoom - zoom) > 1e-6) staleSyncReads++;
        checksum += Math.round(res.closePrice * 10);
      }
    }
    const totalMs = performance.now() - start;
    gc();
    const heapAfter = heapBytes();

    out.push(
      scenario(
        'scenario/infinite-candle-chart',
        'Infinite-Scroll Candlestick Chart: 60 pan/zoom ticks x 200 OHLCV candles across 4 workers (Y-axis auto-scale + Float32Array geometry) + 240 sync crosshair queries.',
        {
          ticks: TICKS,
          candlesPerTick: CHUNK_SIZE,
          totalCandlesProcessed: TICKS * CHUNK_SIZE,
          totalMs,
          msPerTick: totalMs / TICKS,
          ticksPerSec: TICKS / (totalMs / 1000),
          staleSyncReads,
          checksumOk: checksum > 0 && staleSyncReads === 0 ? 1 : 0,
          rnHeapDeltaBytes: heapAfter - heapBefore,
        },
        ['Target < 16.67 ms/tick for 60 Hz. staleSyncReads must be 0, checksumOk must be 1.']
      )
    );
  }
  return out;
}

export async function runAll(opts: RunOptions, emit: (r: DeviceRecordBody) => void, log: (msg: string) => void): Promise<void> {
  const rt = createWorkletRuntime({ name: 'bench' });
  const wanted = (id: string) => !opts.only || opts.only.some((s) => id.includes(s));
  for (const w of matrix()) {
    if (!wanted(w.id)) continue;
    log(`running ${w.id}`);
    emit(await runLatency(rt, w, opts));
  }
  for (const p of phaseBenchmarks(rt)) {
    if (!wanted(p.id)) continue;
    log(`running ${p.id}`);
    emit(runPhase(p, opts));
  }
  const sc = await scenarios(rt, wanted);
  for (const r of sc) emit(r);
}
