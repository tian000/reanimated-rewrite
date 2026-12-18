import React, { useEffect, useRef, useState } from 'react';
import { SafeAreaView, StyleSheet, Text, View } from 'react-native';
import Animated, {
  SharedValue,
  useAnimatedStyle,
  useDerivedValue,
  useFrameCallback,
  useSharedValue,
  withTiming,
} from 'react-native-reanimated';

const DIGIT_H = 19;
const ROWS = 30;
const TOTAL_TICKS = 180; // 3 seconds at 60 Hz target
const DIGITS = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9];
const TIMING_CFG = { duration: 140 };

type QuotePayload = {
  price: number;
  prevPrice: number;
  changePct: number;
  direction: 'up' | 'down';
  color: string;
  bgTint: string;
  digits: number[];
};

function makeQuote(rowIdx: number, prevPrice: number, tick: number): QuotePayload {
  const delta = (((tick * 19 + rowIdx * 37) % 21) - 10) * 1.43;
  const price = Math.max(100.01, Math.min(99999.99, prevPrice + delta));
  const up = price >= prevPrice;
  const scaled = Math.floor(price * 100 + 0.5);
  const digits = [
    Math.floor(scaled / 1000000) % 10,
    Math.floor(scaled / 100000) % 10,
    Math.floor(scaled / 10000) % 10,
    Math.floor(scaled / 1000) % 10,
    Math.floor(scaled / 100) % 10,
    Math.floor(scaled / 10) % 10,
    scaled % 10,
  ];
  return {
    price,
    prevPrice,
    changePct: ((price - prevPrice) / prevPrice) * 100,
    direction: up ? 'up' : 'down',
    color: up ? '#34D399' : '#F87171',
    bgTint: up ? 'rgba(16, 185, 129, 0.16)' : 'rgba(239, 68, 68, 0.16)',
    digits,
  };
}

const AnimatedDigit = React.memo(function AnimatedDigit({
  quote,
  slot,
}: {
  quote: SharedValue<QuotePayload>;
  slot: number;
}) {
  const digit = useDerivedValue(() => {
    'worklet';
    return quote.value.digits[slot] ?? 0;
  });

  const reelStyle = useAnimatedStyle(() => {
    'worklet';
    return {
      transform: [{ translateY: withTiming(-digit.value * DIGIT_H, TIMING_CFG) }],
    };
  });

  const textStyle = useAnimatedStyle(() => {
    'worklet';
    return {
      color: quote.value.color,
    };
  });

  return (
    <View style={styles.digitWindow}>
      <Animated.View style={reelStyle}>
        {DIGITS.map((d) => (
          <Animated.Text key={d} style={[styles.digitText, textStyle]}>
            {d}
          </Animated.Text>
        ))}
      </Animated.View>
    </View>
  );
});

const TickerRow = React.memo(function TickerRow({
  symbol,
  quote,
}: {
  symbol: string;
  quote: SharedValue<QuotePayload>;
}) {
  const rowBgStyle = useAnimatedStyle(() => {
    'worklet';
    return {
      backgroundColor: quote.value.bgTint,
      borderColor: quote.value.color,
    };
  });

  const staticColorStyle = useAnimatedStyle(() => {
    'worklet';
    return {
      color: quote.value.color,
    };
  });

  return (
    <Animated.View style={[styles.row, rowBgStyle]}>
      <Text style={styles.sym}>{symbol}</Text>
      <View style={styles.numRow}>
        <Animated.Text style={[styles.staticChar, staticColorStyle]}>$</Animated.Text>
        <AnimatedDigit quote={quote} slot={0} />
        <AnimatedDigit quote={quote} slot={1} />
        <Animated.Text style={[styles.staticChar, staticColorStyle]}>,</Animated.Text>
        <AnimatedDigit quote={quote} slot={2} />
        <AnimatedDigit quote={quote} slot={3} />
        <AnimatedDigit quote={quote} slot={4} />
        <Animated.Text style={[styles.staticChar, staticColorStyle]}>.</Animated.Text>
        <AnimatedDigit quote={quote} slot={5} />
        <AnimatedDigit quote={quote} slot={6} />
      </View>
    </Animated.View>
  );
});

