import React, { useEffect, useState } from 'react';
import { SafeAreaView, StyleSheet, Text, View } from 'react-native';
import {
  createSynchronizable,
  createWorkletRuntime,
  runOnRuntimeAsync,
  runOnRuntimeSync,
} from 'react-native-worklets';

const TOTAL_TICKS = 120;
const INSTRUMENTS = 300;
const WORKERS = 4;
const SHARD_SIZE = INSTRUMENTS / WORKERS;
const VISIBLE_ROWS = 14;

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

type RowView = {
  symbol: string;
  bid: number;
  ask: number;
  spreadBps: number;
  vwap: number;
  alert: boolean;
};

function makeState(instId: number, tick: number): Record<string, number | string> {
  return {
    id: instId,
    symbol: `ASSET${instId}-PERP`,
    venue: instId % 2 === 0 ? 'PERP_A' : 'PERP_B',
    tick,
    mid: 100 + instId * 7.25 + ((tick * 13 + instId) % 17) * 0.05,
    spreadLimitBps: 10 + (instId % 8),
    openInterest: 100000 + instId * 4321 + tick * 19,
    fundingBps: ((instId + tick) % 9) - 4,
  };
}

function makeShardDelta(shardIdx: number, tick: number): OrderbookItem[] {
  const base = shardIdx * SHARD_SIZE;
  const items: OrderbookItem[] = new Array(SHARD_SIZE);
  for (let i = 0; i < SHARD_SIZE; i++) {
    const id = base + i;
    const mid = 100 + id * 7.25 + ((tick * 13 + id) % 17) * 0.05;
    const jitter = ((tick * 7 + id * 3) % 9) * 0.004;
    items[i] = {
      state: makeState(id, tick),
      bids: [
        [mid - 0.02 - jitter, 12 + (tick % 5)],
        [mid - 0.05, 25 + (id % 7)],
        [mid - 0.09, 40],
        [mid - 0.14, 60],
        [mid - 0.21, 90],
      ],
      asks: [
        [mid + 0.02 + jitter, 11 + (id % 4)],
        [mid + 0.06, 28 + (tick % 6)],
        [mid + 0.11, 45],
        [mid + 0.17, 65],
        [mid + 0.25, 95],
      ],
    };
  }
  return items;
}

function heapMB(): number {
  const stats = (globalThis as any).HermesInternal?.getInstrumentedStats?.();
  return stats ? stats.js_heapSize / (1024 * 1024) : 0;
}

