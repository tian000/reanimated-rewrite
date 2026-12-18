import React, { useEffect, useState } from 'react';
import { Dimensions, SafeAreaView, StyleSheet, Text, View } from 'react-native';
import Svg, { Circle, G, Line, Rect, Text as SvgText } from 'react-native-svg';
import {
  createSynchronizable,
  createWorkletRuntime,
  runOnRuntimeAsync,
  runOnRuntimeSync,
} from 'react-native-worklets';

const TOTAL_TICKS = 120;
const CHUNK_SIZE = 2400; // 2,400 OHLCV candles streamed & auto-scaled per infinite-pan tick
const WORKERS = 4;
const SUB_CHUNK = CHUNK_SIZE / WORKERS;
const VISIBLE_CANDLES = 44;

const SCREEN_W = Dimensions.get('window').width;
const CHART_W = SCREEN_W;
const Y_AXIS_W = 58;
const PLOT_W = CHART_W - Y_AXIS_W;
const CHART_H = 380;
const PAD_TOP = 28;
const PAD_BOT = 28;
const PLOT_H = CHART_H - PAD_TOP - PAD_BOT;

const GREEN = '#2EE58D';
const RED = '#FF5B5B';
const GRID = '#1E1E24';
const LABEL = '#71717A';

type Candle = { t: number; o: number; h: number; l: number; c: number; v: number };
type VisibleCandle = {
  openY: number;
  closeY: number;
  highY: number;
  lowY: number;
  highP: number;
  lowP: number;
  closeP: number;
  bull: boolean;
};

const LEVELS = { liq: 1484.1, entry: 1435.0, tp: 1375.5 };

function makeCandleChunk(tick: number, shardIdx: number): Candle[] {
  const baseIdx = tick * 2 + shardIdx * SUB_CHUNK;
  const arr: Candle[] = new Array(SUB_CHUNK);
  let price = 1445 + Math.sin(tick * 0.08 + shardIdx) * 28;
  for (let i = 0; i < SUB_CHUNK; i++) {
    const idx = baseIdx + i;
    const wave =
      Math.sin(idx * 0.19) * 7.2 +
      Math.cos(idx * 0.07) * 4.5 +
      (((idx * 29 + 7) % 15) - 7) * 1.35;
    const o = price;
    const c = Math.max(1345, Math.min(1535, o + wave));
    const hi = Math.max(o, c) + 3.0 + ((idx * 13) % 7) * 1.4;
    const lo = Math.min(o, c) - 3.0 - ((idx * 11) % 7) * 1.4;
    arr[i] = { t: 1765000000 - idx * 60, o, h: hi, l: lo, c, v: 90 + ((idx * 37) % 420) };
    price = c;
  }
  return arr;
}

function heapMB(): number {
  const stats = (globalThis as any).HermesInternal?.getInstrumentedStats?.();
  return stats ? stats.js_heapSize / (1024 * 1024) : 0;
}

