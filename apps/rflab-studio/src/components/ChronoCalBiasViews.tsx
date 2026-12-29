import React, { useEffect, useRef, useState } from 'react';
import { api } from '../api/client';
import {
  fmtFreq,
  fmtNum,
  type BiasChannelConfig,
  type BiasReading,
  type ChronographValidationResponse,
  type FaultInjectionState,
  type PulseTimingPlan,
  type SafetyLimits,
  type StudioState,
  type ThemeMode,
} from '../types/rflab';
import { ChronographPlot } from './CanvasPlots';

// ---------------------------------------------------------------------------
// View 4: Chronograph Timing
// ---------------------------------------------------------------------------

interface ChronographViewProps {
  theme: ThemeMode;
  onNotify: (msg: string, tone?: 'pass' | 'warn' | 'fail') => void;
}

export const ChronographView: React.FC<ChronographViewProps> = ({ theme, onNotify }) => {
  const [periodUs, setPeriodUs] = useState(100);
  const [drainDelayUs, setDrainDelayUs] = useState(0);
  const [drainWidthUs, setDrainWidthUs] = useState(25);
  const [rfDelayUs, setRfDelayUs] = useState(5);
  const [rfWidthUs, setRfWidthUs] = useState(15);
  const [gateDelayUs, setGateDelayUs] = useState(8);
  const [gateWidthUs, setGateWidthUs] = useState(8);
  const [maxDutyPct, setMaxDutyPct] = useState(50);
  const [pulsedDrain, setPulsedDrain] = useState(true);
  const [extTrig, setExtTrig] = useState(true);
  const [result, setResult] = useState<ChronographValidationResponse | null>(null);
  const [validating, setValidating] = useState(false);
  const validateSeqRef = useRef(0);

  const buildPlan = (): PulseTimingPlan => ({
    enabled: true,
    period_s: Math.max(0.1, periodUs) * 1e-6,
    drain_delay_s: Math.max(0, drainDelayUs) * 1e-6,
    drain_width_s: Math.max(0, drainWidthUs) * 1e-6,
    rf_delay_s: Math.max(0, rfDelayUs) * 1e-6,
    rf_width_s: Math.max(0, rfWidthUs) * 1e-6,
    sensor_gate_delay_s: Math.max(0, gateDelayUs) * 1e-6,
    sensor_gate_width_s: Math.max(0, gateWidthUs) * 1e-6,
    ref_clock_hz: 10e6,
    use_external_trigger: extTrig,
    pulsed_drain: pulsedDrain,
  });

  const runValidate = async (silent = false) => {
    const seq = ++validateSeqRef.current;
    setValidating(true);
    try {
      const res = await api.validateChronograph(buildPlan(), maxDutyPct);
      if (seq !== validateSeqRef.current) return; // Discard stale out-of-order timing result.
      setResult(res);
    } catch (err) {
      if (seq !== validateSeqRef.current) return;
      if (!silent) {
        onNotify(err instanceof Error ? err.message : 'Chronograph validation failed', 'fail');
      }
    } finally {
      if (seq === validateSeqRef.current) {
        setValidating(false);
      }
    }
  };

  useEffect(() => {
    const timer = window.setTimeout(() => {
      void runValidate(true);
    }, 180);
    return () => window.clearTimeout(timer);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [
    periodUs,
    drainDelayUs,
    drainWidthUs,
    rfDelayUs,
    rfWidthUs,
    gateDelayUs,
    gateWidthUs,
    maxDutyPct,
    pulsedDrain,
    extTrig,
  ]);

  const num = (v: string, fb: number) => {
    const n = Number(v);
    return Number.isFinite(n) ? n : fb;
  };

  return (
    <div className="page-scroll">
      <div className="panel">
        <div className="panel-hdr">
          <span>Pulsed RF Chronograph Envelope Solver</span>
          <div className="row-inline">
            {result && (
              <>
                <span className="mono muted">
                  PRF {fmtFreq(result.prf_hz, 2)} · Duty {fmtNum(result.duty_cycle_pct, 2)}%
                </span>
                <span className={`tag ${result.valid ? 'tag-pass' : 'tag-fail'}`}>
                  {result.valid ? 'TIMING VALID' : 'VIOLATION'}
                </span>
              </>
            )}
            <button
              type="button"
              className="btn btn-sm"
              disabled={validating}
              onClick={() => void runValidate(false)}
            >
              {validating ? 'Validating...' : 'Validate Now'}
            </button>
          </div>
        </div>
        <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
          <div className="grid-4">
            <div className="field">
              <label>Period (µs)</label>
              <input
                type="number"
                step="1"
                min="0.5"
                className="input mono"
                value={periodUs}
                onChange={(e) => setPeriodUs(num(e.target.value, 100))}
              />
            </div>
            <div className="field">
              <label>Max Duty Cycle (%)</label>
              <input
                type="number"
                step="1"
                min="1"
                max="100"
                className="input mono"
                value={maxDutyPct}
                onChange={(e) => setMaxDutyPct(num(e.target.value, 50))}
              />
            </div>
            <div className="field">
              <label>Drain Delay (µs)</label>
              <input
                type="number"
                step="0.5"
                min="0"
                className="input mono"
                value={drainDelayUs}
                onChange={(e) => setDrainDelayUs(num(e.target.value, 0))}
              />
            </div>
            <div className="field">
              <label>Drain Width (µs)</label>
              <input
                type="number"
                step="0.5"
                min="0"
                className="input mono"
                value={drainWidthUs}
                onChange={(e) => setDrainWidthUs(num(e.target.value, 25))}
              />
            </div>
            <div className="field">
              <label>RF Delay (µs)</label>
              <input
                type="number"
                step="0.5"
                min="0"
                className="input mono"
                value={rfDelayUs}
                onChange={(e) => setRfDelayUs(num(e.target.value, 5))}
              />
            </div>
            <div className="field">
              <label>RF Width (µs)</label>
              <input
                type="number"
                step="0.5"
                min="0.1"
                className="input mono"
                value={rfWidthUs}
                onChange={(e) => setRfWidthUs(num(e.target.value, 15))}
              />
            </div>
            <div className="field">
              <label>Sensor Gate Delay (µs)</label>
              <input
                type="number"
                step="0.5"
                min="0"
                className="input mono"
                value={gateDelayUs}
                onChange={(e) => setGateDelayUs(num(e.target.value, 8))}
              />
            </div>
            <div className="field">
              <label>Sensor Gate Width (µs)</label>
              <input
                type="number"
                step="0.5"
                min="0.1"
                className="input mono"
                value={gateWidthUs}
                onChange={(e) => setGateWidthUs(num(e.target.value, 8))}
              />
            </div>
          </div>

          <div className="row-inline" style={{ gap: 20 }}>
            <label className="check-row">
              <input
                type="checkbox"
                checked={pulsedDrain}
                onChange={(e) => setPulsedDrain(e.target.checked)}
              />
              Pulsed Drain Bias Synchronization
            </label>
            <label className="check-row">
              <input
                type="checkbox"
                checked={extTrig}
                onChange={(e) => setExtTrig(e.target.checked)}
              />
              External Trigger &amp; 10 MHz Reference Lock
            </label>
          </div>
        </div>
      </div>

      {/* Live Multi-Track Waveform Canvas */}
      <ChronographPlot
        timeline={result?.timeline ?? []}
        periodUs={periodUs}
        theme={theme}
      />

      {/* Live Violations / Warnings */}
      <div className="panel">
        <div className="panel-hdr">
          <span>Timing Constraint Diagnostics</span>
          <span className="mono muted">
            {result ? `${result.violations.length} finding(s)` : 'Pending'}
          </span>
        </div>
        <div style={{ overflowX: 'auto' }}>
          <table className="spec-table">
            <thead>
              <tr>
                <th style={{ width: 96 }}>Severity</th>
                <th style={{ width: 200 }}>Code</th>
                <th>Diagnostic Message</th>
              </tr>
            </thead>
            <tbody>
              {(result?.violations ?? []).map((v, i) => (
                <tr key={`${v.code}-${i}`}>
                  <td>
                    <span
                      className={`tag ${
                        v.severity === 'error' ? 'tag-fail' : 'tag-warn'
                      }`}
                    >
                      {v.severity.toUpperCase()}
                    </span>
                  </td>
                  <td className="mono">{v.code}</td>
                  <td>{v.message}</td>
                </tr>
              ))}
              {result && result.violations.length === 0 && (
                <tr>
                  <td colSpan={3} className="mono" style={{ color: 'var(--pass-fg)' }}>
                    All pulse envelope margins, rise/fall guards, duty cycle, and instrument trigger constraints satisfied.
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// View 5: Calibration
// ---------------------------------------------------------------------------

interface CalibrationViewProps {
  state: StudioState | null;
  onRefreshState: () => Promise<void>;
  onNotify: (msg: string, tone?: 'pass' | 'warn' | 'fail') => void;
}

export const CalibrationView: React.FC<CalibrationViewProps> = ({
  state,
  onRefreshState,
  onNotify,
}) => {
  const [pinPath, setPinPath] = useState('');
  const [poutPath, setPoutPath] = useState('');
  const [startGHz, setStartGHz] = useState(1.0);
  const [stopGHz, setStopGHz] = useState(6.0);
  const [numPoints, setNumPoints] = useState(21);
  const [ifBwKHz, setIfBwKHz] = useState(10);
  const [vnaPowerDbm, setVnaPowerDbm] = useState(-10);
  const [busy, setBusy] = useState<string | null>(null);

  const loadS2pPath = async (target: 'pin' | 'pout', path: string) => {
    if (!path.trim()) {
      onNotify(`Enter a .s2p file path for ${target.toUpperCase()}.`, 'warn');
      return;
    }
    setBusy(target);
    try {
      await api.loadScalarS2p({ target, path: path.trim() });
      onNotify(`Loaded ${target.toUpperCase()} Touchstone calibration from ${path}.`, 'pass');
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Failed to load .s2p', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleFileUpload = (target: 'pin' | 'pout', file: File | null) => {
    if (!file) return;
    const reader = new FileReader();
    reader.onload = async () => {
      const content = typeof reader.result === 'string' ? reader.result : '';
      if (!content) return;
      setBusy(target);
      try {
        await api.loadScalarS2p({ target, content });
        onNotify(`Loaded inline ${target.toUpperCase()} Touchstone (${file.name}).`, 'pass');
        await onRefreshState();
      } catch (err) {
        onNotify(err instanceof Error ? err.message : 'Failed to parse Touchstone file', 'fail');
      } finally {
        setBusy(null);
      }
    };
    reader.readAsText(file);
  };

  const handleSandboxCal = async () => {
    setBusy('sandbox_cal');
    try {
      await api.applySandboxScalarCal();
      onNotify('Loaded virtual sandbox ground-truth Pin & Pout scalar .s2p tables.', 'pass');
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Failed to load sandbox cal', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleVnaSolt = async () => {
    setBusy('solt');
    try {
      const res = await api.runVnaSoltAuto({
        start_hz: startGHz * 1e9,
        stop_hz: stopGHz * 1e9,
        num_points: Math.max(2, Math.round(numPoints)),
        if_bw_hz: ifBwKHz * 1e3,
        power_dbm: vnaPowerDbm,
      });
      onNotify(
        `Automated 12-Term SOLT VNA calibration completed (${res.points} pts, ${fmtFreq(res.start_hz, 2)}..${fmtFreq(res.stop_hz, 2)}).`,
        'pass'
      );
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'VNA SOLT calibration failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const sc = state?.scalar_cal;
  const vc = state?.vna_cal;

  const parseCalNum = (raw: string, fallback: number): number => {
    if (raw.trim() === '') return fallback;
    const n = Number(raw);
    return Number.isFinite(n) ? n : fallback;
  };

  return (
    <div className="page-scroll">
      <div className="grid-2">
        {/* Scalar Path Loss Calibration */}
        <div className="panel">
          <div className="panel-hdr">
            <span>Scalar Path-Loss Calibration (Pin / Pout .s2p)</span>
            <button
              type="button"
              className="btn btn-solid btn-sm"
              disabled={busy !== null}
              onClick={() => void handleSandboxCal()}
            >
              {busy === 'sandbox_cal' ? 'Loading...' : 'Load Sandbox Ground-Truth Cal'}
            </button>
          </div>
          <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
            <div className="field">
              <label>Pin Path Touchstone (.s2p)</label>
              <div className="row-inline">
                <input
                  className="input mono"
                  style={{ flex: 1 }}
                  placeholder="C:\cal\pin_coupler.s2p"
                  value={pinPath}
                  onChange={(e) => setPinPath(e.target.value)}
                />
                <button
                  type="button"
                  className="btn btn-sm"
                  disabled={busy !== null}
                  onClick={() => void loadS2pPath('pin', pinPath)}
                >
                  Load Path
                </button>
                <label className="btn btn-sm" style={{ cursor: 'pointer' }}>
                  Browse File
                  <input
                    type="file"
                    accept=".s2p"
                    style={{ display: 'none' }}
                    onChange={(e) => handleFileUpload('pin', e.target.files?.[0] ?? null)}
                  />
                </label>
              </div>
            </div>

            <div className="field">
              <label>Pout Path Touchstone (.s2p)</label>
              <div className="row-inline">
                <input
                  className="input mono"
                  style={{ flex: 1 }}
                  placeholder="C:\cal\pout_attenuator.s2p"
                  value={poutPath}
                  onChange={(e) => setPoutPath(e.target.value)}
                />
                <button
                  type="button"
                  className="btn btn-sm"
                  disabled={busy !== null}
                  onClick={() => void loadS2pPath('pout', poutPath)}
                >
                  Load Path
                </button>
                <label className="btn btn-sm" style={{ cursor: 'pointer' }}>
                  Browse File
                  <input
                    type="file"
                    accept=".s2p"
                    style={{ display: 'none' }}
                    onChange={(e) => handleFileUpload('pout', e.target.files?.[0] ?? null)}
                  />
                </label>
              </div>
            </div>

            <div className="kv-list">
              <div className="kv-row">
                <span className="sec">Pin Path Loss Table</span>
                <span className="mono">
                  {sc?.pin_loaded
                    ? `${sc.pin_points} pts (${fmtFreq(sc.pin_min_hz, 2)} .. ${fmtFreq(sc.pin_max_hz, 2)})`
                    : 'Not loaded'}
                </span>
              </div>
              <div className="kv-row">
                <span className="sec">Pout Path Loss Table</span>
                <span className="mono">
                  {sc?.pout_loaded
                    ? `${sc.pout_points} pts (${fmtFreq(sc.pout_min_hz, 2)} .. ${fmtFreq(sc.pout_max_hz, 2)})`
                    : 'Not loaded'}
                </span>
              </div>
              <div className="kv-row">
                <span className="sec">1–6 GHz Validity</span>
                <span className={`tag ${sc?.valid_1_to_6ghz ? 'tag-pass' : 'tag-warn'}`}>
                  {sc?.valid_1_to_6ghz ? 'VALID' : 'NEEDS CAL'}
                </span>
              </div>
            </div>
          </div>
        </div>

        {/* Automated 2-Port 12-Term SOLT VNA Cal */}
        <div className="panel">
          <div className="panel-hdr">
            <span>Automated 2-Port 12-Term SOLT VNA Calibration</span>
            <span className={`tag ${vc?.calibrated ? 'tag-pass' : 'tag-warn'}`}>
              {vc?.calibrated ? 'CALIBRATED' : 'UNCALIBRATED'}
            </span>
          </div>
          <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
            <div className="grid-3">
              <div className="field">
                <label>Start Freq (GHz)</label>
                <input
                  type="number"
                  step="0.1"
                  className="input mono"
                  value={startGHz}
                  onChange={(e) => setStartGHz(parseCalNum(e.target.value, startGHz))}
                />
              </div>
              <div className="field">
                <label>Stop Freq (GHz)</label>
                <input
                  type="number"
                  step="0.1"
                  className="input mono"
                  value={stopGHz}
                  onChange={(e) => setStopGHz(parseCalNum(e.target.value, stopGHz))}
                />
              </div>
              <div className="field">
                <label>Points</label>
                <input
                  type="number"
                  min="2"
                  max="1001"
                  className="input mono"
                  value={numPoints}
                  onChange={(e) => setNumPoints(parseCalNum(e.target.value, numPoints))}
                />
              </div>
              <div className="field">
                <label>IF BW (kHz)</label>
                <input
                  type="number"
                  className="input mono"
                  value={ifBwKHz}
                  onChange={(e) => setIfBwKHz(parseCalNum(e.target.value, ifBwKHz))}
                />
              </div>
              <div className="field">
                <label>Source Power (dBm)</label>
                <input
                  type="number"
                  className="input mono"
                  value={vnaPowerDbm}
                  onChange={(e) => setVnaPowerDbm(parseCalNum(e.target.value, vnaPowerDbm))}
                />
              </div>
            </div>

            <div className="row-inline">
              <button
                type="button"
                className="btn btn-solid"
                disabled={busy !== null}
                onClick={() => void handleVnaSolt()}
              >
                {busy === 'solt' ? 'Measuring OPEN/SHORT/LOAD/THRU/ISOL...' : 'Run Automated 2-Port 12-Term SOLT VNA Cal'}
              </button>
            </div>

            <div className="kv-list">
              <div className="kv-row">
                <span className="sec">Solved Error-Term Grid</span>
                <span className="mono">
                  {vc?.calibrated
                    ? `${vc.points} pts · ${fmtFreq(vc.min_hz, 2)} .. ${fmtFreq(vc.max_hz, 2)}`
                    : 'Not solved'}
                </span>
              </div>
              <div className="kv-row">
                <span className="sec">Switch Matrix Standards</span>
                <span className="mono muted">
                  Bank 1: 3=OPEN, 4=SHORT, 5=LOAD, 2=THRU, 6=ISOL → Restore 1=DUT
                </span>
              </div>
            </div>
          </div>
        </div>
      </div>

      {/* Scalar Loss Table Preview */}
      {sc && (sc.pin_table.length > 0 || sc.pout_table.length > 0) && (
        <div className="panel">
          <div className="panel-hdr">
            <span>Active Scalar Loss Table Sample (Pin &amp; Pout De-Embedding)</span>
            <span className="mono muted">Showing sampled frequency points</span>
          </div>
          <div style={{ overflowX: 'auto' }}>
            <table className="spec-table">
              <thead>
                <tr>
                  <th>Frequency</th>
                  <th>Pin Path Loss (dB)</th>
                  <th>Pout Path Loss (dB)</th>
                </tr>
              </thead>
              <tbody>
                {sc.pin_table
                  .filter((_, idx, arr) => idx % Math.max(1, Math.floor(arr.length / 12)) === 0 || idx === arr.length - 1)
                  .map((pt, i) => {
                    const poutPt = sc.pout_table.find((p) => Math.abs(p.freq_hz - pt.freq_hz) < 1e6);
                    return (
                      <tr key={`${pt.freq_hz}-${i}`}>
                        <td className="mono">{fmtFreq(pt.freq_hz, 3)}</td>
                        <td className="mono">{fmtNum(pt.loss_db, 3)} dB</td>
                        <td className="mono">{poutPt ? `${fmtNum(poutPt.loss_db, 3)} dB` : '—'}</td>
                      </tr>
                    );
                  })}
              </tbody>
            </table>
          </div>
        </div>
      )}
    </div>
  );
};

// ---------------------------------------------------------------------------
// View 6: Bias & Safety
// ---------------------------------------------------------------------------

interface BiasSafetyViewProps {
  state: StudioState | null;
  onRefreshState: () => Promise<void>;
  onNotify: (msg: string, tone?: 'pass' | 'warn' | 'fail') => void;
}

export const BiasSafetyView: React.FC<BiasSafetyViewProps> = ({
  state,
  onRefreshState,
  onNotify,
}) => {
  const [gateV, setGateV] = useState(-2.2);
  const [gatePinchV, setGatePinchV] = useState(-4.0);
  const [gateLimitA, setGateLimitA] = useState(0.05);
  const [drainV, setDrainV] = useState(28.0);
  const [drainLimitA, setDrainLimitA] = useState(1.5);
  const [liveReadings, setLiveReadings] = useState<BiasReading[]>([]);
  const [limitsForm, setLimitsForm] = useState<SafetyLimits>({
    max_source_dbm: 20,
    max_drain_current_a: 2.0,
    max_gate_current_a: 0.05,
    max_drain_voltage_v: 32,
    enforce_pinch_off_sequence: true,
    watchdog_poll_ms: 25,
  });
  const [limitsDirty, setLimitsDirty] = useState(false);
  const [busy, setBusy] = useState<string | null>(null);

  useEffect(() => {
    if (state?.safety_limits && !limitsDirty) {
      setLimitsForm(state.safety_limits);
    }
  }, [state?.safety_limits, limitsDirty]);

  const readings = liveReadings.length > 0 ? liveReadings : state?.live_bias ?? [];
  const ceilings = state?.hard_ceilings;
  const faults = state?.faults;

  const handlePowerUp = async () => {
    setBusy('up');
    try {
      const channels: BiasChannelConfig[] = [
        {
          channel: 1,
          label: 'Gate (Vgs)',
          is_gate: true,
          pinch_off_v: gatePinchV,
          target_voltage_v: gateV,
          current_limit_a: gateLimitA,
          ramp_step_v: 0.9,
          ramp_delay_s: 0.001,
        },
        {
          channel: 2,
          label: 'Drain (Vds)',
          is_gate: false,
          pinch_off_v: 0.0,
          target_voltage_v: drainV,
          current_limit_a: drainLimitA,
          ramp_step_v: 5.0,
          ramp_delay_s: 0.001,
        },
      ];
      const res = await api.powerUpBias(channels);
      setLiveReadings(res.readings);
      onNotify('Safe GaN pinch-off bias power-up sequence completed.', 'pass');
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Bias power-up failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handlePowerDown = async () => {
    setBusy('down');
    try {
      await api.powerDownBias();
      const rd = await api.readLiveBias().catch(() => null);
      if (rd) setLiveReadings(rd.readings);
      onNotify('Safe sequenced bias power-down executed (Drain→0V, Gate→Pinch-Off, Outputs OFF).', 'warn');
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Bias power-down failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleReadLive = async () => {
    setBusy('read');
    try {
      const res = await api.readLiveBias();
      setLiveReadings(res.readings);
      onNotify(`Read ${res.readings.length} live bias channel(s).`, 'pass');
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Live bias read failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleSaveLimits = async () => {
    setBusy('limits');
    try {
      const res = await api.setSafetyLimits({
        ...limitsForm,
        enforce_pinch_off_sequence: true,
      });
      setLimitsForm(res.safety_limits);
      setLimitsDirty(false);
      onNotify('Safety limits updated (clamped to immutable C++20 hard ceilings).', 'pass');
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Failed to save safety limits', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleToggleFault = async (key: keyof Omit<FaultInjectionState, 'available'>, val: boolean) => {
    setBusy(`fault:${key}`);
    try {
      await api.setFaults({ [key]: val });
      onNotify(`Virtual fault '${key}' set to ${val ? 'ENABLED' : 'OFF'}.`, val ? 'warn' : 'pass');
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Fault injection failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  return (
    <div className="page-scroll">
      <div className="grid-2">
        {/* Gate & Drain Sequenced Bias Controller */}
        <div className="panel">
          <div className="panel-hdr">
            <span>GaN Bias Supply Sequencing (Gate Ch1 / Drain Ch2)</span>
            <div className="row-inline">
              <button
                type="button"
                className="btn btn-pass btn-sm"
                disabled={busy !== null}
                onClick={() => void handlePowerUp()}
              >
                Safe Power-Up
              </button>
              <button
                type="button"
                className="btn btn-danger btn-sm"
                disabled={busy !== null}
                onClick={() => void handlePowerDown()}
              >
                Safe Power-Down
              </button>
              <button
                type="button"
                className="btn btn-sm"
                disabled={busy !== null}
                onClick={() => void handleReadLive()}
              >
                Read Live
              </button>
            </div>
          </div>
          <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
            <div className="grid-3">
              <div className="field">
                <label>CH1 Gate Target Vgs (V)</label>
                <input
                  type="number"
                  step="0.1"
                  className="input mono"
                  value={gateV}
                  onChange={(e) => setGateV(Number(e.target.value))}
                />
              </div>
              <div className="field">
                <label>CH1 Pinch-Off (V)</label>
                <input
                  type="number"
                  step="0.1"
                  className="input mono"
                  value={gatePinchV}
                  onChange={(e) => setGatePinchV(Number(e.target.value))}
                />
              </div>
              <div className="field">
                <label>CH1 Gate I Limit (A)</label>
                <input
                  type="number"
                  step="0.005"
                  className="input mono"
                  value={gateLimitA}
                  onChange={(e) => setGateLimitA(Number(e.target.value))}
                />
              </div>
              <div className="field">
                <label>CH2 Drain Target Vds (V)</label>
                <input
                  type="number"
                  step="0.5"
                  className="input mono"
                  value={drainV}
                  onChange={(e) => setDrainV(Number(e.target.value))}
                />
              </div>
              <div className="field">
                <label>CH2 Drain I Limit (A)</label>
                <input
                  type="number"
                  step="0.05"
                  className="input mono"
                  value={drainLimitA}
                  onChange={(e) => setDrainLimitA(Number(e.target.value))}
                />
              </div>
            </div>

            {/* Live V / I Compliance Meters */}
            <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
              {readings.length === 0 ? (
                <div className="muted mono" style={{ fontSize: 12 }}>
                  No live bias readings yet (connect BiasSupply or click Read Live).
                </div>
              ) : (
                readings.map((rd) => {
                  const isGate = rd.channel === 1;
                  const iLim = isGate ? gateLimitA : drainLimitA;
                  const pct = Math.min(100, (Math.abs(rd.current_a) / Math.max(1e-6, iLim)) * 100);
                  const fillCls =
                    rd.in_compliance || pct > 90
                      ? 'meter-fill fail'
                      : pct > 75
                      ? 'meter-fill warn'
                      : 'meter-fill';
                  return (
                    <div
                      key={rd.channel}
                      style={{
                        padding: 10,
                        border: '1px solid var(--border)',
                        borderRadius: 6,
                        display: 'flex',
                        flexDirection: 'column',
                        gap: 6,
                      }}
                    >
                      <div className="row-between">
                        <span className="mono" style={{ fontWeight: 600 }}>
                          CH{rd.channel} ({isGate ? 'Gate Vgs' : 'Drain Vds'})
                        </span>
                        <div className="row-inline">
                          <span className={`tag ${rd.output_enabled ? 'tag-pass' : 'tag-neutral'}`}>
                            {rd.output_enabled ? 'OUTPUT ON' : 'OUTPUT OFF'}
                          </span>
                          {rd.in_compliance && <span className="tag tag-fail">COMPLIANCE TRIP</span>}
                        </div>
                      </div>
                      <div className="row-between mono">
                        <span>{fmtNum(rd.voltage_v, 3)} V</span>
                        <span>
                          {fmtNum(rd.current_a, 4)} A / {fmtNum(iLim, 3)} A ({pct.toFixed(0)}%)
                        </span>
                      </div>
                      <div className="meter-track">
                        <div className={fillCls} style={{ width: `${pct}%` }} />
                      </div>
                    </div>
                  );
                })
              )}
            </div>
          </div>
        </div>

        {/* Safety Limits + Immutable C++20 Hard Ceilings */}
        <div className="panel">
          <div className="panel-hdr">
            <span>Safety Interlock Limits (C++20 Hard Ceilings Enforced)</span>
            <button
              type="button"
              className="btn btn-solid btn-sm"
              disabled={busy !== null}
              onClick={() => void handleSaveLimits()}
            >
              {busy === 'limits' ? 'Applying...' : 'Apply Limits'}
            </button>
          </div>
          <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
            <div className="grid-2">
              <div className="field">
                <label>
                  Max Source Power (dBm){' '}
                  {ceilings && <span className="mono">[Hard ≤ {ceilings.max_source_dbm}]</span>}
                </label>
                <input
                  type="number"
                  step="1"
                  className="input mono"
                  value={limitsForm.max_source_dbm}
                  onChange={(e) => {
                    const n = Number(e.target.value);
                    if (!Number.isFinite(n)) return;
                    setLimitsDirty(true);
                    setLimitsForm({ ...limitsForm, max_source_dbm: n });
                  }}
                />
              </div>
              <div className="field">
                <label>
                  Max Drain Voltage (V){' '}
                  {ceilings && <span className="mono">[Hard ≤ {ceilings.max_drain_voltage_v}]</span>}
                </label>
                <input
                  type="number"
                  step="1"
                  className="input mono"
                  value={limitsForm.max_drain_voltage_v}
                  onChange={(e) => {
                    const n = Number(e.target.value);
                    if (!Number.isFinite(n)) return;
                    setLimitsDirty(true);
                    setLimitsForm({ ...limitsForm, max_drain_voltage_v: n });
                  }}
                />
              </div>
              <div className="field">
                <label>
                  Max Drain Current (A){' '}
                  {ceilings && <span className="mono">[Hard ≤ {ceilings.max_drain_current_a}]</span>}
                </label>
                <input
                  type="number"
                  step="0.1"
                  className="input mono"
                  value={limitsForm.max_drain_current_a}
                  onChange={(e) => {
                    const n = Number(e.target.value);
                    if (!Number.isFinite(n)) return;
                    setLimitsDirty(true);
                    setLimitsForm({ ...limitsForm, max_drain_current_a: n });
                  }}
                />
              </div>
              <div className="field">
                <label>
                  Max Gate Current (A){' '}
                  {ceilings && <span className="mono">[Hard ≤ {ceilings.max_gate_current_a}]</span>}
                </label>
                <input
                  type="number"
                  step="0.01"
                  className="input mono"
                  value={limitsForm.max_gate_current_a}
                  onChange={(e) => {
                    const n = Number(e.target.value);
                    if (!Number.isFinite(n)) return;
                    setLimitsDirty(true);
                    setLimitsForm({ ...limitsForm, max_gate_current_a: n });
                  }}
                />
              </div>
              <div className="field">
                <label>Watchdog Poll Interval (ms)</label>
                <input
                  type="number"
                  step="5"
                  min="5"
                  max="500"
                  className="input mono"
                  value={limitsForm.watchdog_poll_ms}
                  onChange={(e) => {
                    const n = Number(e.target.value);
                    if (!Number.isFinite(n)) return;
                    setLimitsDirty(true);
                    setLimitsForm({ ...limitsForm, watchdog_poll_ms: n });
                  }}
                />
              </div>
              <div className="field" style={{ justifyContent: 'flex-end' }}>
                <label className="check-row" style={{ opacity: 0.9 }}>
                  <input
                    type="checkbox"
                    checked={true}
                    disabled
                  />
                  <span>Enforce GaN Pinch-Off Sequence</span>
                  <span className="tag tag-pass" style={{ marginLeft: 4 }}>HARD CEILING</span>
                </label>
              </div>
            </div>
          </div>
        </div>
      </div>

      {/* Virtual Bench Fault Injector */}
      <div className="panel">
        <div className="panel-hdr">
          <span>Virtual Bench Fault Injector (Live Safety Interlock Verification)</span>
          <span className={`tag ${faults?.available ? 'tag-warn' : 'tag-neutral'}`}>
            {faults?.available ? 'SANDBOX READY' : 'SANDBOX STOPPED'}
          </span>
        </div>
        <div className="panel-body">
          <div className="grid-2">
            {(
              [
                [
                  'inject_drain_overcurrent',
                  'Drain Overcurrent Trip',
                  'Forces SMU drain compliance trip during sweeps to test instant emergency RF/bias shutdown.',
                ],
                [
                  'inject_overrange_sentinel',
                  'Power Sensor Overrange Sentinel',
                  'Injects +9.91E37 SCPI overrange sentinel from sensor to verify parser rejection.',
                ],
                [
                  'inject_vna_systematic_errors',
                  'VNA Systematic 12-Term Errors',
                  'Injects directivity/source-match/tracking fixture errors (de-embedded by SOLT).',
                ],
                [
                  'inject_pin_disconnect',
                  'Pin Sensor Socket Drop',
                  'Simulates Pin power sensor mid-sweep transport disconnect.',
                ],
              ] as const
            ).map(([key, label, desc]) => {
              const active = Boolean(faults?.[key]);
              return (
                <div
                  key={key}
                  style={{
                    padding: 10,
                    border: '1px solid var(--border)',
                    borderRadius: 6,
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'space-between',
                    gap: 12,
                  }}
                >
                  <div>
                    <div style={{ fontWeight: 600 }}>{label}</div>
                    <div className="muted" style={{ fontSize: 11.5 }}>
                      {desc}
                    </div>
                  </div>
                  <button
                    type="button"
                    className={`btn btn-sm ${active ? 'btn-danger' : ''}`}
                    disabled={!faults?.available || busy !== null}
                    onClick={() => void handleToggleFault(key, !active)}
                  >
                    {active ? 'ACTIVE (Turn Off)' : 'Inject Fault'}
                  </button>
                </div>
              );
            })}
          </div>
        </div>
      </div>
    </div>
  );
};