export default function TradingGridScreen() {
  const version: string = require('react-native-worklets/package.json').version;
  const isFrameCore = version.includes('frame-core');

  const [tick, setTick] = useState(0);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [lastTickMs, setLastTickMs] = useState(0);
  const [heapDeltaMB, setHeapDeltaMB] = useState(0);
  const [done, setDone] = useState(false);
  const [rows, setRows] = useState<RowView[]>([]);

  useEffect(() => {
    let cancelled = false;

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
      const currentTick = tickCell.getBlocking();
      const o = instIdx * 5;
      return { tick: currentTick, spreadBps: summary[o + 2], vwap: summary[o + 3] };
    };

    (async () => {
      const uiRt = createWorkletRuntime({ name: 'grid-ui' });
      const workers = Array.from({ length: WORKERS }, (_, i) =>
        createWorkletRuntime({ name: `grid-w${i}` })
      );

      // Warm up workers before race starts
      await Promise.all(
        workers.map((w, idx) => runOnRuntimeAsync(w, processShard, makeShardDelta(idx, 0)))
      );
      await new Promise((r) => setTimeout(r, 600));
      if (cancelled) return;

      const heapStart = heapMB();
      const t0 = performance.now();

      for (let t = 1; t <= TOTAL_TICKS; t++) {
        if (cancelled) return;
        const tickStart = performance.now();
        const summaries = await Promise.all(
          workers.map((w, idx) => runOnRuntimeAsync(w, processShard, makeShardDelta(idx, t)))
        );
        tickCell.setBlocking(t);
        for (let w = 0; w < WORKERS; w++) {
          runOnRuntimeSync(uiRt, hoverQuery, t % SHARD_SIZE, summaries[w]);
        }
        const tickEnd = performance.now();

        const firstShard = summaries[0];
        const nextRows: RowView[] = [];
        for (let i = 0; i < VISIBLE_ROWS; i++) {
          const o = i * 5;
          nextRows.push({
            symbol: `ASSET${i}-PERP`,
            bid: firstShard[o],
            ask: firstShard[o + 1],
            spreadBps: firstShard[o + 2],
            vwap: firstShard[o + 3],
            alert: firstShard[o + 4] > 0.5,
          });
        }

        setTick(t);
        setElapsedMs(tickEnd - t0);
        setLastTickMs(tickEnd - tickStart);
        setHeapDeltaMB(Math.max(0, heapMB() - heapStart));
        setRows(nextRows);

        // Yield to let React paint the updated frame
        await new Promise((r) => setTimeout(r, 0));
      }

      if (!cancelled) setDone(true);
    })();

    return () => {
      cancelled = true;
    };
  }, []);

  const progress = tick / TOTAL_TICKS;
  const avgMsPerTick = tick > 0 ? elapsedMs / tick : 0;
  const ticksPerSec = elapsedMs > 0 ? (tick * 1000) / elapsedMs : 0;
  const accent = isFrameCore ? '#10B981' : '#F59E0B';

  return (
    <SafeAreaView style={styles.root}>
      <View style={styles.header}>
        <View style={[styles.badge, { borderColor: accent }]}>
          <Text style={[styles.badgeText, { color: accent }]}>
            {isFrameCore ? 'FRAME-CORE' : 'BASELINE 0.14.0'}
          </Text>
        </View>
        <Text style={styles.subtitle}>
          300 instruments · L2 orderbook · 4 workers · 4 sync queries/tick
        </Text>
      </View>

      <View style={styles.progressSection}>
        <View style={styles.progressLabels}>
          <Text style={styles.progressTitle}>
            {done ? 'DONE' : tick === 0 ? 'WARMING UP…' : `TICK ${tick} / ${TOTAL_TICKS}`}
          </Text>
          <Text style={[styles.timer, { color: accent }]}>{(elapsedMs / 1000).toFixed(2)}s</Text>
        </View>
        <View style={styles.progressTrack}>
          <View
            style={[
              styles.progressFill,
              { width: `${Math.round(progress * 100)}%`, backgroundColor: accent },
            ]}
          />
        </View>
      </View>

      <View style={styles.kpiRow}>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>AVG MS/TICK</Text>
          <Text style={[styles.kpiValue, { color: avgMsPerTick <= 16.67 ? '#10B981' : '#EF4444' }]}>
            {avgMsPerTick.toFixed(1)}
          </Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>TICKS/SEC</Text>
          <Text style={styles.kpiValue}>{ticksPerSec.toFixed(0)}</Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>LAST TICK</Text>
          <Text style={styles.kpiValue}>{lastTickMs.toFixed(1)}ms</Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>HEAP Δ</Text>
          <Text style={styles.kpiValue}>+{heapDeltaMB.toFixed(1)}M</Text>
        </View>
      </View>

      <View style={styles.table}>
        <View style={styles.tableHeader}>
          <Text style={[styles.colSym, styles.th]}>SYMBOL</Text>
          <Text style={[styles.colNum, styles.th]}>BID</Text>
          <Text style={[styles.colNum, styles.th]}>ASK</Text>
          <Text style={[styles.colNum, styles.th]}>SPRD</Text>
          <Text style={[styles.colNum, styles.th]}>VWAP</Text>
        </View>
        {rows.map((r) => (
          <View key={r.symbol} style={styles.tr}>
            <Text style={[styles.colSym, styles.sym]}>{r.symbol}</Text>
            <Text style={[styles.colNum, styles.bid]}>{r.bid.toFixed(2)}</Text>
            <Text style={[styles.colNum, styles.ask]}>{r.ask.toFixed(2)}</Text>
            <Text style={[styles.colNum, styles.num]}>{r.spreadBps.toFixed(1)}bp</Text>
            <Text style={[styles.colNum, styles.num]}>{r.vwap.toFixed(2)}</Text>
          </View>
        ))}
      </View>

      {done && (
        <View style={[styles.doneBanner, { backgroundColor: accent }]}>
          <Text style={styles.doneText}>
            FINISHED 120 TICKS IN {(elapsedMs / 1000).toFixed(2)}s ({avgMsPerTick.toFixed(1)} ms/tick)
          </Text>
        </View>
      )}
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  root: { flex: 1, backgroundColor: '#0B0F17', paddingHorizontal: 14, paddingTop: 8 },
  header: { alignItems: 'center', marginBottom: 10 },
  badge: { borderWidth: 1.5, borderRadius: 8, paddingHorizontal: 14, paddingVertical: 4, marginBottom: 4 },
  badgeText: { fontSize: 16, fontWeight: '800', letterSpacing: 1 },
  subtitle: { color: '#94A3B8', fontSize: 11 },
  progressSection: { marginBottom: 10 },
  progressLabels: { flexDirection: 'row', justifyContent: 'space-between', alignItems: 'baseline', marginBottom: 4 },
  progressTitle: { color: '#F8FAFC', fontSize: 15, fontWeight: '700' },
  timer: { fontSize: 22, fontWeight: '800', fontVariant: ['tabular-nums'] },
  progressTrack: { height: 10, backgroundColor: '#1E293B', borderRadius: 5, overflow: 'hidden' },
  progressFill: { height: 10, borderRadius: 5 },
  kpiRow: { flexDirection: 'row', gap: 6, marginBottom: 10 },
  kpiCard: { flex: 1, backgroundColor: '#111827', borderRadius: 8, paddingVertical: 8, paddingHorizontal: 6, alignItems: 'center', borderWidth: 1, borderColor: '#1F2937' },
  kpiLabel: { color: '#64748B', fontSize: 9, fontWeight: '700', marginBottom: 2 },
  kpiValue: { color: '#F8FAFC', fontSize: 15, fontWeight: '800', fontVariant: ['tabular-nums'] },
  table: { backgroundColor: '#111827', borderRadius: 10, padding: 8, borderWidth: 1, borderColor: '#1F2937' },
  tableHeader: { flexDirection: 'row', borderBottomWidth: 1, borderBottomColor: '#1F2937', paddingBottom: 4, marginBottom: 4 },
  th: { color: '#64748B', fontSize: 10, fontWeight: '700' },
  tr: { flexDirection: 'row', paddingVertical: 3.5, borderBottomWidth: StyleSheet.hairlineWidth, borderBottomColor: '#1E293B' },
  colSym: { flex: 1.5 },
  colNum: { flex: 1, textAlign: 'right', fontVariant: ['tabular-nums'] },
  sym: { color: '#E2E8F0', fontSize: 11, fontWeight: '600' },
  bid: { color: '#34D399', fontSize: 11 },
  ask: { color: '#F87171', fontSize: 11 },
  num: { color: '#CBD5E1', fontSize: 11 },
  doneBanner: { marginTop: 12, borderRadius: 10, paddingVertical: 10, paddingHorizontal: 12, alignItems: 'center' },
  doneText: { color: '#0B0F17', fontSize: 13, fontWeight: '900' },
});