export default function InfiniteCandleChartScreen() {
  const version: string = require('react-native-worklets/package.json').version;
  const isFrameCore = version.includes('frame-core');
  const accent = isFrameCore ? GREEN : '#F59E0B';

  const [tick, setTick] = useState(0);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [lastWorkletMs, setLastWorkletMs] = useState(0);
  const [heapDeltaMB, setHeapDeltaMB] = useState(0);
  const [done, setDone] = useState(false);
  const [candles, setCandles] = useState<VisibleCandle[]>([]);
  const [priceRange, setPriceRange] = useState<[number, number]>([1355, 1525]);
  const [livePrice, setLivePrice] = useState(1435.0);

  useEffect(() => {
    let cancelled = false;
    const zoomCell = createSynchronizable(1.0);

    const processCandles = (batch: Candle[], panOffset: number): Float32Array => {
      'worklet';
      const zoom = zoomCell.getBlocking();
      const n = batch.length;
      let minP = 1e9;
      let maxP = -1e9;
      for (let i = 0; i < n; i++) {
        if (batch[i].l < minP) minP = batch[i].l;
        if (batch[i].h > maxP) maxP = batch[i].h;
      }
      const pad = (maxP - minP) * 0.08 || 1;
      minP -= pad;
      maxP += pad;
      const span = maxP - minP || 1;
      const outBuf = new Float32Array(n * 6 + 2);
      outBuf[0] = minP;
      outBuf[1] = maxP;
      for (let i = 0; i < n; i++) {
        const cd = batch[i];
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
      const closePrice = maxP - geom[o + 2] * (maxP - minP);
      return { zoom, closePrice };
    };

    (async () => {
      const uiRt = createWorkletRuntime({ name: 'chart-ui' });
      const workers = Array.from({ length: WORKERS }, (_, i) =>
        createWorkletRuntime({ name: `chart-w${i}` })
      );
      await Promise.all(
        workers.map((w, idx) => runOnRuntimeAsync(w, processCandles, makeCandleChunk(0, idx), 0))
      );
      await new Promise((r) => setTimeout(r, 500));
      if (cancelled) return;

      const heapStart = heapMB();
      const t0 = performance.now();

      for (let t = 1; t <= TOTAL_TICKS; t++) {
        if (cancelled) return;
        const ts = performance.now();
        zoomCell.setBlocking(0.85 + (t % 10) * 0.04);
        const geoms = await Promise.all(
          workers.map((w, idx) => runOnRuntimeAsync(w, processCandles, makeCandleChunk(t, idx), t * 2))
        );
        let curPrice = 1435;
        for (let w = 0; w < WORKERS; w++) {
          const res = runOnRuntimeSync(uiRt, crosshairQuery, VISIBLE_CANDLES - 1, geoms[w]);
          if (w === 0) curPrice = res.closePrice;
        }
        const te = performance.now();

        const g0 = geoms[0];
        const minP = g0[0];
        const maxP = g0[1];
        const span = maxP - minP || 1;
        const vis: VisibleCandle[] = [];
        for (let i = 0; i < VISIBLE_CANDLES; i++) {
          const o = 2 + i * 6;
          vis.push({
            openY: PAD_TOP + g0[o + 1] * PLOT_H,
            closeY: PAD_TOP + g0[o + 2] * PLOT_H,
            highY: PAD_TOP + g0[o + 3] * PLOT_H,
            lowY: PAD_TOP + g0[o + 4] * PLOT_H,
            highP: maxP - g0[o + 3] * span,
            lowP: maxP - g0[o + 4] * span,
            closeP: maxP - g0[o + 2] * span,
            bull: g0[o + 5] > 0,
          });
        }

        setTick(t);
        setElapsedMs(te - t0);
        setLastWorkletMs(te - ts);
        setHeapDeltaMB(Math.max(0, heapMB() - heapStart));
        setCandles(vis);
        setPriceRange([minP, maxP]);
        setLivePrice(curPrice);

        await new Promise((r) => setTimeout(r, 0));
      }
      if (!cancelled) setDone(true);
    })();

    return () => {
      cancelled = true;
    };
  }, []);

  const progress = tick / TOTAL_TICKS;
  const avgMs = tick > 0 ? elapsedMs / tick : 0;
  const tps = elapsedMs > 0 ? (tick * 1000) / elapsedMs : 0;
  const [minP, maxP] = priceRange;
  const span = maxP - minP || 1;
  const yOf = (p: number) => Math.max(PAD_TOP, Math.min(CHART_H - PAD_BOT, PAD_TOP + ((maxP - p) / span) * PLOT_H));

  // Find visible high / low candles for dynamic callout arrows
  let hiIdx = 0;
  let loIdx = 0;
  for (let i = 1; i < candles.length; i++) {
    if (candles[i].highP > candles[hiIdx].highP) hiIdx = i;
    if (candles[i].lowP < candles[loIdx].lowP) loIdx = i;
  }

  const slotW = (PLOT_W - 14) / VISIBLE_CANDLES;
  const bodyW = Math.max(3.5, slotW * 0.72);
  const candleX = (i: number) => 8 + i * slotW + slotW * 0.5;
  const markerIdx = Math.min(candles.length - 1, 18);

  const gridPrices = [
    maxP - span * 0.15,
    maxP - span * 0.42,
    maxP - span * 0.68,
    maxP - span * 0.9,
  ];

  return (
    <SafeAreaView style={styles.root}>
      {/* Phantom Perps-style top navigation header */}
      <View style={styles.navBar}>
        <View style={styles.backBtn}>
          <Text style={styles.backChevron}>‹</Text>
        </View>
        <View style={styles.navTitleBlock}>
          <Text style={styles.navTitle}>Ethereum</Text>
          <Text style={styles.navSub}>View ETH ›</Text>
        </View>
        <View style={[styles.enginePill, { borderColor: accent }]}>
          <Text style={[styles.enginePillText, { color: accent }]}>
            {isFrameCore ? 'FRAME-CORE' : 'BASELINE 0.14'}
          </Text>
        </View>
      </View>

      {/* Main black candlestick chart canvas matching #project-charts */}
      <View style={styles.chartWrap}>
        <Svg width={CHART_W} height={CHART_H}>
          {/* Subtle horizontal gridlines & right Y-axis labels */}
          {gridPrices.map((gp, gi) => {
            const gy = yOf(gp);
            return (
              <G key={gi}>
                <Line x1={0} y1={gy} x2={PLOT_W} y2={gy} stroke={GRID} strokeWidth={1} />
                <SvgText
                  x={CHART_W - 6}
                  y={gy + 3.5}
                  fill={LABEL}
                  fontSize={10}
                  fontWeight="600"
                  textAnchor="end">
                  {gp.toLocaleString('en-US', { minimumFractionDigits: 1, maximumFractionDigits: 1 })}
                </SvgText>
              </G>
            );
          })}

          {/* Liq dashed line + left pill */}
          <Line x1={0} y1={yOf(LEVELS.liq)} x2={PLOT_W} y2={yOf(LEVELS.liq)} stroke={`${RED}88`} strokeWidth={1} strokeDasharray="3,3" />
          <Rect x={4} y={yOf(LEVELS.liq) - 9} width={28} height={18} rx={9} fill="#3B1219" stroke={`${RED}66`} strokeWidth={0.8} />
          <SvgText x={18} y={yOf(LEVELS.liq) + 3.5} fill={RED} fontSize={9.5} fontWeight="700" textAnchor="middle">Liq</SvgText>

          {/* Entry dashed line + left pill + right price pill */}
          <Line x1={0} y1={yOf(LEVELS.entry)} x2={PLOT_W} y2={yOf(LEVELS.entry)} stroke="#71717A88" strokeWidth={1} strokeDasharray="3,3" />
          <Rect x={4} y={yOf(LEVELS.entry) - 9} width={38} height={18} rx={9} fill="#27272A" stroke="#52525B" strokeWidth={0.8} />
          <SvgText x={23} y={yOf(LEVELS.entry) + 3.5} fill="#F4F4F5" fontSize={9.5} fontWeight="700" textAnchor="middle">Entry</SvgText>

          {/* TP dashed line + left pill */}
          <Line x1={0} y1={yOf(LEVELS.tp)} x2={PLOT_W} y2={yOf(LEVELS.tp)} stroke={`${GREEN}88`} strokeWidth={1} strokeDasharray="3,3" />
          <Rect x={4} y={yOf(LEVELS.tp) - 9} width={26} height={18} rx={9} fill="#0C2F20" stroke={`${GREEN}66`} strokeWidth={0.8} />
          <SvgText x={17} y={yOf(LEVELS.tp) + 3.5} fill={GREEN} fontSize={9.5} fontWeight="700" textAnchor="middle">TP</SvgText>

          {/* Current live price line + right-axis pill */}
          <Line x1={0} y1={yOf(livePrice)} x2={PLOT_W} y2={yOf(livePrice)} stroke="#FFFFFF44" strokeWidth={1} strokeDasharray="2,3" />
          <Rect x={PLOT_W + 4} y={yOf(livePrice) - 10} width={50} height={20} rx={10} fill="#27272A" />
          <SvgText x={CHART_W - 8} y={yOf(livePrice) + 3.5} fill="#FFFFFF" fontSize={10} fontWeight="700" textAnchor="end">
            {livePrice.toLocaleString('en-US', { minimumFractionDigits: 1, maximumFractionDigits: 1 })}
          </SvgText>

          {/* OHLCV Candlesticks */}
          {candles.map((cd, i) => {
            const cx = candleX(i);
            const col = cd.bull ? GREEN : RED;
            const top = Math.min(cd.openY, cd.closeY);
            const h = Math.max(2, Math.abs(cd.closeY - cd.openY));
            return (
              <G key={i}>
                <Line x1={cx} y1={cd.highY} x2={cx} y2={cd.lowY} stroke={col} strokeWidth={1.3} />
                <Rect x={cx - bodyW / 2} y={top} width={bodyW} height={h} rx={1.2} fill={col} />
              </G>
            );
          })}

          {/* Dynamic High / Low callout labels */}
          {candles.length > 0 && (
            <>
              <SvgText
                x={Math.max(46, Math.min(PLOT_W - 46, candleX(hiIdx)))}
                y={Math.max(14, candles[hiIdx].highY - 7)}
                fill={RED}
                fontSize={10}
                fontWeight="700"
                textAnchor="middle">
                {candles[hiIdx].highP.toLocaleString('en-US', { minimumFractionDigits: 1, maximumFractionDigits: 1 })} ↑
              </SvgText>
              <SvgText
                x={Math.max(46, Math.min(PLOT_W - 46, candleX(loIdx)))}
                y={Math.min(CHART_H - 8, candles[loIdx].lowY + 14)}
                fill={GREEN}
                fontSize={10}
                fontWeight="700"
                textAnchor="middle">
                {candles[loIdx].lowP.toLocaleString('en-US', { minimumFractionDigits: 1, maximumFractionDigits: 1 })} ↓
              </SvgText>
              {/* Trade marker badge on candle */}
              <Circle cx={candleX(markerIdx)} cy={candles[markerIdx].closeY} r={7.5} fill="#3B1219" stroke={RED} strokeWidth={1.5} />
              <SvgText x={candleX(markerIdx)} y={candles[markerIdx].closeY + 3.5} fill="#FFFFFF" fontSize={8.5} fontWeight="800" textAnchor="middle">S</SvgText>
            </>
          )}
        </Svg>
      </View>

      {/* Timeframe selector strip */}
      <View style={styles.tfRow}>
        {['1m', '5m', '15m', '1H', '4H', '1D', 'ALL'].map((tf) => (
          <View key={tf} style={[styles.tfChip, tf === '15m' && styles.tfChipActive]}>
            <Text style={[styles.tfText, tf === '15m' && styles.tfTextActive]}>{tf}</Text>
          </View>
        ))}
      </View>

      {/* Benchmark HUD */}
      <View style={styles.hud}>
        <View style={styles.progressLabels}>
          <Text style={styles.progressTitle}>
            {done ? 'DONE · 288,000 CANDLES' : tick === 0 ? 'WARMING UP…' : `INFINITE PAN ${tick} / ${TOTAL_TICKS}`}
          </Text>
          <Text style={[styles.timer, { color: accent }]}>{(elapsedMs / 1000).toFixed(2)}s</Text>
        </View>
        <View style={styles.progressTrack}>
          <View style={[styles.progressFill, { width: `${Math.round(progress * 100)}%`, backgroundColor: accent }]} />
        </View>

        <View style={styles.kpiRow}>
          <View style={styles.kpiCard}>
            <Text style={styles.kpiLabel}>AVG MS/PAN</Text>
            <Text style={[styles.kpiValue, { color: avgMs <= 16.67 ? GREEN : RED }]}>{avgMs.toFixed(1)}</Text>
          </View>
          <View style={styles.kpiCard}>
            <Text style={styles.kpiLabel}>PAN FPS</Text>
            <Text style={styles.kpiValue}>{tps.toFixed(0)}</Text>
          </View>
          <View style={styles.kpiCard}>
            <Text style={styles.kpiLabel}>WORKLET</Text>
            <Text style={styles.kpiValue}>{lastWorkletMs.toFixed(1)}ms</Text>
          </View>
          <View style={styles.kpiCard}>
            <Text style={styles.kpiLabel}>HEAP Δ</Text>
            <Text style={styles.kpiValue}>+{heapDeltaMB.toFixed(1)}M</Text>
          </View>
        </View>

        {done && (
          <View style={[styles.doneBanner, { backgroundColor: accent }]}>
            <Text style={styles.doneText}>
              120 PANS IN {(elapsedMs / 1000).toFixed(2)}s · {tps.toFixed(0)} FPS · WORKLET {lastWorkletMs.toFixed(1)}ms · +{heapDeltaMB.toFixed(1)}M
            </Text>
          </View>
        )}
      </View>
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  root: { flex: 1, backgroundColor: '#000000' },
  navBar: { flexDirection: 'row', alignItems: 'center', paddingHorizontal: 14, paddingTop: 6, paddingBottom: 8 },
  backBtn: { width: 32, height: 32, borderRadius: 16, backgroundColor: '#18181B', alignItems: 'center', justifyContent: 'center' },
  backChevron: { color: '#F4F4F5', fontSize: 22, lineHeight: 24, marginTop: -2 },
  navTitleBlock: { marginLeft: 10, flex: 1 },
  navTitle: { color: '#FFFFFF', fontSize: 16, fontWeight: '700' },
  navSub: { color: '#A78BFA', fontSize: 11.5, fontWeight: '600' },
  enginePill: { borderWidth: 1.5, borderRadius: 12, paddingHorizontal: 10, paddingVertical: 4 },
  enginePillText: { fontSize: 10.5, fontWeight: '800', letterSpacing: 0.5 },
  chartWrap: { backgroundColor: '#000000', borderTopWidth: StyleSheet.hairlineWidth, borderBottomWidth: StyleSheet.hairlineWidth, borderColor: '#18181B' },
  tfRow: { flexDirection: 'row', justifyContent: 'space-around', paddingHorizontal: 12, paddingVertical: 10 },
  tfChip: { paddingHorizontal: 10, paddingVertical: 4, borderRadius: 10 },
  tfChipActive: { backgroundColor: '#27272A' },
  tfText: { color: '#71717A', fontSize: 11.5, fontWeight: '700' },
  tfTextActive: { color: '#FFFFFF' },
  hud: { paddingHorizontal: 14, paddingTop: 4 },
  progressLabels: { flexDirection: 'row', justifyContent: 'space-between', alignItems: 'baseline', marginBottom: 4 },
  progressTitle: { color: '#F4F4F5', fontSize: 13, fontWeight: '700', fontVariant: ['tabular-nums'] },
  timer: { fontSize: 19, fontWeight: '800', fontVariant: ['tabular-nums'] },
  progressTrack: { height: 8, backgroundColor: '#18181B', borderRadius: 4, overflow: 'hidden', marginBottom: 8 },
  progressFill: { height: 8, borderRadius: 4 },
  kpiRow: { flexDirection: 'row', gap: 6 },
  kpiCard: { flex: 1, backgroundColor: '#111114', borderRadius: 10, paddingVertical: 7, paddingHorizontal: 4, alignItems: 'center', borderWidth: 1, borderColor: '#27272A' },
  kpiLabel: { color: '#71717A', fontSize: 8.5, fontWeight: '700', marginBottom: 2 },
  kpiValue: { color: '#F4F4F5', fontSize: 13.5, fontWeight: '800', fontVariant: ['tabular-nums'] },
  doneBanner: { marginTop: 10, borderRadius: 12, paddingVertical: 9, paddingHorizontal: 10, alignItems: 'center' },
  doneText: { color: '#000000', fontSize: 11, fontWeight: '900' },
});
