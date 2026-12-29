import React, { useEffect, useMemo, useRef, useState } from 'react';
import {
  complexDb,
  complexDeg,
  complexMag,
  fmtFreq,
  fmtGammaPolar,
  fmtImpedance,
  fmtNum,
  gammaToZ,
  type ChronographTrackSegment,
  type ComplexVal,
  type Imd3Result,
  type IqEvmResult,
  type LoadPullResult,
  type NoiseFigureResult,
  type PhaseNoiseResult,
  type PowerSweepResult,
  type SpectrumResult,
  type ThemeMode,
  type Vna4PortResult,
  type VnaSweepResult,
  type WaferDieResult,
  type WaferMapResult,
} from '../types/rflab';

interface Palette {
  bg: string;
  bgSubtle: string;
  border: string;
  borderStrong: string;
  grid: string;
  text: string;
  text2: string;
  text3: string;
  blue: string;
  violet: string;
  pass: string;
  passBg: string;
  warn: string;
  warnBg: string;
  fail: string;
  failBg: string;
}

function readPalette(): Palette {
  const cs = getComputedStyle(document.documentElement);
  const g = (v: string, fb: string) => cs.getPropertyValue(v).trim() || fb;
  return {
    bg: g('--bg', '#09090b'),
    bgSubtle: g('--bg-subtle', '#111113'),
    border: g('--border', '#232329'),
    borderStrong: g('--border-strong', '#32323b'),
    grid: g('--grid', '#202026'),
    text: g('--text', '#f4f4f5'),
    text2: g('--text-2', '#a1a1aa'),
    text3: g('--text-3', '#71717a'),
    blue: g('--blue', '#60a5fa'),
    violet: g('--violet', '#a78bfa'),
    pass: g('--pass-fg', '#4ade80'),
    passBg: g('--pass-bg', '#052e16'),
    warn: g('--warn-fg', '#fbbf24'),
    warnBg: g('--warn-bg', '#2e1d05'),
    fail: g('--fail-fg', '#f87171'),
    failBg: g('--fail-bg', '#2c0b0e'),
  };
}

function setupCanvas(
  canvas: HTMLCanvasElement
): { ctx: CanvasRenderingContext2D; w: number; h: number } | null {
  const rect = canvas.getBoundingClientRect();
  const w = Math.max(10, rect.width);
  const h = Math.max(10, rect.height);
  const dpr = window.devicePixelRatio || 1;
  const targetW = Math.floor(w * dpr);
  const targetH = Math.floor(h * dpr);
  if (canvas.width !== targetW || canvas.height !== targetH) {
    canvas.width = targetW;
    canvas.height = targetH;
  }
  const ctx = canvas.getContext('2d');
  if (!ctx) return null;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  return { ctx, w, h };
}

function useCanvasResize(ref: React.RefObject<HTMLCanvasElement | null>): number {
  const [tick, setTick] = useState(0);
  useEffect(() => {
    const el = ref.current;
    if (!el || typeof ResizeObserver === 'undefined') return;
    const ro = new ResizeObserver(() => setTick((t) => t + 1));
    ro.observe(el);
    return () => ro.disconnect();
  }, [ref]);
  return tick;
}

function drawCartesianGrid(
  ctx: CanvasRenderingContext2D,
  pal: Palette,
  pad: { l: number; r: number; t: number; b: number },
  w: number,
  h: number,
  xMin: number,
  xMax: number,
  yMin: number,
  yMax: number,
  xFmt: (v: number) => string,
  yFmt: (v: number) => string,
  xTicks = 5,
  yTicks = 4
): void {
  const pw = w - pad.l - pad.r;
  const ph = h - pad.t - pad.b;

  ctx.strokeStyle = pal.grid;
  ctx.lineWidth = 1;
  ctx.font = '10.5px "JetBrains Mono", Consolas, monospace';
  ctx.fillStyle = pal.text3;

  // Horizontal grid + Y labels
  ctx.textAlign = 'right';
  ctx.textBaseline = 'middle';
  for (let i = 0; i <= yTicks; i++) {
    const frac = i / yTicks;
    const y = pad.t + ph * frac;
    const val = yMax - frac * (yMax - yMin);
    ctx.beginPath();
    ctx.moveTo(pad.l, y);
    ctx.lineTo(pad.l + pw, y);
    ctx.stroke();
    ctx.fillText(yFmt(val), pad.l - 6, y);
  }

  // Vertical grid + X labels
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
  for (let i = 0; i <= xTicks; i++) {
    const frac = i / xTicks;
    const x = pad.l + pw * frac;
    const val = xMin + frac * (xMax - xMin);
    ctx.beginPath();
    ctx.moveTo(x, pad.t);
    ctx.lineTo(x, pad.t + ph);
    ctx.stroke();
    ctx.fillText(xFmt(val), x, pad.t + ph + 6);
  }

  // Plot box border
  ctx.strokeStyle = pal.borderStrong;
  ctx.strokeRect(pad.l, pad.t, pw, ph);
}

function drawSmithGrid(
  ctx: CanvasRenderingContext2D,
  pal: Palette,
  cx: number,
  cy: number,
  R: number
): void {
  ctx.save();
  // Clip constant-r and constant-x circles to unit circle
  ctx.beginPath();
  ctx.arc(cx, cy, R, 0, Math.PI * 2);
  ctx.clip();

  ctx.strokeStyle = pal.grid;
  ctx.lineWidth = 1;

  // Constant-resistance circles: center (r/(1+r), 0), radius 1/(1+r)
  for (const r of [0.2, 0.5, 1, 2, 5]) {
    ctx.beginPath();
    ctx.arc(cx + (R * r) / (1 + r), cy, R / (1 + r), 0, Math.PI * 2);
    ctx.stroke();
  }

  // Constant-reactance arcs: center (1, 1/x), radius 1/|x|
  for (const x of [0.5, 1, 2, -0.5, -1, -2]) {
    ctx.beginPath();
    ctx.arc(cx + R, cy - R / x, R / Math.abs(x), 0, Math.PI * 2);
    ctx.stroke();
  }

  // Real axis
  ctx.strokeStyle = pal.borderStrong;
  ctx.beginPath();
  ctx.moveTo(cx - R, cy);
  ctx.lineTo(cx + R, cy);
  ctx.stroke();

  ctx.restore();

  // Outer unit circle
  ctx.strokeStyle = pal.borderStrong;
  ctx.lineWidth = 1.25;
  ctx.beginPath();
  ctx.arc(cx, cy, R, 0, Math.PI * 2);
  ctx.stroke();

  // Subtle impedance labels
  ctx.font = '10px "JetBrains Mono", Consolas, monospace';
  ctx.fillStyle = pal.text3;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
  ctx.fillText('1.0', cx, cy + 4);
  ctx.textAlign = 'left';
  ctx.fillText('0', cx - R + 3, cy + 4);
  ctx.textAlign = 'right';
  ctx.fillText('∞', cx + R - 3, cy + 4);
}

function drawLegend(
  ctx: CanvasRenderingContext2D,
  pal: Palette,
  items: { label: string; color: string }[],
  xStart: number,
  y: number
): void {
  ctx.font = '10.5px "JetBrains Mono", Consolas, monospace';
  ctx.textAlign = 'left';
  ctx.textBaseline = 'middle';
  let x = xStart;
  for (const it of items) {
    ctx.fillStyle = it.color;
    ctx.fillRect(x, y - 4, 10, 3);
    ctx.fillStyle = pal.text2;
    ctx.fillText(it.label, x + 14, y - 2);
    x += ctx.measureText(it.label).width + 28;
  }
}

function safeMinMax(vals: number[], fallbackMin: number, fallbackMax: number): [number, number] {
  let lo = Infinity;
  let hi = -Infinity;
  for (const v of vals) {
    if (Number.isFinite(v)) {
      if (v < lo) lo = v;
      if (v > hi) hi = v;
    }
  }
  if (!Number.isFinite(lo) || !Number.isFinite(hi)) return [fallbackMin, fallbackMax];
  if (Math.abs(hi - lo) < 1e-9) return [lo - 1, hi + 1];
  return [lo, hi];
}

// ---------------------------------------------------------------------------
// 1. Power Sweep / P1dB / PAE Plot
// ---------------------------------------------------------------------------