function heapMB(): number {
  const stats = (globalThis as any).HermesInternal?.getInstrumentedStats?.();
  return stats ? stats.js_heapSize / (1024 * 1024) : 0;
}

export default function AnimatedNumberScreen() {
  const version: string = require('react-native-worklets/package.json').version;
  const isFrameCore = version.includes('frame-core');
  const accent = isFrameCore ? '#10B981' : '#F59E0B';

  // Allocate 30 SharedValues once — zero mount churn during live streaming!
  const quotesRef = useRef<SharedValue<QuotePayload>[] | null>(null);
  const pricesRef = useRef<number[]>(
    Array.from({ length: ROWS }, (_, i) => 1200 + ((i * 1937) % 85000) + 0.42)
  );
  // Create fixed array of 30 shared values via hooks (unrolled loop of fixed ROWS = 30)
  const q0 = useSharedValue(makeQuote(0, pricesRef.current[0], 0));
  const q1 = useSharedValue(makeQuote(1, pricesRef.current[1], 0));
  const q2 = useSharedValue(makeQuote(2, pricesRef.current[2], 0));
  const q3 = useSharedValue(makeQuote(3, pricesRef.current[3], 0));
  const q4 = useSharedValue(makeQuote(4, pricesRef.current[4], 0));
  const q5 = useSharedValue(makeQuote(5, pricesRef.current[5], 0));
  const q6 = useSharedValue(makeQuote(6, pricesRef.current[6], 0));
  const q7 = useSharedValue(makeQuote(7, pricesRef.current[7], 0));
  const q8 = useSharedValue(makeQuote(8, pricesRef.current[8], 0));
  const q9 = useSharedValue(makeQuote(9, pricesRef.current[9], 0));
  const q10 = useSharedValue(makeQuote(10, pricesRef.current[10], 0));
  const q11 = useSharedValue(makeQuote(11, pricesRef.current[11], 0));
  const q12 = useSharedValue(makeQuote(12, pricesRef.current[12], 0));
  const q13 = useSharedValue(makeQuote(13, pricesRef.current[13], 0));
  const q14 = useSharedValue(makeQuote(14, pricesRef.current[14], 0));
  const q15 = useSharedValue(makeQuote(15, pricesRef.current[15], 0));
  const q16 = useSharedValue(makeQuote(16, pricesRef.current[16], 0));
  const q17 = useSharedValue(makeQuote(17, pricesRef.current[17], 0));
  const q18 = useSharedValue(makeQuote(18, pricesRef.current[18], 0));
  const q19 = useSharedValue(makeQuote(19, pricesRef.current[19], 0));
  const q20 = useSharedValue(makeQuote(20, pricesRef.current[20], 0));
  const q21 = useSharedValue(makeQuote(21, pricesRef.current[21], 0));
  const q22 = useSharedValue(makeQuote(22, pricesRef.current[22], 0));
  const q23 = useSharedValue(makeQuote(23, pricesRef.current[23], 0));
  const q24 = useSharedValue(makeQuote(24, pricesRef.current[24], 0));
  const q25 = useSharedValue(makeQuote(25, pricesRef.current[25], 0));
  const q26 = useSharedValue(makeQuote(26, pricesRef.current[26], 0));
  const q27 = useSharedValue(makeQuote(27, pricesRef.current[27], 0));
  const q28 = useSharedValue(makeQuote(28, pricesRef.current[28], 0));
  const q29 = useSharedValue(makeQuote(29, pricesRef.current[29], 0));

  const quotes = [
    q0, q1, q2, q3, q4, q5, q6, q7, q8, q9,
    q10, q11, q12, q13, q14, q15, q16, q17, q18, q19,
    q20, q21, q22, q23, q24, q25, q26, q27, q28, q29,
  ];
  quotesRef.current = quotes;

  const [tick, setTick] = useState(0);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [avgSendMs, setAvgSendMs] = useState(0);
  const [uiFps, setUiFps] = useState(0);
  const [worstFrameMs, setWorstFrameMs] = useState(0);
  const [heapDeltaMB, setHeapDeltaMB] = useState(0);
  const [done, setDone] = useState(false);

  // Real UI-thread FPS meter
  const frameCountSV = useSharedValue(0);
  const totalFrameMsSV = useSharedValue(0);
  const worstFrameMsSV = useSharedValue(0);
  const meteringSV = useSharedValue(0);

  useFrameCallback((info) => {
    'worklet';
    if (meteringSV.value !== 1) return;
    const dt = info.timeSincePreviousFrame ?? 16.67;
    if (dt <= 0 || dt > 1000) return;
    frameCountSV.value += 1;
    totalFrameMsSV.value += dt;
    if (dt > worstFrameMsSV.value) worstFrameMsSV.value = dt;
  });

  useEffect(() => {
    let cancelled = false;
    (async () => {
      await new Promise((r) => setTimeout(r, 600));
      if (cancelled) return;

      const heapStart = heapMB();
      frameCountSV.value = 0;
      totalFrameMsSV.value = 0;
      worstFrameMsSV.value = 0;
      meteringSV.value = 1;

      let totalSend = 0;
      const t0 = performance.now();

      for (let t = 1; t <= TOTAL_TICKS; t++) {
        if (cancelled) return;
        const sendStart = performance.now();
        const qs = quotesRef.current!;
        for (let i = 0; i < ROWS; i++) {
          const next = makeQuote(i, pricesRef.current[i], t);
          pricesRef.current[i] = next.price;
          qs[i].value = next;
        }
        totalSend += performance.now() - sendStart;

        if (t % 3 === 0 || t === TOTAL_TICKS) {
          const fc = frameCountSV.value;
          const tot = totalFrameMsSV.value;
          setTick(t);
          setElapsedMs(performance.now() - t0);
          setAvgSendMs(totalSend / t);
          if (fc > 0 && tot > 0) {
            setUiFps((fc * 1000) / tot);
            setWorstFrameMs(worstFrameMsSV.value);
          }
          setHeapDeltaMB(Math.max(0, heapMB() - heapStart));
        }
        await new Promise((r) => setTimeout(r, 0));
      }

      meteringSV.value = 0;
      const fc = frameCountSV.value;
      const tot = totalFrameMsSV.value;
      if (fc > 0 && tot > 0) {
        setUiFps((fc * 1000) / tot);
        setWorstFrameMs(worstFrameMsSV.value);
      }
      setHeapDeltaMB(Math.max(0, heapMB() - heapStart));
      if (!cancelled) setDone(true);
    })();
    return () => {
      cancelled = true;
    };
  }, [frameCountSV, meteringSV, totalFrameMsSV, worstFrameMsSV]);

  const progress = tick / TOTAL_TICKS;
  return (
    <SafeAreaView style={styles.root}>
      <View style={styles.header}>
        <View style={[styles.badge, { borderColor: accent }]}>
          <Text style={[styles.badgeText, { color: accent }]}>
            {isFrameCore ? 'FRAME-CORE' : 'BASELINE 0.14.0'} · ROLLING TICKERS
          </Text>
        </View>
        <Text style={styles.subtitle}>
          30 steady-state rolling numbers · green/red quote objects crossed RN→UI @ 60 Hz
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
          <View style={[styles.progressFill, { width: `${Math.round(progress * 100)}%`, backgroundColor: accent }]} />
        </View>
      </View>

      <View style={styles.kpiRow}>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>RN SEND/TICK</Text>
          <Text style={[styles.kpiValue, { color: avgSendMs <= 4 ? '#10B981' : '#EF4444' }]}>
            {avgSendMs > 0 ? `${avgSendMs.toFixed(1)}ms` : '…'}
          </Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>UI FPS</Text>
          <Text style={[styles.kpiValue, { color: uiFps >= 55 ? '#10B981' : uiFps > 0 ? '#EF4444' : '#F8FAFC' }]}>
            {uiFps > 0 ? uiFps.toFixed(1) : '…'}
          </Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>WORST FRAME</Text>
          <Text style={styles.kpiValue}>
            {worstFrameMs > 0 ? `${worstFrameMs.toFixed(0)}ms` : '…'}
          </Text>
        </View>
        <View style={styles.kpiCard}>
          <Text style={styles.kpiLabel}>HEAP Δ</Text>
          <Text style={styles.kpiValue}>+{heapDeltaMB.toFixed(1)}M</Text>
        </View>
      </View>

      <View style={styles.grid}>
        {quotes.map((q, i) => (
          <TickerRow key={i} symbol={`TKN${i}`} quote={q} />
        ))}
      </View>

      {done && (
        <View style={[styles.doneBanner, { backgroundColor: accent }]}>
          <Text style={styles.doneText}>
            SEND {avgSendMs.toFixed(2)}ms/tick · UI {uiFps.toFixed(1)} FPS · WORST {worstFrameMs.toFixed(0)}ms · +{heapDeltaMB.toFixed(1)}M
          </Text>
        </View>
      )}
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  root: { flex: 1, backgroundColor: '#0B0F17', paddingHorizontal: 10, paddingTop: 6 },
  header: { alignItems: 'center', marginBottom: 6 },
  badge: { borderWidth: 1.5, borderRadius: 8, paddingHorizontal: 10, paddingVertical: 3, marginBottom: 3 },
  badgeText: { fontSize: 12, fontWeight: '800', letterSpacing: 0.6 },
  subtitle: { color: '#94A3B8', fontSize: 9.5 },
  progressSection: { marginBottom: 6 },
  progressLabels: { flexDirection: 'row', justifyContent: 'space-between', alignItems: 'baseline', marginBottom: 3 },
  progressTitle: { color: '#F8FAFC', fontSize: 13, fontWeight: '700' },
  timer: { fontSize: 18, fontWeight: '800', fontVariant: ['tabular-nums'] },
  progressTrack: { height: 8, backgroundColor: '#1E293B', borderRadius: 4, overflow: 'hidden' },
  progressFill: { height: 8, borderRadius: 4 },
  kpiRow: { flexDirection: 'row', gap: 5, marginBottom: 6 },
  kpiCard: { flex: 1, backgroundColor: '#111827', borderRadius: 8, paddingVertical: 5, paddingHorizontal: 4, alignItems: 'center', borderWidth: 1, borderColor: '#1F2937' },
  kpiLabel: { color: '#64748B', fontSize: 8, fontWeight: '700', marginBottom: 1 },
  kpiValue: { color: '#F8FAFC', fontSize: 12.5, fontWeight: '800', fontVariant: ['tabular-nums'] },
  grid: { flexDirection: 'row', flexWrap: 'wrap', gap: 5, backgroundColor: '#111827', borderRadius: 10, padding: 6, borderWidth: 1, borderColor: '#1F2937' },
  row: { width: '48.8%', flexDirection: 'row', justifyContent: 'space-between', alignItems: 'center', paddingVertical: 2.5, paddingHorizontal: 6, borderRadius: 6, borderWidth: 0.5 },
  sym: { color: '#E2E8F0', fontSize: 10, fontWeight: '700', fontVariant: ['tabular-nums'] },
  numRow: { flexDirection: 'row', alignItems: 'center', height: DIGIT_H },
  digitWindow: { height: DIGIT_H, width: 8, overflow: 'hidden' },
  digitText: { height: DIGIT_H, lineHeight: DIGIT_H, fontSize: 12.5, fontWeight: '700', textAlign: 'center', fontVariant: ['tabular-nums'] },
  staticChar: { fontSize: 12.5, fontWeight: '700', lineHeight: DIGIT_H },
  doneBanner: { marginTop: 6, borderRadius: 10, paddingVertical: 8, paddingHorizontal: 8, alignItems: 'center' },
  doneText: { color: '#0B0F17', fontSize: 11, fontWeight: '900' },
});