export const PowerSweepPlot: React.FC<{
  data: PowerSweepResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [hoverIdx, setHoverIdx] = useState<number | null>(null);
  const [selectedFreqIdx, setSelectedFreqIdx] = useState<number>(0);

  const distinctFreqs = useMemo(() => {
    const out: number[] = [];
    for (const p of data.points) {
      if (!out.some((f) => Math.abs(f - p.freq_hz) <= Math.max(1, Math.abs(f) * 1e-6))) {
        out.push(p.freq_hz);
      }
    }
    return out;
  }, [data.points]);

  const activeFreq = distinctFreqs[Math.min(selectedFreqIdx, Math.max(0, distinctFreqs.length - 1))];
  const pts = useMemo(() => {
    if (distinctFreqs.length <= 1) return data.points;
    return data.points.filter(
      (p) => Math.abs(p.freq_hz - activeFreq) <= Math.max(1, Math.abs(activeFreq) * 1e-6)
    );
  }, [data.points, distinctFreqs.length, activeFreq]);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const pad = { l: 46, r: 18, t: 24, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;

    if (pts.length === 0) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No power sweep points captured', w / 2, h / 2);
      return;
    }

    const [xMin, xMax] = safeMinMax(
      pts.map((p) => p.pin_dut_dbm),
      -20,
      20
    );
    const allY = pts.flatMap((p) => [p.pout_dut_dbm, p.gain_db, p.pae_pct]);
    const [rawYMin, rawYMax] = safeMinMax(allY, 0, 50);
    const yMin = Math.floor(Math.min(0, rawYMin) / 5) * 5;
    const yMax = Math.ceil((rawYMax + 4) / 5) * 5;

    drawCartesianGrid(
      ctx,
      pal,
      pad,
      w,
      h,
      xMin,
      xMax,
      yMin,
      yMax,
      (v) => `${v.toFixed(0)} dBm`,
      (v) => v.toFixed(0)
    );

    const xOf = (pin: number) => pad.l + ((pin - xMin) / (xMax - xMin)) * pw;
    const yOf = (val: number) => pad.t + (1 - (val - yMin) / (yMax - yMin)) * ph;

    // P1dB vertical dashed marker
    if (Number.isFinite(data.p1db_in_dbm) && data.p1db_in_dbm >= xMin && data.p1db_in_dbm <= xMax) {
      const px = xOf(data.p1db_in_dbm);
      ctx.save();
      ctx.setLineDash([4, 3]);
      ctx.strokeStyle = pal.fail;
      ctx.lineWidth = 1.2;
      ctx.beginPath();
      ctx.moveTo(px, pad.t);
      ctx.lineTo(px, pad.t + ph);
      ctx.stroke();
      ctx.restore();
      ctx.font = '10px "JetBrains Mono", Consolas, monospace';
      ctx.fillStyle = pal.fail;
      ctx.textAlign = px > pad.l + pw - 70 ? 'right' : 'left';
      ctx.fillText(`P1dB ${data.p1db_out_dbm.toFixed(2)} dBm`, px + (px > pad.l + pw - 70 ? -4 : 4), pad.t + 12);
    }

    const drawSeries = (getter: (p: (typeof pts)[number]) => number, color: string) => {
      ctx.beginPath();
      pts.forEach((p, idx) => {
        const x = xOf(p.pin_dut_dbm);
        const y = yOf(getter(p));
        if (idx === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      });
      ctx.strokeStyle = color;
      ctx.lineWidth = 1.8;
      ctx.stroke();

      ctx.fillStyle = color;
      pts.forEach((p) => {
        ctx.beginPath();
        ctx.arc(xOf(p.pin_dut_dbm), yOf(getter(p)), 2.2, 0, Math.PI * 2);
        ctx.fill();
      });
    };

    drawSeries((p) => p.pout_dut_dbm, pal.blue);
    drawSeries((p) => p.gain_db, pal.pass);
    drawSeries((p) => p.pae_pct, pal.warn);

    drawLegend(
      ctx,
      pal,
      [
        { label: 'Pout (dBm)', color: pal.blue },
        { label: 'Gain (dB)', color: pal.pass },
        { label: 'PAE (%)', color: pal.warn },
      ],
      pad.l + 4,
      11
    );

    if (hoverIdx !== null && pts[hoverIdx]) {
      const hp = pts[hoverIdx];
      const hx = xOf(hp.pin_dut_dbm);
      ctx.strokeStyle = pal.text3;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
      for (const [val, col] of [
        [hp.pout_dut_dbm, pal.blue],
        [hp.gain_db, pal.pass],
        [hp.pae_pct, pal.warn],
      ] as const) {
        ctx.fillStyle = col;
        ctx.beginPath();
        ctx.arc(hx, yOf(val), 4, 0, Math.PI * 2);
        ctx.fill();
      }
    }
  }, [data, pts, theme, resizeTick, hoverIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    if (pts.length === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const padL = 46;
    const padR = 18;
    const pw = rect.width - padL - padR;
    if (mx < padL || mx > rect.width - padR || pw <= 0) {
      setHoverIdx(null);
      return;
    }
    const [xMin, xMax] = safeMinMax(
      pts.map((p) => p.pin_dut_dbm),
      -20,
      20
    );
    const targetPin = xMin + ((mx - padL) / pw) * (xMax - xMin);
    let best = 0;
    let bestD = Infinity;
    pts.forEach((p, idx) => {
      const d = Math.abs(p.pin_dut_dbm - targetPin);
      if (d < bestD) {
        bestD = d;
        best = idx;
      }
    });
    setHoverIdx(best);
  };

  const hp = hoverIdx !== null ? pts[hoverIdx] : null;

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>{data.plan_name || 'Power Compression Sweep'}</span>
        <div className="row-inline">
          {distinctFreqs.length > 1 && (
            <select
              className="select mono"
              style={{ padding: '2px 6px', fontSize: 11 }}
              value={Math.min(selectedFreqIdx, distinctFreqs.length - 1)}
              onChange={(e) => {
                setSelectedFreqIdx(Number(e.target.value));
                setHoverIdx(null);
              }}
            >
              {distinctFreqs.map((f, i) => (
                <option key={f} value={i}>
                  {fmtFreq(f, 3)}
                </option>
              ))}
            </select>
          )}
          <span className="mono muted" style={{ fontWeight: 500 }}>
            {pts.length} pts · Gain {fmtNum(data.small_signal_gain_db)} dB · P1dB {fmtNum(data.p1db_out_dbm)} dBm · Peak PAE {fmtNum(data.max_pae_pct, 1)}%
          </span>
        </div>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {hp ? (
          <>
            <span>Pin {fmtNum(hp.pin_dut_dbm, 2, true)} dBm</span>
            <span style={{ color: 'var(--blue)' }}>Pout {fmtNum(hp.pout_dut_dbm, 2, true)} dBm</span>
            <span style={{ color: 'var(--pass-fg)' }}>Gain {fmtNum(hp.gain_db, 2)} dB</span>
            <span style={{ color: 'var(--warn-fg)' }}>PAE {fmtNum(hp.pae_pct, 1)}%</span>
            <span>
              Bias {fmtNum(hp.vds_v, 1)}V / {fmtNum(hp.ids_a, 3)}A
            </span>
          </>
        ) : (
          <span className="muted">Hover over trace for Pin / Pout / Gain / PAE / Bias readout</span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 2. VNA 2-Port Smith Chart & S-Parameters
// ---------------------------------------------------------------------------

export const Vna2PortPlot: React.FC<{
  data: VnaSweepResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [view, setView] = useState<'smith' | 'sparam'>('smith');
  const [hoverIdx, setHoverIdx] = useState<number | null>(null);

  const pts = data.points;

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();

    if (pts.length === 0) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No VNA S-parameter points', w / 2, h / 2);
      return;
    }

    if (view === 'smith') {
      const cx = w / 2;
      const cy = h / 2 + 6;
      const R = Math.min(w, h) * 0.41;
      drawSmithGrid(ctx, pal, cx, cy, R);

      const drawGamma = (getter: (p: (typeof pts)[number]) => ComplexVal, color: string) => {
        ctx.beginPath();
        pts.forEach((p, idx) => {
          const g = getter(p);
          const x = cx + g.re * R;
          const y = cy - g.im * R;
          if (idx === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        });
        ctx.strokeStyle = color;
        ctx.lineWidth = 1.8;
        ctx.stroke();

        // Start dot
        const g0 = getter(pts[0]);
        ctx.fillStyle = color;
        ctx.beginPath();
        ctx.arc(cx + g0.re * R, cy - g0.im * R, 3, 0, Math.PI * 2);
        ctx.fill();
      };

      drawGamma((p) => p.s11, pal.blue);
      drawGamma((p) => p.s22, pal.warn);

      drawLegend(
        ctx,
        pal,
        [
          { label: 'S11', color: pal.blue },
          { label: 'S22', color: pal.warn },
        ],
        12,
        11
      );

      if (hoverIdx !== null && pts[hoverIdx]) {
        const hp = pts[hoverIdx];
        for (const [g, col] of [
          [hp.s11, pal.blue],
          [hp.s22, pal.warn],
        ] as const) {
          ctx.fillStyle = col;
          ctx.beginPath();
          ctx.arc(cx + g.re * R, cy - g.im * R, 4.5, 0, Math.PI * 2);
          ctx.fill();
        }
      }
      return;
    }

    // Cartesian |S21|, |S11|, |S22| dB vs GHz
    const pad = { l: 46, r: 18, t: 24, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;
    const freqsGHz = pts.map((p) => p.freq_hz / 1e9);
    const [xMin, xMax] = safeMinMax(freqsGHz, 1, 6);
    const s21 = pts.map((p) => complexDb(p.s21));
    const s11 = pts.map((p) => complexDb(p.s11));
    const s22 = pts.map((p) => complexDb(p.s22));
    const [rawLo, rawHi] = safeMinMax([...s21, ...s11, ...s22], -35, 25);
    const yMin = Math.floor(Math.max(-60, rawLo - 4) / 5) * 5;
    const yMax = Math.max(yMin + 5, Math.ceil((rawHi + 4) / 5) * 5);

    drawCartesianGrid(
      ctx,
      pal,
      pad,
      w,
      h,
      xMin,
      xMax,
      yMin,
      yMax,
      (v) => `${v.toFixed(2)} GHz`,
      (v) => `${v.toFixed(0)} dB`
    );

    const xOf = (f: number) => pad.l + ((f - xMin) / (xMax - xMin)) * pw;
    const yOf = (db: number) => pad.t + (1 - (Math.max(yMin, db) - yMin) / (yMax - yMin)) * ph;

    const plotCurve = (arr: number[], col: string) => {
      ctx.beginPath();
      arr.forEach((v, idx) => {
        const x = xOf(freqsGHz[idx]);
        const y = yOf(v);
        if (idx === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      });
      ctx.strokeStyle = col;
      ctx.lineWidth = 1.8;
      ctx.stroke();
    };

    plotCurve(s21, pal.pass);
    plotCurve(s11, pal.blue);
    plotCurve(s22, pal.warn);

    drawLegend(
      ctx,
      pal,
      [
        { label: '|S21| dB', color: pal.pass },
        { label: '|S11| dB', color: pal.blue },
        { label: '|S22| dB', color: pal.warn },
      ],
      pad.l + 4,
      11
    );

    if (hoverIdx !== null && pts[hoverIdx]) {
      const hx = xOf(freqsGHz[hoverIdx]);
      ctx.strokeStyle = pal.text3;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
      for (const [arr, col] of [
        [s21, pal.pass],
        [s11, pal.blue],
        [s22, pal.warn],
      ] as const) {
        ctx.fillStyle = col;
        ctx.beginPath();
        ctx.arc(hx, yOf(arr[hoverIdx]), 4, 0, Math.PI * 2);
        ctx.fill();
      }
    }
  }, [data, pts, view, theme, resizeTick, hoverIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    if (pts.length === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const my = e.clientY - rect.top;
    if (view === 'smith') {
      const cx = rect.width / 2;
      const cy = rect.height / 2 + 6;
      const R = Math.min(rect.width, rect.height) * 0.41;
      let best = 0;
      let bestD = Infinity;
      pts.forEach((p, idx) => {
        const d1 = Math.hypot(cx + p.s11.re * R - mx, cy - p.s11.im * R - my);
        const d2 = Math.hypot(cx + p.s22.re * R - mx, cy - p.s22.im * R - my);
        const d = Math.min(d1, d2);
        if (d < bestD) {
          bestD = d;
          best = idx;
        }
      });
      setHoverIdx(bestD < 48 ? best : null);
    } else {
      const padL = 46;
      const padR = 18;
      const pw = rect.width - padL - padR;
      if (mx < padL || mx > rect.width - padR || pw <= 0) {
        setHoverIdx(null);
        return;
      }
      const f0 = pts[0].freq_hz;
      const f1 = pts[pts.length - 1].freq_hz;
      const tf = f0 + ((mx - padL) / pw) * (f1 - f0);
      let best = 0;
      let bestD = Infinity;
      pts.forEach((p, idx) => {
        const d = Math.abs(p.freq_hz - tf);
        if (d < bestD) {
          bestD = d;
          best = idx;
        }
      });
      setHoverIdx(best);
    }
  };

  const hp = hoverIdx !== null ? pts[hoverIdx] : null;

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>
          {data.plan_name || 'VNA 2-Port S-Parameters'}{' '}
          <span className="mono muted" style={{ fontWeight: 400 }}>
            ({data.calibrated ? 'SOLT Cal' : 'Raw'} · {pts.length} pts)
          </span>
        </span>
        <div className="seg-group">
          <button
            type="button"
            className={`seg-btn ${view === 'smith' ? 'active' : ''}`}
            onClick={() => setView('smith')}
          >
            Smith Chart
          </button>
          <button
            type="button"
            className={`seg-btn ${view === 'sparam' ? 'active' : ''}`}
            onClick={() => setView('sparam')}
          >
            |S| dB vs GHz
          </button>
        </div>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas plot-canvas-tall"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {hp ? (
          <>
            <span>{fmtFreq(hp.freq_hz, 3)}</span>
            <span style={{ color: 'var(--pass-fg)' }}>
              S21 {fmtNum(complexDb(hp.s21))} dB ∠{fmtNum(complexDeg(hp.s21), 1)}°
            </span>
            <span style={{ color: 'var(--blue)' }}>
              S11 {fmtNum(complexDb(hp.s11))} dB ({fmtImpedance(gammaToZ(hp.s11, data.z0_ohms || 50))})
            </span>
            <span style={{ color: 'var(--warn-fg)' }}>S22 {fmtNum(complexDb(hp.s22))} dB</span>
          </>
        ) : (
          <span className="muted">Hover trace for frequency, S21 / S11 / S22 &amp; Z(Ω) readout</span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 3. Load-Pull Smith Contours
// ---------------------------------------------------------------------------

export const LoadPullPlot: React.FC<{
  data: LoadPullResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [layer, setLayer] = useState<'both' | 'pae' | 'pout'>('both');
  const [hoverIdx, setHoverIdx] = useState<number | null>(null);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const cx = w / 2;
    const cy = h / 2 + 6;
    const R = Math.min(w, h) * 0.42;

    drawSmithGrid(ctx, pal, cx, cy, R);

    // Measured Gamma_L grid dots
    for (let i = 0; i < data.points.length; i++) {
      const p = data.points[i];
      const x = cx + p.gamma_load.re * R;
      const y = cy - p.gamma_load.im * R;
      ctx.fillStyle = i === hoverIdx ? pal.text : pal.text3;
      ctx.beginPath();
      ctx.arc(x, y, i === hoverIdx ? 4.5 : 2.1, 0, Math.PI * 2);
      ctx.fill();
    }

    const drawContours = (contours: typeof data.pae_contours, color: string, dashed: boolean) => {
      ctx.save();
      if (dashed) ctx.setLineDash([4, 3]);
      ctx.strokeStyle = color;
      ctx.lineWidth = 1.5;
      for (const c of contours) {
        if (c.gamma_ring.length < 2) continue;
        ctx.beginPath();
        c.gamma_ring.forEach((g, idx) => {
          const x = cx + g.re * R;
          const y = cy - g.im * R;
          if (idx === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        });
        ctx.closePath();
        ctx.stroke();

        // Label at topmost point of contour
        let topPt = c.gamma_ring[0];
        for (const g of c.gamma_ring) {
          if (g.im > topPt.im) topPt = g;
        }
        ctx.font = '9.5px "JetBrains Mono", Consolas, monospace';
        ctx.fillStyle = color;
        ctx.textAlign = 'center';
        ctx.fillText(c.level_value.toFixed(1), cx + topPt.re * R, cy - topPt.im * R - 3);
      }
      ctx.restore();
    };

    if (layer === 'both' || layer === 'pae') {
      drawContours(data.pae_contours, pal.pass, false);
    }
    if (layer === 'both' || layer === 'pout') {
      drawContours(data.pout_contours, pal.blue, true);
    }

    // Optimal Gamma markers
    const drawMarker = (g: ComplexVal, col: string, label: string) => {
      const mx = cx + g.re * R;
      const my = cy - g.im * R;
      ctx.strokeStyle = col;
      ctx.lineWidth = 1.8;
      ctx.beginPath();
      ctx.moveTo(mx - 6, my);
      ctx.lineTo(mx + 6, my);
      ctx.moveTo(mx, my - 6);
      ctx.lineTo(mx, my + 6);
      ctx.stroke();
      ctx.beginPath();
      ctx.arc(mx, my, 4, 0, Math.PI * 2);
      ctx.stroke();
      ctx.font = '10px "JetBrains Mono", Consolas, monospace';
      ctx.fillStyle = col;
      ctx.textAlign = 'left';
      ctx.fillText(label, mx + 7, my - 4);
    };

    drawMarker(data.opt_gamma_pae, pal.pass, `PAE* ${data.max_pae_pct.toFixed(1)}%`);
    drawMarker(data.opt_gamma_pout, pal.blue, `Pout* ${data.max_pout_dbm.toFixed(1)}`);

    drawLegend(
      ctx,
      pal,
      [
        { label: 'PAE Contours (%)', color: pal.pass },
        { label: 'Pout Contours (dBm)', color: pal.blue },
        { label: 'ΓL Grid', color: pal.text3 },
      ],
      12,
      11
    );
  }, [data, layer, theme, resizeTick, hoverIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    if (data.points.length === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const my = e.clientY - rect.top;
    const cx = rect.width / 2;
    const cy = rect.height / 2 + 6;
    const R = Math.min(rect.width, rect.height) * 0.42;
    let best = 0;
    let bestD = Infinity;
    data.points.forEach((p, idx) => {
      const d = Math.hypot(cx + p.gamma_load.re * R - mx, cy - p.gamma_load.im * R - my);
      if (d < bestD) {
        bestD = d;
        best = idx;
      }
    });
    setHoverIdx(bestD < 36 ? best : null);
  };

  const hp = hoverIdx !== null ? data.points[hoverIdx] : null;

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>
          {data.plan_name || 'Load-Pull Contours'}{' '}
          <span className="mono muted" style={{ fontWeight: 400 }}>
            ({fmtFreq(data.freq_hz, 2)} · {data.points.length} ΓL states)
          </span>
        </span>
        <div className="seg-group">
          {(['both', 'pae', 'pout'] as const).map((m) => (
            <button
              key={m}
              type="button"
              className={`seg-btn ${layer === m ? 'active' : ''}`}
              onClick={() => setLayer(m)}
            >
              {m === 'both' ? 'Both' : m === 'pae' ? 'PAE' : 'Pout'}
            </button>
          ))}
        </div>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas plot-canvas-tall"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {hp ? (
          <>
            <span>ΓL {fmtGammaPolar(hp.gamma_load)}</span>
            <span>Z {fmtImpedance(hp.z_load_ohm)}</span>
            <span style={{ color: 'var(--pass-fg)' }}>PAE {fmtNum(hp.pae_pct, 1)}%</span>
            <span style={{ color: 'var(--blue)' }}>Pout {fmtNum(hp.pout_dbm, 2)} dBm</span>
            <span>Gain {fmtNum(hp.gain_db, 2)} dB</span>
          </>
        ) : (
          <span className="muted">
            Opt PAE ΓL {fmtGammaPolar(data.opt_gamma_pae)} · Opt Pout ΓL {fmtGammaPolar(data.opt_gamma_pout)}
          </span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 4. Wafer Prober Die-Map
// ---------------------------------------------------------------------------

export const WaferMapPlot: React.FC<{
  data: WaferMapResult;
  theme: ThemeMode;
  selectedDie: WaferDieResult | null;
  onSelectDie: (die: WaferDieResult) => void;
}> = ({ data, theme, selectedDie, onSelectDie }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [hoverDie, setHoverDie] = useState<WaferDieResult | null>(null);

  const layout = useMemo(() => {
    const r = Math.max(1, data.wafer_radius_dies || 3);
    let maxCoord = r;
    for (const d of data.dies) {
      maxCoord = Math.max(maxCoord, Math.abs(d.col), Math.abs(d.row));
    }
    return { maxCoord };
  }, [data]);

  const computeDieBoxes = (w: number, h: number) => {
    const cx = w / 2;
    const cy = h / 2 + 4;
    const R = Math.min(w, h) * 0.43;
    const gridCount = layout.maxCoord * 2 + 1;
    const step = (R * 1.78) / gridCount;
    const size = Math.max(6, step * 0.84);
    const boxes = data.dies.map((d) => ({
      die: d,
      x: cx + d.col * step - size / 2,
      y: cy - d.row * step - size / 2,
      size,
    }));
    return { cx, cy, R, boxes };
  };

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const { cx, cy, R, boxes } = computeDieBoxes(w, h);

    // Wafer circular outline with orientation flat at bottom
    ctx.strokeStyle = pal.borderStrong;
    ctx.lineWidth = 1.4;
    ctx.beginPath();
    ctx.arc(cx, cy, R, -Math.PI * 0.42, Math.PI * 1.42);
    ctx.stroke();

    // Subtle notch line at bottom
    const ny = cy + R * 0.96;
    ctx.beginPath();
    ctx.moveTo(cx - R * 0.25, ny);
    ctx.lineTo(cx + R * 0.25, ny);
    ctx.stroke();

    for (const b of boxes) {
      const fill =
        b.die.outcome === 'Pass'
          ? pal.pass
          : b.die.outcome === 'Marginal'
          ? pal.warn
          : pal.fail;
      const isSel =
        selectedDie && selectedDie.col === b.die.col && selectedDie.row === b.die.row;
      const isHov = hoverDie && hoverDie.col === b.die.col && hoverDie.row === b.die.row;

      ctx.fillStyle = fill;
      ctx.globalAlpha = isSel || isHov ? 1 : 0.78;
      ctx.fillRect(b.x, b.y, b.size, b.size);
      ctx.globalAlpha = 1;

      if (isSel || isHov) {
        ctx.strokeStyle = pal.text;
        ctx.lineWidth = isSel ? 2 : 1.2;
        ctx.strokeRect(b.x - 1, b.y - 1, b.size + 2, b.size + 2);
      }
    }

    drawLegend(
      ctx,
      pal,
      [
        { label: `Pass (${data.pass_count})`, color: pal.pass },
        { label: `Marginal (${data.marginal_count})`, color: pal.warn },
        { label: `Fail (${data.fail_count})`, color: pal.fail },
      ],
      12,
      11
    );
  }, [data, theme, resizeTick, selectedDie, hoverDie]);

  const hitTest = (e: React.MouseEvent<HTMLCanvasElement>): WaferDieResult | null => {
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const my = e.clientY - rect.top;
    const { boxes } = computeDieBoxes(rect.width, rect.height);
    for (const b of boxes) {
      if (mx >= b.x && mx <= b.x + b.size && my >= b.y && my <= b.y + b.size) {
        return b.die;
      }
    }
    return null;
  };

  const shown = hoverDie ?? selectedDie;

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>
          Wafer {data.wafer_id || 'Die Map'}{' '}
          <span className="mono muted" style={{ fontWeight: 400 }}>
            ({data.dies.length} dies · Yield {fmtNum(data.yield_pct, 1)}%)
          </span>
        </span>
        <span className="mono muted" style={{ fontWeight: 500 }}>
          Click any die to inspect
        </span>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas plot-canvas-tall"
          style={{ cursor: 'pointer' }}
          onMouseMove={(e) => setHoverDie(hitTest(e))}
          onMouseLeave={() => setHoverDie(null)}
          onClick={(e) => {
            const hit = hitTest(e);
            if (hit) onSelectDie(hit);
          }}
        />
      </div>
      <div className="plot-readout">
        {shown ? (
          <>
            <span>
              Die ({shown.col}, {shown.row})
            </span>
            <span>Gain {fmtNum(shown.gain_db, 2)} dB</span>
            <span>P1dB {fmtNum(shown.p1db_dbm, 2)} dBm</span>
            <span>PAE {fmtNum(shown.pae_pct, 1)}%</span>
            <span>NF {fmtNum(shown.nf_db, 2)} dB</span>
            <span
              style={{
                color:
                  shown.outcome === 'Pass'
                    ? 'var(--pass-fg)'
                    : shown.outcome === 'Marginal'
                    ? 'var(--warn-fg)'
                    : 'var(--fail-fg)',
              }}
            >
              {shown.outcome.toUpperCase()}
            </span>
          </>
        ) : (
          <span className="muted">Hover or click any die for Gain / P1dB / PAE / NF readout</span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 5. 4-Port Mixed-Mode S-Params & IFFT TDR Impedance
// ---------------------------------------------------------------------------

export const Vna4PortTdrPlot: React.FC<{
  data: Vna4PortResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [view, setView] = useState<'mixed' | 'tdr'>('mixed');
  const [hoverIdx, setHoverIdx] = useState<number | null>(null);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const pad = { l: 48, r: 18, t: 24, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;

    if (view === 'mixed') {
      const pts = data.points;
      if (pts.length === 0) {
        ctx.fillStyle = pal.text3;
        ctx.font = '12px sans-serif';
        ctx.textAlign = 'center';
        ctx.fillText('No 4-port mixed-mode points', w / 2, h / 2);
        return;
      }
      const freqsGHz = pts.map((p) => p.freq_hz / 1e9);
      const [xMin, xMax] = safeMinMax(freqsGHz, 1, 6);
      const sdd21 = pts.map((p) => complexDb(p.sdd21));
      const scd21 = pts.map((p) => complexDb(p.scd21));
      const sdd11 = pts.map((p) => complexDb(p.sdd11));
      const [lo, hi] = safeMinMax([...sdd21, ...scd21, ...sdd11], -70, 25);
      const yMin = Math.floor(Math.max(-90, lo - 4) / 10) * 10;
      const yMax = Math.max(yMin + 10, Math.ceil((hi + 4) / 10) * 10);

      drawCartesianGrid(
        ctx,
        pal,
        pad,
        w,
        h,
        xMin,
        xMax,
        yMin,
        yMax,
        (v) => `${v.toFixed(2)} GHz`,
        (v) => `${v.toFixed(0)} dB`
      );

      const xOf = (f: number) => pad.l + ((f - xMin) / (xMax - xMin)) * pw;
      const yOf = (v: number) => pad.t + (1 - (Math.max(yMin, v) - yMin) / (yMax - yMin)) * ph;

      const drawCurve = (arr: number[], col: string) => {
        ctx.beginPath();
        arr.forEach((v, idx) => {
          const x = xOf(freqsGHz[idx]);
          const y = yOf(v);
          if (idx === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        });
        ctx.strokeStyle = col;
        ctx.lineWidth = 1.8;
        ctx.stroke();
      };

      drawCurve(sdd21, pal.pass);
      drawCurve(scd21, pal.warn);
      drawCurve(sdd11, pal.blue);

      drawLegend(
        ctx,
        pal,
        [
          { label: '|SDD21|', color: pal.pass },
          { label: '|SCD21|', color: pal.warn },
          { label: '|SDD11|', color: pal.blue },
        ],
        pad.l + 4,
        11
      );

      if (hoverIdx !== null && pts[hoverIdx]) {
        const hx = xOf(freqsGHz[hoverIdx]);
        ctx.strokeStyle = pal.text3;
        ctx.beginPath();
        ctx.moveTo(hx, pad.t);
        ctx.lineTo(hx, pad.t + ph);
        ctx.stroke();
      }
      return;
    }

    // TDR Impedance vs Time (ns)
    const tdr = data.tdr_trace;
    if (tdr.length === 0) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No TDR trace points', w / 2, h / 2);
      return;
    }
    const times = tdr.map((t) => t.time_ns);
    const zVals = tdr.map((t) => Math.min(250, Math.max(0, t.impedance_ohm)));
    const [xMin, xMax] = safeMinMax(times, 0, 5);
    const [lo, hi] = safeMinMax([...zVals, data.z0_ohms || 50], 30, 110);
    const yMin = Math.max(0, Math.floor((lo - 5) / 10) * 10);
    const yMax = Math.max(yMin + 10, Math.ceil((hi + 5) / 10) * 10);

    drawCartesianGrid(
      ctx,
      pal,
      pad,
      w,
      h,
      xMin,
      xMax,
      yMin,
      yMax,
      (v) => `${v.toFixed(2)} ns`,
      (v) => `${v.toFixed(0)} Ω`
    );

    const xOf = (t: number) => pad.l + ((t - xMin) / (xMax - xMin)) * pw;
    const yOf = (z: number) => pad.t + (1 - (z - yMin) / (yMax - yMin)) * ph;

    // Reference Z0 dashed line
    const refZ = data.z0_ohms || 50;
    if (refZ >= yMin && refZ <= yMax) {
      ctx.save();
      ctx.setLineDash([4, 3]);
      ctx.strokeStyle = pal.text3;
      ctx.beginPath();
      ctx.moveTo(pad.l, yOf(refZ));
      ctx.lineTo(pad.l + pw, yOf(refZ));
      ctx.stroke();
      ctx.restore();
    }

    ctx.beginPath();
    tdr.forEach((pt, idx) => {
      const x = xOf(pt.time_ns);
      const y = yOf(zVals[idx]);
      if (idx === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    });
    ctx.strokeStyle = pal.blue;
    ctx.lineWidth = 1.8;
    ctx.stroke();

    drawLegend(
      ctx,
      pal,
      [{ label: 'TDR Z(t) Ω', color: pal.blue }],
      pad.l + 4,
      11
    );

    if (hoverIdx !== null && tdr[hoverIdx]) {
      const hx = xOf(tdr[hoverIdx].time_ns);
      const hy = yOf(zVals[hoverIdx]);
      ctx.strokeStyle = pal.text3;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
      ctx.fillStyle = pal.blue;
      ctx.beginPath();
      ctx.arc(hx, hy, 4, 0, Math.PI * 2);
      ctx.fill();
    }
  }, [data, view, theme, resizeTick, hoverIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const padL = 48;
    const padR = 18;
    const pw = rect.width - padL - padR;
    if (mx < padL || mx > rect.width - padR || pw <= 0) {
      setHoverIdx(null);
      return;
    }
    const frac = (mx - padL) / pw;
    const arr = view === 'mixed' ? data.points : data.tdr_trace;
    if (arr.length === 0) return;
    const idx = Math.max(0, Math.min(arr.length - 1, Math.round(frac * (arr.length - 1))));
    setHoverIdx(idx);
  };

  const hpMix = view === 'mixed' && hoverIdx !== null ? data.points[hoverIdx] : null;
  const hpTdr = view === 'tdr' && hoverIdx !== null ? data.tdr_trace[hoverIdx] : null;

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>{data.plan_name || '4-Port Mixed-Mode & TDR'}</span>
        <div className="seg-group">
          <button
            type="button"
            className={`seg-btn ${view === 'mixed' ? 'active' : ''}`}
            onClick={() => {
              setHoverIdx(null);
              setView('mixed');
            }}
          >
            Mixed-Mode S-Params
          </button>
          <button
            type="button"
            className={`seg-btn ${view === 'tdr' ? 'active' : ''}`}
            onClick={() => {
              setHoverIdx(null);
              setView('tdr');
            }}
          >
            IFFT TDR (Ω)
          </button>
        </div>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {hpMix ? (
          <>
            <span>{fmtFreq(hpMix.freq_hz, 3)}</span>
            <span style={{ color: 'var(--pass-fg)' }}>|SDD21| {fmtNum(complexDb(hpMix.sdd21))} dB</span>
            <span style={{ color: 'var(--warn-fg)' }}>|SCD21| {fmtNum(complexDb(hpMix.scd21))} dB</span>
            <span style={{ color: 'var(--blue)' }}>|SDD11| {fmtNum(complexDb(hpMix.sdd11))} dB</span>
          </>
        ) : hpTdr ? (
          <>
            <span>t = {fmtNum(hpTdr.time_ns, 3)} ns</span>
            <span>d = {fmtNum(hpTdr.distance_mm, 1)} mm</span>
            <span style={{ color: 'var(--blue)' }}>Z = {fmtNum(hpTdr.impedance_ohm, 2)} Ω</span>
            <span>ρ = {fmtNum(hpTdr.rho, 4)}</span>
          </>
        ) : (
          <span className="muted">
            Min |SDD21| {fmtNum(data.min_sdd21_db)} dB · Max |SCD21| {fmtNum(data.max_scd21_db)} dB · Peak TDR {fmtNum(data.peak_tdr_ohm, 1)} Ω
          </span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 6. Spectrum / Harmonics / ACPR
// ---------------------------------------------------------------------------

export const SpectrumPlot: React.FC<{
  data: SpectrumResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [hoverIdx, setHoverIdx] = useState<number | null>(null);

  const count = Math.min(data.freqs_hz.length, data.power_dbm.length);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const pad = { l: 48, r: 18, t: 24, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;

    if (count === 0) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No spectrum trace samples', w / 2, h / 2);
      return;
    }

    const freqsGHz = data.freqs_hz.slice(0, count).map((f) => f / 1e9);
    const pwrs = data.power_dbm.slice(0, count);
    const [xMin, xMax] = safeMinMax(freqsGHz, 1, 10);
    const [lo, hi] = safeMinMax(pwrs, -120, 35);
    const yMin = Math.floor((lo - 5) / 10) * 10;
    const yMax = Math.ceil((hi + 8) / 10) * 10;

    drawCartesianGrid(
      ctx,
      pal,
      pad,
      w,
      h,
      xMin,
      xMax,
      yMin,
      yMax,
      (v) => `${v.toFixed(1)} GHz`,
      (v) => `${v.toFixed(0)} dBm`
    );

    const xOf = (fGHz: number) => pad.l + ((fGHz - xMin) / (xMax - xMin)) * pw;
    const yOf = (dbm: number) => pad.t + (1 - (dbm - yMin) / (yMax - yMin)) * ph;

    ctx.beginPath();
    for (let i = 0; i < count; i++) {
      const x = xOf(freqsGHz[i]);
      const y = yOf(pwrs[i]);
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.strokeStyle = pal.blue;
    ctx.lineWidth = 1.5;
    ctx.stroke();

    // Harmonic markers
    ctx.font = '10px "JetBrains Mono", Consolas, monospace';
    for (const hk of data.harmonics) {
      const fGHz = hk.freq_hz / 1e9;
      if (fGHz < xMin || fGHz > xMax) continue;
      const hx = xOf(fGHz);
      const hy = yOf(hk.power_dbm);
      ctx.fillStyle = hk.order === 1 ? pal.pass : pal.warn;
      ctx.beginPath();
      ctx.moveTo(hx, hy - 2);
      ctx.lineTo(hx - 4, hy - 9);
      ctx.lineTo(hx + 4, hy - 9);
      ctx.closePath();
      ctx.fill();
      ctx.textAlign = 'center';
      ctx.fillText(`H${hk.order}`, hx, Math.max(pad.t + 10, hy - 12));
    }

    drawLegend(
      ctx,
      pal,
      [
        { label: 'Trace (dBm)', color: pal.blue },
        { label: 'Fundamental (H1)', color: pal.pass },
        { label: 'Harmonics (H2+)', color: pal.warn },
      ],
      pad.l + 4,
      11
    );

    if (hoverIdx !== null && hoverIdx < count) {
      const hx = xOf(freqsGHz[hoverIdx]);
      const hy = yOf(pwrs[hoverIdx]);
      ctx.strokeStyle = pal.text3;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
      ctx.fillStyle = pal.text;
      ctx.beginPath();
      ctx.arc(hx, hy, 3.5, 0, Math.PI * 2);
      ctx.fill();
    }
  }, [data, count, theme, resizeTick, hoverIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    if (count === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const padL = 48;
    const padR = 18;
    const pw = rect.width - padL - padR;
    if (mx < padL || mx > rect.width - padR || pw <= 0) {
      setHoverIdx(null);
      return;
    }
    const idx = Math.max(0, Math.min(count - 1, Math.round(((mx - padL) / pw) * (count - 1))));
    setHoverIdx(idx);
  };

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>{data.plan_name || 'Spectrum & Harmonics'}</span>
        <span className="mono muted" style={{ fontWeight: 500 }}>
          RBW {fmtFreq(data.rbw_hz, 0)} · ACPR {fmtNum(data.acpr_lower_dbc, 1)} / {fmtNum(data.acpr_upper_dbc, 1)} dBc
        </span>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {hoverIdx !== null && hoverIdx < count ? (
          <>
            <span>Freq {fmtFreq(data.freqs_hz[hoverIdx], 4)}</span>
            <span style={{ color: 'var(--blue)' }}>Level {fmtNum(data.power_dbm[hoverIdx], 2)} dBm</span>
          </>
        ) : (
          <span className="muted">
            Ch Power {fmtNum(data.channel_power_dbm, 2)} dBm · {data.harmonics.length} harmonic markers
          </span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 7. Two-Tone IMD3 / OIP3
// ---------------------------------------------------------------------------

export const Imd3Plot: React.FC<{
  data: Imd3Result;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [view, setView] = useState<'tones' | 'sweep'>('tones');
  const [ptIdx, setPtIdx] = useState(0);
  const [hoverSweepIdx, setHoverSweepIdx] = useState<number | null>(null);

  const safeIdx = Math.min(ptIdx, Math.max(0, data.points.length - 1));
  const pt =
    view === 'sweep' && hoverSweepIdx !== null && data.points[hoverSweepIdx]
      ? data.points[hoverSweepIdx]
      : data.points[safeIdx];

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const pad = { l: 48, r: 18, t: 24, b: 30 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;

    if (!pt) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No IMD3 points captured', w / 2, h / 2);
      return;
    }

    if (view === 'tones') {
      const dfMHz =
        Number.isFinite(pt.tone_spacing_hz) && pt.tone_spacing_hz > 0
          ? pt.tone_spacing_hz / 1e6
          : 1.0;
      const bars = [
        { x: -1.5 * dfMHz, y: pt.p_im3_low_dbm, label: 'IM3-L', col: pal.warn },
        { x: -0.5 * dfMHz, y: pt.p_fund_low_dbm, label: 'f1', col: pal.blue },
        { x: 0.5 * dfMHz, y: pt.p_fund_high_dbm, label: 'f2', col: pal.blue },
        { x: 1.5 * dfMHz, y: pt.p_im3_high_dbm, label: 'IM3-H', col: pal.warn },
      ];
      const [lo, hi] = safeMinMax(bars.map((b) => b.y), -80, 30);
      const yMin = Math.floor((lo - 15) / 10) * 10;
      const yMax = Math.ceil((hi + 10) / 10) * 10;
      const xMin = -2.2 * dfMHz;
      const xMax = 2.2 * dfMHz;

      drawCartesianGrid(
        ctx,
        pal,
        pad,
        w,
        h,
        xMin,
        xMax,
        yMin,
        yMax,
        (v) => `${v >= 0 ? '+' : ''}${v.toFixed(1)} MHz`,
        (v) => `${v.toFixed(0)} dBm`
      );

      const xOf = (dx: number) => pad.l + ((dx - xMin) / (xMax - xMin)) * pw;
      const yOf = (dbm: number) => pad.t + (1 - (dbm - yMin) / (yMax - yMin)) * ph;

      // Noise floor baseline
      ctx.strokeStyle = pal.borderStrong;
      ctx.lineWidth = 1.2;
      ctx.beginPath();
      ctx.moveTo(pad.l, pad.t + ph - 6);
      ctx.lineTo(pad.l + pw, pad.t + ph - 6);
      ctx.stroke();

      ctx.font = '10.5px "JetBrains Mono", Consolas, monospace';
      ctx.textAlign = 'center';
      for (const b of bars) {
        const bx = xOf(b.x);
        const by = yOf(b.y);
        ctx.strokeStyle = b.col;
        ctx.lineWidth = 3;
        ctx.beginPath();
        ctx.moveTo(bx, pad.t + ph - 6);
        ctx.lineTo(bx, by);
        ctx.stroke();
        ctx.fillStyle = b.col;
        ctx.beginPath();
        ctx.arc(bx, by, 3.5, 0, Math.PI * 2);
        ctx.fill();
        ctx.fillText(`${b.label} (${b.y.toFixed(1)})`, bx, Math.max(pad.t + 10, by - 8));
      }

      drawLegend(
        ctx,
        pal,
        [
          { label: 'Fundamentals (f1/f2)', color: pal.blue },
          { label: 'IM3 Spurs', color: pal.warn },
        ],
        pad.l + 4,
        11
      );
      return;
    }

    // Sweep view: OIP3 & IMD3 vs Pin
    const pins = data.points.map((p) => p.pin_per_tone_dbm);
    const [xMin, xMax] = safeMinMax(pins, -10, 10);
    const allY = data.points.flatMap((p) => [p.oip3_dbm, Math.abs(p.imd3_dbc)]);
    const [lo, hi] = safeMinMax(allY, 20, 60);
    const yMin = Math.floor((lo - 5) / 5) * 5;
    const yMax = Math.ceil((hi + 5) / 5) * 5;

    drawCartesianGrid(
      ctx,
      pal,
      pad,
      w,
      h,
      xMin,
      xMax,
      yMin,
      yMax,
      (v) => `${v.toFixed(1)} dBm`,
      (v) => `${v.toFixed(0)}`
    );

    const xOf = (x: number) => pad.l + ((x - xMin) / (xMax - xMin)) * pw;
    const yOf = (y: number) => pad.t + (1 - (y - yMin) / (yMax - yMin)) * ph;

    const drawLine = (fn: (p: typeof pt) => number, col: string) => {
      ctx.beginPath();
      data.points.forEach((p, idx) => {
        const x = xOf(p.pin_per_tone_dbm);
        const y = yOf(fn(p));
        if (idx === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      });
      ctx.strokeStyle = col;
      ctx.lineWidth = 2;
      ctx.stroke();
      ctx.fillStyle = col;
      data.points.forEach((p) => {
        ctx.beginPath();
        ctx.arc(xOf(p.pin_per_tone_dbm), yOf(fn(p)), 3.2, 0, Math.PI * 2);
        ctx.fill();
      });
    };

    drawLine((p) => p.oip3_dbm, pal.pass);
    drawLine((p) => Math.abs(p.imd3_dbc), pal.warn);

    drawLegend(
      ctx,
      pal,
      [
        { label: 'OIP3 (dBm)', color: pal.pass },
        { label: '|IMD3| (dBc)', color: pal.warn },
      ],
      pad.l + 4,
      11
    );

    if (hoverSweepIdx !== null && data.points[hoverSweepIdx]) {
      const hp = data.points[hoverSweepIdx];
      const hx = xOf(hp.pin_per_tone_dbm);
      ctx.strokeStyle = pal.text3;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
    }
  }, [data, pt, view, theme, resizeTick, hoverSweepIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    if (view !== 'sweep' || data.points.length === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const padL = 48;
    const padR = 18;
    const pw = rect.width - padL - padR;
    if (mx < padL || mx > rect.width - padR || pw <= 0) {
      setHoverSweepIdx(null);
      return;
    }
    const idx = Math.max(
      0,
      Math.min(data.points.length - 1, Math.round(((mx - padL) / pw) * (data.points.length - 1)))
    );
    setHoverSweepIdx(idx);
  };

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>{data.plan_name || 'Two-Tone IMD3 / OIP3'}</span>
        <div className="row-inline">
          {view === 'tones' && data.points.length > 1 && (
            <select
              className="select mono"
              style={{ padding: '2px 6px', fontSize: '11px' }}
              value={safeIdx}
              onChange={(e) => setPtIdx(Number(e.target.value))}
            >
              {data.points.map((p, i) => (
                <option key={i} value={i}>
                  Pin {fmtNum(p.pin_per_tone_dbm, 1, true)} dBm
                </option>
              ))}
            </select>
          )}
          <div className="seg-group">
            <button
              type="button"
              className={`seg-btn ${view === 'tones' ? 'active' : ''}`}
              onClick={() => setView('tones')}
            >
              Two-Tone Spurs
            </button>
            <button
              type="button"
              className={`seg-btn ${view === 'sweep' ? 'active' : ''}`}
              onClick={() => setView('sweep')}
            >
              OIP3 vs Pin
            </button>
          </div>
        </div>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverSweepIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {pt ? (
          <>
            <span>f0 {fmtFreq(pt.center_freq_hz, 3)} (Δf {fmtFreq(pt.tone_spacing_hz, 1)})</span>
            <span style={{ color: 'var(--pass-fg)' }}>OIP3 {fmtNum(pt.oip3_dbm, 2)} dBm</span>
            <span>IIP3 {fmtNum(pt.iip3_dbm, 2)} dBm</span>
            <span style={{ color: 'var(--warn-fg)' }}>IMD3 {fmtNum(pt.imd3_dbc, 2)} dBc</span>
            <span>SFDR {fmtNum(pt.sfdr_db, 1)} dB</span>
          </>
        ) : (
          <span className="muted">No IMD3 points</span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 8. Noise Figure & Gain vs GHz
// ---------------------------------------------------------------------------

export const NoiseFigurePlot: React.FC<{
  data: NoiseFigureResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [hoverIdx, setHoverIdx] = useState<number | null>(null);

  const pts = data.points;

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const pad = { l: 46, r: 46, t: 24, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;

    if (pts.length === 0) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No noise figure points', w / 2, h / 2);
      return;
    }

    const freqs = pts.map((p) => p.freq_hz / 1e9);
    const [xMin, xMax] = safeMinMax(freqs, 1, 4);
    const [nfLo, nfHi] = safeMinMax(pts.map((p) => p.nf_dut_db), 0, 5);
    const yMin = Math.max(0, Math.floor((nfLo - 0.5) * 2) / 2);
    const yMax = Math.max(yMin + 0.5, Math.ceil((nfHi + 0.8) * 2) / 2);

    const [gLo, gHi] = safeMinMax(pts.map((p) => p.dut_gain_db), 10, 25);
    const gMin = Math.floor(gLo - 2);
    const gMax = Math.max(gMin + 1, Math.ceil(gHi + 2));

    drawCartesianGrid(
      ctx,
      pal,
      pad,
      w,
      h,
      xMin,
      xMax,
      yMin,
      yMax,
      (v) => `${v.toFixed(2)} GHz`,
      (v) => `${v.toFixed(1)} dB`
    );

    // Right Y axis labels for Gain
    ctx.font = '10.5px "JetBrains Mono", Consolas, monospace';
    ctx.fillStyle = pal.pass;
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    for (let i = 0; i <= 4; i++) {
      const frac = i / 4;
      const y = pad.t + ph * frac;
      const val = gMax - frac * (gMax - gMin);
      ctx.fillText(`${val.toFixed(0)}`, pad.l + pw + 6, y);
    }

    const xOf = (f: number) => pad.l + ((f - xMin) / (xMax - xMin)) * pw;
    const yNf = (nf: number) => pad.t + (1 - (nf - yMin) / (yMax - yMin)) * ph;
    const yG = (g: number) => pad.t + (1 - (g - gMin) / (gMax - gMin)) * ph;

    // NF curve
    ctx.beginPath();
    pts.forEach((p, idx) => {
      const x = xOf(freqs[idx]);
      const y = yNf(p.nf_dut_db);
      if (idx === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    });
    ctx.strokeStyle = pal.blue;
    ctx.lineWidth = 2;
    ctx.stroke();

    // Gain curve
    ctx.beginPath();
    pts.forEach((p, idx) => {
      const x = xOf(freqs[idx]);
      const y = yG(p.dut_gain_db);
      if (idx === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    });
    ctx.strokeStyle = pal.pass;
    ctx.lineWidth = 1.6;
    ctx.stroke();

    pts.forEach((p, idx) => {
      ctx.fillStyle = pal.blue;
      ctx.beginPath();
      ctx.arc(xOf(freqs[idx]), yNf(p.nf_dut_db), 2.5, 0, Math.PI * 2);
      ctx.fill();
    });

    drawLegend(
      ctx,
      pal,
      [
        { label: 'NF_dut (dB, Left)', color: pal.blue },
        { label: 'Gain (dB, Right)', color: pal.pass },
      ],
      pad.l + 4,
      11
    );

    if (hoverIdx !== null && pts[hoverIdx]) {
      const hx = xOf(freqs[hoverIdx]);
      ctx.strokeStyle = pal.text3;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
      ctx.fillStyle = pal.blue;
      ctx.beginPath();
      ctx.arc(hx, yNf(pts[hoverIdx].nf_dut_db), 4, 0, Math.PI * 2);
      ctx.fill();
      ctx.fillStyle = pal.pass;
      ctx.beginPath();
      ctx.arc(hx, yG(pts[hoverIdx].dut_gain_db), 4, 0, Math.PI * 2);
      ctx.fill();
    }
  }, [data, pts, theme, resizeTick, hoverIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    if (pts.length === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const padL = 46;
    const padR = 46;
    const pw = rect.width - padL - padR;
    if (mx < padL || mx > rect.width - padR || pw <= 0) {
      setHoverIdx(null);
      return;
    }
    const idx = Math.max(0, Math.min(pts.length - 1, Math.round(((mx - padL) / pw) * (pts.length - 1))));
    setHoverIdx(idx);
  };

  const hp = hoverIdx !== null ? pts[hoverIdx] : null;

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>{data.plan_name || 'Noise Figure (Y-Factor)'}</span>
        <span className="mono muted" style={{ fontWeight: 500 }}>
          Avg NF {fmtNum(data.avg_nf_db, 2)} dB (min {fmtNum(data.min_nf_db, 2)} / max {fmtNum(data.max_nf_db, 2)})
        </span>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {hp ? (
          <>
            <span>{fmtFreq(hp.freq_hz, 3)}</span>
            <span style={{ color: 'var(--blue)' }}>NF_dut {fmtNum(hp.nf_dut_db, 2)} dB</span>
            <span style={{ color: 'var(--pass-fg)' }}>Gain {fmtNum(hp.dut_gain_db, 2)} dB</span>
            <span>ENR {fmtNum(hp.enr_db, 2)} dB</span>
            <span>Y-Factor {fmtNum(hp.y_factor_db, 2)} dB</span>
          </>
        ) : (
          <span className="muted">Hover trace for NF_dut, Gain, ENR &amp; Y-Factor readout</span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 9. Phase Noise (Log Offset Frequency)
// ---------------------------------------------------------------------------

export const PhaseNoisePlot: React.FC<{
  data: PhaseNoiseResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [hoverIdx, setHoverIdx] = useState<number | null>(null);

  const pts = useMemo(
    () =>
      data.points.filter(
        (p) =>
          Number.isFinite(p.offset_hz) &&
          p.offset_hz > 0 &&
          Number.isFinite(p.dbc_per_hz)
      ),
    [data.points]
  );

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const pad = { l: 54, r: 18, t: 24, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;

    if (pts.length === 0) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No phase noise points', w / 2, h / 2);
      return;
    }

    const logF = pts.map((p) => Math.log10(p.offset_hz));
    const [rawLogMin, rawLogMax] = safeMinMax(logF, 3, 7);
    const xMin = Math.floor(rawLogMin);
    const xMax = Math.max(xMin + 1, Math.ceil(rawLogMax));
    const [lo, hi] = safeMinMax(pts.map((p) => p.dbc_per_hz), -165, -70);
    const yMin = Math.floor((lo - 5) / 10) * 10;
    const yMax = Math.ceil((hi + 5) / 10) * 10;

    // Decade grid
    ctx.strokeStyle = pal.grid;
    ctx.lineWidth = 1;
    ctx.font = '10.5px "JetBrains Mono", Consolas, monospace';
    ctx.fillStyle = pal.text3;

    const yTicks = 5;
    ctx.textAlign = 'right';
    ctx.textBaseline = 'middle';
    for (let i = 0; i <= yTicks; i++) {
      const frac = i / yTicks;
      const y = pad.t + ph * frac;
      const val = yMax - frac * (yMax - yMin);
      ctx.beginPath();
      ctx.moveTo(pad.l, y);
      ctx.lineTo(pad.l + pw, y);
      ctx.stroke();
      ctx.fillText(`${val.toFixed(0)}`, pad.l - 6, y);
    }

    const xOf = (lf: number) => pad.l + ((lf - xMin) / Math.max(1, xMax - xMin)) * pw;
    const yOf = (v: number) => pad.t + (1 - (v - yMin) / (yMax - yMin)) * ph;

    ctx.textAlign = 'center';
    ctx.textBaseline = 'top';
    for (let dec = xMin; dec <= xMax; dec++) {
      const x = xOf(dec);
      ctx.beginPath();
      ctx.moveTo(x, pad.t);
      ctx.lineTo(x, pad.t + ph);
      ctx.stroke();
      ctx.fillText(fmtFreq(Math.pow(10, dec), 0), x, pad.t + ph + 6);
    }

    ctx.strokeStyle = pal.borderStrong;
    ctx.strokeRect(pad.l, pad.t, pw, ph);

    ctx.beginPath();
    pts.forEach((p, idx) => {
      const x = xOf(logF[idx]);
      const y = yOf(p.dbc_per_hz);
      if (idx === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    });
    ctx.strokeStyle = pal.blue;
    ctx.lineWidth = 2;
    ctx.stroke();

    // Spot markers (10 kHz & 1 MHz)
    for (const [hz, dbc, lbl] of [
      [1e4, data.spot_10khz_dbc, '10k'],
      [1e6, data.spot_1mhz_dbc, '1M'],
    ] as const) {
      const lf = Math.log10(hz);
      if (lf >= xMin && lf <= xMax) {
        const mx = xOf(lf);
        const my = yOf(dbc);
        ctx.fillStyle = pal.warn;
        ctx.beginPath();
        ctx.arc(mx, my, 3.5, 0, Math.PI * 2);
        ctx.fill();
        ctx.font = '10px "JetBrains Mono", Consolas, monospace';
        ctx.textAlign = 'left';
        ctx.fillText(`${lbl}: ${dbc.toFixed(1)}`, mx + 6, my - 4);
      }
    }

    drawLegend(
      ctx,
      pal,
      [{ label: 'L(f) dBc/Hz', color: pal.blue }],
      pad.l + 4,
      11
    );

    if (hoverIdx !== null && pts[hoverIdx]) {
      const hx = xOf(logF[hoverIdx]);
      const hy = yOf(pts[hoverIdx].dbc_per_hz);
      ctx.strokeStyle = pal.text3;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
      ctx.fillStyle = pal.text;
      ctx.beginPath();
      ctx.arc(hx, hy, 4, 0, Math.PI * 2);
      ctx.fill();
    }
  }, [data, pts, theme, resizeTick, hoverIdx]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    if (pts.length === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const padL = 54;
    const padR = 18;
    const pw = rect.width - padL - padR;
    if (mx < padL || mx > rect.width - padR || pw <= 0) {
      setHoverIdx(null);
      return;
    }
    const logF = pts.map((p) => Math.log10(p.offset_hz));
    const [rawLogMin, rawLogMax] = safeMinMax(logF, 3, 7);
    const xMin = Math.floor(rawLogMin);
    const xMax = Math.max(xMin + 1, Math.ceil(rawLogMax));
    const targetLog = xMin + ((mx - padL) / pw) * Math.max(1, xMax - xMin);
    let best = 0;
    let bestD = Infinity;
    logF.forEach((lf, idx) => {
      const d = Math.abs(lf - targetLog);
      if (d < bestD) {
        bestD = d;
        best = idx;
      }
    });
    setHoverIdx(best);
  };

  const hp = hoverIdx !== null ? pts[hoverIdx] : null;

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>{data.plan_name || 'Phase Noise & RMS Jitter'}</span>
        <span className="mono muted" style={{ fontWeight: 500 }}>
          RMS Jitter {fmtNum(data.rms_jitter_fs, 1)} fs · Carrier {fmtFreq(data.carrier_hz, 3)}
        </span>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverIdx(null)}
        />
      </div>
      <div className="plot-readout">
        {hp ? (
          <>
            <span>Offset {fmtFreq(hp.offset_hz, 2)}</span>
            <span style={{ color: 'var(--blue)' }}>L(f) {fmtNum(hp.dbc_per_hz, 2)} dBc/Hz</span>
          </>
        ) : (
          <span className="muted">
            @10 kHz: {fmtNum(data.spot_10khz_dbc, 1)} dBc/Hz · @1 MHz: {fmtNum(data.spot_1mhz_dbc, 1)} dBc/Hz · Int Phase {fmtNum(data.integrated_phase_deg, 3)}°
          </span>
        )}
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 10. 64-QAM Constellation (Pre-DPD vs Post-DPD) & Eye Diagram
// ---------------------------------------------------------------------------

export const IqEvmPlot: React.FC<{
  data: IqEvmResult;
  theme: ThemeMode;
}> = ({ data, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [view, setView] = useState<'constellation' | 'eye'>('constellation');
  const [dpdLayer, setDpdLayer] = useState<'both' | 'dpd' | 'raw'>('both');

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();

    if (view === 'constellation') {
      const pad = { l: 24, r: 24, t: 24, b: 24 };
      const size = Math.min(w - pad.l - pad.r, h - pad.t - pad.b);
      const cx = w / 2;
      const cy = h / 2 + 4;
      const half = size / 2;

      const allSyms = [...data.rx_symbols_raw, ...data.rx_symbols_dpd].filter(
        (s) => Number.isFinite(s.re) && Number.isFinite(s.im)
      );
      let maxAbs = 1.2;
      for (const s of allSyms) {
        maxAbs = Math.max(maxAbs, Math.abs(s.re), Math.abs(s.im));
      }
      maxAbs *= 1.08;

      // Grid lines
      ctx.strokeStyle = pal.grid;
      ctx.lineWidth = 1;
      for (let k = -4; k <= 4; k++) {
        const off = (k / 4) * half;
        ctx.beginPath();
        ctx.moveTo(cx + off, cy - half);
        ctx.lineTo(cx + off, cy + half);
        ctx.moveTo(cx - half, cy + off);
        ctx.lineTo(cx + half, cy + off);
        ctx.stroke();
      }
      ctx.strokeStyle = pal.borderStrong;
      ctx.strokeRect(cx - half, cy - half, size, size);
      ctx.beginPath();
      ctx.moveTo(cx - half, cy);
      ctx.lineTo(cx + half, cy);
      ctx.moveTo(cx, cy - half);
      ctx.lineTo(cx, cy + half);
      ctx.stroke();

      const drawSyms = (syms: ComplexVal[], col: string, alpha: number, rad: number) => {
        ctx.save();
        ctx.globalAlpha = alpha;
        ctx.fillStyle = col;
        for (const s of syms) {
          if (!Number.isFinite(s.re) || !Number.isFinite(s.im)) continue;
          const x = cx + (s.re / maxAbs) * half;
          const y = cy - (s.im / maxAbs) * half;
          ctx.beginPath();
          ctx.arc(x, y, rad, 0, Math.PI * 2);
          ctx.fill();
        }
        ctx.restore();
      };

      if (dpdLayer === 'both' || dpdLayer === 'raw') {
        drawSyms(data.rx_symbols_raw, pal.fail, dpdLayer === 'both' ? 0.55 : 0.9, 2.0);
      }
      if (dpdLayer === 'both' || dpdLayer === 'dpd') {
        drawSyms(data.rx_symbols_dpd, pal.pass, 0.95, 2.1);
      }

      drawLegend(
        ctx,
        pal,
        [
          { label: `Pre-DPD Raw (${data.evm_no_dpd_pct.toFixed(2)}%)`, color: pal.fail },
          { label: `Post-DPD (${data.evm_dpd_pct.toFixed(2)}%)`, color: pal.pass },
        ],
        12,
        11
      );
      return;
    }

    // Eye Diagram
    const pad = { l: 46, r: 18, t: 24, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;
    const count = Math.min(data.eye_time_ui.length, data.eye_trace_v.length);
    if (count === 0) {
      ctx.fillStyle = pal.text3;
      ctx.font = '12px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText('No eye diagram trace samples', w / 2, h / 2);
      return;
    }

    const [xMin, xMax] = safeMinMax(data.eye_time_ui.slice(0, count), 0, 2);
    const [yLo, yHi] = safeMinMax(data.eye_trace_v.slice(0, count), -1.5, 1.5);
    const yMin = yLo - 0.15;
    const yMax = yHi + 0.15;

    drawCartesianGrid(
      ctx,
      pal,
      pad,
      w,
      h,
      xMin,
      xMax,
      yMin,
      yMax,
      (v) => `${v.toFixed(2)} UI`,
      (v) => `${v.toFixed(1)} V`
    );

    const xOf = (t: number) => pad.l + ((t - xMin) / (xMax - xMin)) * pw;
    const yOf = (v: number) => pad.t + (1 - (v - yMin) / (yMax - yMin)) * ph;

    ctx.strokeStyle = pal.blue;
    ctx.lineWidth = 1.25;
    ctx.beginPath();
    let prevValidT: number | null = null;
    for (let i = 0; i < count; i++) {
      const t = data.eye_time_ui[i];
      const v = data.eye_trace_v[i];
      if (!Number.isFinite(t) || !Number.isFinite(v)) {
        prevValidT = null;
        continue;
      }
      const x = xOf(t);
      const y = yOf(v);
      // Break polyline whenever wrapped back to a new UI trace segment
      if (prevValidT === null || t < prevValidT) {
        ctx.moveTo(x, y);
      } else {
        ctx.lineTo(x, y);
      }
      prevValidT = t;
    }
    ctx.stroke();

    drawLegend(
      ctx,
      pal,
      [{ label: 'Eye Trace (V vs UI)', color: pal.blue }],
      pad.l + 4,
      11
    );
  }, [data, view, dpdLayer, theme, resizeTick]);

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>{data.plan_name || `${data.qam_order}-QAM Constellation & DPD`}</span>
        <div className="row-inline">
          {view === 'constellation' && (
            <div className="seg-group">
              {(['both', 'dpd', 'raw'] as const).map((m) => (
                <button
                  key={m}
                  type="button"
                  className={`seg-btn ${dpdLayer === m ? 'active' : ''}`}
                  onClick={() => setDpdLayer(m)}
                >
                  {m === 'both' ? 'Overlay' : m === 'dpd' ? 'Post-DPD' : 'Pre-DPD'}
                </button>
              ))}
            </div>
          )}
          <div className="seg-group">
            <button
              type="button"
              className={`seg-btn ${view === 'constellation' ? 'active' : ''}`}
              onClick={() => setView('constellation')}
            >
              Constellation
            </button>
            <button
              type="button"
              className={`seg-btn ${view === 'eye' ? 'active' : ''}`}
              onClick={() => setView('eye')}
            >
              Eye Diagram
            </button>
          </div>
        </div>
      </div>
      <div className="plot-box">
        <canvas ref={canvasRef} className="plot-canvas plot-canvas-tall" />
      </div>
      <div className="plot-readout">
        <span style={{ color: 'var(--fail-fg)' }}>Pre-DPD EVM {fmtNum(data.evm_no_dpd_pct, 2)}%</span>
        <span style={{ color: 'var(--pass-fg)' }}>Post-DPD EVM {fmtNum(data.evm_dpd_pct, 2)}%</span>
        <span>MER {fmtNum(data.mer_db, 2)} dB</span>
        <span>
          Eye H {fmtNum(data.eye_height_norm, 2)} · W {fmtNum(data.eye_width_ui, 2)} UI
        </span>
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// 11. Chronograph Multi-Track Square-Wave Canvas
// ---------------------------------------------------------------------------

export const ChronographPlot: React.FC<{
  timeline: ChronographTrackSegment[];
  periodUs: number;
  theme: ThemeMode;
}> = ({ timeline, periodUs, theme }) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const resizeTick = useCanvasResize(canvasRef);
  const [hoverUs, setHoverUs] = useState<number | null>(null);

  const safePeriodUs = Number.isFinite(periodUs) && periodUs > 0.1 ? periodUs : 100;

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const setup = setupCanvas(canvas);
    if (!setup) return;
    const { ctx, w, h } = setup;
    const pal = readPalette();
    const pad = { l: 112, r: 18, t: 18, b: 28 };
    const pw = w - pad.l - pad.r;
    const ph = h - pad.t - pad.b;

    // Vertical time grid
    ctx.strokeStyle = pal.grid;
    ctx.lineWidth = 1;
    ctx.font = '10.5px "JetBrains Mono", Consolas, monospace';
    ctx.fillStyle = pal.text3;
    ctx.textAlign = 'center';
    ctx.textBaseline = 'top';
    for (let i = 0; i <= 5; i++) {
      const frac = i / 5;
      const x = pad.l + pw * frac;
      ctx.beginPath();
      ctx.moveTo(x, pad.t);
      ctx.lineTo(x, pad.t + ph);
      ctx.stroke();
      ctx.fillText(`${(safePeriodUs * frac).toFixed(1)} µs`, x, pad.t + ph + 6);
    }

    ctx.strokeStyle = pal.borderStrong;
    ctx.strokeRect(pad.l, pad.t, pw, ph);

    const tracks = timeline.length > 0 ? timeline : [];
    const rowH = tracks.length > 0 ? ph / tracks.length : ph;

    const colorFor = (hint: string, idx: number) => {
      const trimmed = hint.trim();
      if (/^#[0-9a-f]{6}$/i.test(trimmed)) return trimmed;
      const lc = trimmed.toLowerCase();
      if (lc.includes('amber') || lc.includes('warn') || lc.includes('drain')) return pal.warn;
      if (lc.includes('green') || lc.includes('emerald') || lc.includes('gate')) return pal.pass;
      if (lc.includes('blue') || lc.includes('rf')) return pal.blue;
      return [pal.warn, pal.blue, pal.pass][idx % 3];
    };

    tracks.forEach((seg, idx) => {
      const yTop = pad.t + idx * rowH;
      const yHigh = yTop + rowH * 0.24;
      const yLow = yTop + rowH * 0.78;
      const col = colorFor(seg.color_hint || seg.name, idx);

      // Divider
      if (idx > 0) {
        ctx.strokeStyle = pal.border;
        ctx.beginPath();
        ctx.moveTo(pad.l, yTop);
        ctx.lineTo(pad.l + pw, yTop);
        ctx.stroke();
      }

      // Label
      ctx.font = '11px "JetBrains Mono", Consolas, monospace';
      ctx.fillStyle = pal.text2;
      ctx.textAlign = 'right';
      ctx.textBaseline = 'middle';
      ctx.fillText(seg.name, pad.l - 10, (yHigh + yLow) / 2);

      const dUs = Number.isFinite(seg.delay_s) ? Math.max(0, seg.delay_s * 1e6) : 0;
      const wUs = Number.isFinite(seg.width_s) ? Math.max(0, seg.width_s * 1e6) : 0;
      const xStart = pad.l + Math.min(1, dUs / safePeriodUs) * pw;
      const xEnd = pad.l + Math.min(1, (dUs + wUs) / safePeriodUs) * pw;

      // Subtle fill inside high pulse
      ctx.save();
      ctx.globalAlpha = 0.16;
      ctx.fillStyle = col;
      ctx.fillRect(xStart, yHigh, Math.max(0, xEnd - xStart), yLow - yHigh);
      ctx.restore();

      // Square-wave line
      ctx.strokeStyle = col;
      ctx.lineWidth = 2;
      ctx.beginPath();
      ctx.moveTo(pad.l, yLow);
      if (wUs > 0) {
        ctx.lineTo(xStart, yLow);
        ctx.lineTo(xStart, yHigh);
        ctx.lineTo(xEnd, yHigh);
        ctx.lineTo(xEnd, yLow);
      }
      ctx.lineTo(pad.l + pw, yLow);
      ctx.stroke();

      // Inline pulse timing annotation
      ctx.font = '10px "JetBrains Mono", Consolas, monospace';
      ctx.fillStyle = pal.text3;
      ctx.textAlign = 'left';
      ctx.fillText(
        `${dUs.toFixed(2)}..${(dUs + wUs).toFixed(2)} µs`,
        Math.min(xEnd + 6, pad.l + pw - 96),
        yHigh + 7
      );
    });

    if (hoverUs !== null) {
      const hx = pad.l + (hoverUs / safePeriodUs) * pw;
      ctx.strokeStyle = pal.text;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(hx, pad.t);
      ctx.lineTo(hx, pad.t + ph);
      ctx.stroke();
    }
  }, [timeline, safePeriodUs, theme, resizeTick, hoverUs]);

  const onMouseMove = (e: React.MouseEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect();
    const mx = e.clientX - rect.left;
    const padL = 112;
    const padR = 18;
    const pw = rect.width - padL - padR;
    if (mx < padL || mx > rect.width - padR || pw <= 0) {
      setHoverUs(null);
      return;
    }
    setHoverUs(((mx - padL) / pw) * safePeriodUs);
  };

  return (
    <div className="plot-frame">
      <div className="plot-bar">
        <span>Chronograph Envelope Timing (1 Period = {safePeriodUs.toFixed(2)} µs)</span>
        <span className="mono muted" style={{ fontWeight: 500 }}>
          {timeline.length} tracks
        </span>
      </div>
      <div className="plot-box">
        <canvas
          ref={canvasRef}
          className="plot-canvas plot-canvas-chrono"
          onMouseMove={onMouseMove}
          onMouseLeave={() => setHoverUs(null)}
        />
      </div>
      <div className="plot-readout">
        {hoverUs !== null ? (
          <>
            <span>Cursor t = {hoverUs.toFixed(2)} µs</span>
            {timeline.map((t) => {
              const lo = t.delay_s * 1e6;
              const hi = (t.delay_s + t.width_s) * 1e6;
              const high = hoverUs >= lo && hoverUs <= hi && t.width_s > 0;
              return (
                <span key={t.name} style={{ color: high ? 'var(--pass-fg)' : 'var(--text-3)' }}>
                  {t.name}: {high ? 'HIGH' : 'LOW'}
                </span>
              );
            })}
          </>
        ) : (
          <span className="muted">Hover waveform for cursor timestamp and track logic states</span>
        )}
      </div>
    </div>
  );
};

// Keep complexMag exported/used cleanly if needed externally
export { complexMag };
