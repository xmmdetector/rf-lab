import React, { useEffect, useState } from 'react';
import {
  ALL_STEP_KINDS,
  fmtFreq,
  fmtNum,
  fmtTimestamp,
  type LogEventData,
  type PresetPlanInfo,
  type ProgressEventData,
  type StepKind,
  type StudioState,
  type SweepPlan,
  type SweepStep,
  type TelemetryEventData,
} from '../types/rflab';

interface SweepBuilderViewProps {
  state: StudioState | null;
  presets: PresetPlanInfo[];
  progress: ProgressEventData | null;
  telemetry: TelemetryEventData | null;
  logs: LogEventData[];
  onRunPlan: (plan: SweepPlan) => Promise<void>;
  onRefreshPresets: () => Promise<void>;
  onInspectLatestRun: () => void;
}

function makeDefaultStep(kind: StepKind): SweepStep {
  return {
    kind,
    name: kind,
    wait_s: kind === 'Wait' ? 0.5 : 0,
    bias_channels:
      kind === 'SetBias'
        ? [
            {
              channel: 1,
              label: 'Gate (Vgs)',
              target_voltage_v: -2.2,
              current_limit_a: 0.05,
              pinch_off_v: -4.0,
              ramp_step_v: 0.9,
              ramp_delay_s: 0.001,
              is_gate: true,
            },
            {
              channel: 2,
              label: 'Drain (Vds)',
              target_voltage_v: 28.0,
              current_limit_a: 1.5,
              pinch_off_v: 0.0,
              ramp_step_v: 7.0,
              ramp_delay_s: 0.001,
              is_gate: false,
            },
          ]
        : [],
    start_freq_hz: kind === 'VnaSweep' || kind === 'Vna4PortTdrSweep' || kind === 'NoiseFigureSweep' || kind === 'SpectrumCapture' ? 1.0e9 : 2.4e9,
    stop_freq_hz: kind === 'SpectrumCapture' ? 10.0e9 : kind === 'Vna4PortTdrSweep' ? 6.0e9 : kind === 'VnaSweep' || kind === 'NoiseFigureSweep' ? 4.0e9 : 2.4e9,
    freq_points: kind === 'NoiseFigureSweep' ? 7 : 1,
    start_pin_dbm: kind === 'TwoToneImd3Sweep' ? -5 : kind === 'LoadPullSweep' ? 12 : -15,
    stop_pin_dbm: kind === 'TwoToneImd3Sweep' ? 5 : 16,
    power_points: kind === 'TwoToneImd3Sweep' ? 3 : 11,
    enable_power_leveling: true,
    level_tol_db: 0.05,
    pulse_plan: {
      enabled: kind === 'PulsedPowerSweep',
      period_s: 100e-6,
      drain_delay_s: 0,
      drain_width_s: 25e-6,
      rf_delay_s: 5e-6,
      rf_width_s: 15e-6,
      sensor_gate_delay_s: 8e-6,
      sensor_gate_width_s: 8e-6,
      ref_clock_hz: 10e6,
      use_external_trigger: true,
      pulsed_drain: false,
    },
    if_bw_hz: 10e3,
    rbw_hz: 100e3,
    trace_points: kind === 'SpectrumCapture' ? 401 : 21,
    vna_power_dbm: -10,
    fundamental_hz: 2.4e9,
    main_bw_hz: 20e6,
    adj_offset_hz: 25e6,
    adj_bw_hz: 20e6,
    switch_route: { bank: 1, port: 1, label: 'DUT' },
    tone_spacing_hz: 1.0e6,
    pn_start_offset_hz: 1.0e3,
    pn_stop_offset_hz: 10.0e6,
    qam_order: 64,
    iq_sample_rate_hz: 100e6,
    iq_num_symbols: 256,
    enable_dpd: true,
    load_pull_max_gamma: 0.72,
    load_pull_rings: 3,
    load_pull_angles: 12,
    wafer_radius_dies: 3,
    wafer_id: 'GAN-W04',
    velocity_factor: 0.695,
  };
}

function summarizeStep(step: SweepStep): string {
  switch (step.kind) {
    case 'SetBias':
      return step.bias_channels.map((c) => `${c.label || `Ch${c.channel}`}: ${c.target_voltage_v}V`).join(' · ') || 'No channels';
    case 'Wait':
      return `Dwell ${step.wait_s} s`;
    case 'CwPowerSweep':
      return `${fmtFreq(step.start_freq_hz, 2)} · Pin ${step.start_pin_dbm}..${step.stop_pin_dbm} dBm (${step.power_points} pts)`;
    case 'PulsedPowerSweep':
      return `${fmtFreq(step.start_freq_hz, 2)} · Pulsed ${(step.pulse_plan.rf_width_s * 1e6).toFixed(1)}/${(step.pulse_plan.period_s * 1e6).toFixed(0)} µs · ${step.power_points} pts`;
    case 'VnaSweep':
      return `${fmtFreq(step.start_freq_hz, 2)}..${fmtFreq(step.stop_freq_hz, 2)} · ${step.trace_points} pts · ${step.vna_power_dbm} dBm`;
    case 'Vna4PortTdrSweep':
      return `${fmtFreq(step.start_freq_hz, 2)}..${fmtFreq(step.stop_freq_hz, 2)} · vf=${step.velocity_factor}`;
    case 'SpectrumCapture':
      return `${fmtFreq(step.start_freq_hz, 1)}..${fmtFreq(step.stop_freq_hz, 1)} · f0 ${fmtFreq(step.fundamental_hz, 2)} · RBW ${fmtFreq(step.rbw_hz, 0)}`;
    case 'SwitchRoute':
      return `Bank ${step.switch_route.bank} → Port ${step.switch_route.port} (${step.switch_route.label || 'Route'})`;
    case 'NoiseFigureSweep':
      return `${fmtFreq(step.start_freq_hz, 2)}..${fmtFreq(step.stop_freq_hz, 2)} · ${step.freq_points} pts`;
    case 'TwoToneImd3Sweep':
      return `${fmtFreq(step.start_freq_hz, 2)} · Δf ${fmtFreq(step.tone_spacing_hz, 1)} · ${step.power_points} pts`;
    case 'PhaseNoiseSweep':
      return `f0 ${fmtFreq(step.fundamental_hz, 2)} · ${fmtFreq(step.pn_start_offset_hz, 0)}..${fmtFreq(step.pn_stop_offset_hz, 0)}`;
    case 'IqEvmDpdCapture':
      return `${step.qam_order}-QAM · ${step.iq_num_symbols} sym · DPD ${step.enable_dpd ? 'ON' : 'OFF'}`;
    case 'LoadPullSweep':
      return `${fmtFreq(step.fundamental_hz, 2)} · |Γ|≤${step.load_pull_max_gamma} (${step.load_pull_rings}×${step.load_pull_angles})`;
    case 'WaferMapSweep':
      return `Wafer ${step.wafer_id} · radius ${step.wafer_radius_dies} dies`;
  }
}

export const SweepBuilderView: React.FC<SweepBuilderViewProps> = ({
  state,
  presets,
  progress,
  telemetry,
  logs,
  onRunPlan,
  onRefreshPresets,
  onInspectLatestRun,
}) => {
  const [selectedPresetId, setSelectedPresetId] = useState<string>('');
  const [plan, setPlan] = useState<SweepPlan | null>(null);
  const [selectedStepIdx, setSelectedStepIdx] = useState<number>(0);
  const [newStepKind, setNewStepKind] = useState<StepKind>('CwPowerSweep');
  const [running, setRunning] = useState(false);

  useEffect(() => {
    if (!plan && presets.length > 0) {
      setSelectedPresetId(presets[0].id);
      setPlan(structuredClone(presets[0].plan));
      setSelectedStepIdx(0);
    }
  }, [presets, plan]);

  const applyPreset = (id: string) => {
    const found = presets.find((p) => p.id === id);
    if (!found) return;
    setSelectedPresetId(id);
    setPlan(structuredClone(found.plan));
    setSelectedStepIdx(0);
  };

  const updateStep = (idx: number, patch: Partial<SweepStep>) => {
    setPlan((prev) => {
      if (!prev) return prev;
      const steps = prev.steps.map((s, i) => (i === idx ? { ...s, ...patch } : s));
      return { ...prev, steps };
    });
  };

  const moveStep = (idx: number, delta: number) => {
    setPlan((prev) => {
      if (!prev) return prev;
      const next = idx + delta;
      if (next < 0 || next >= prev.steps.length) return prev;
      const steps = [...prev.steps];
      const [item] = steps.splice(idx, 1);
      steps.splice(next, 0, item);
      setSelectedStepIdx(next);
      return { ...prev, steps };
    });
  };

  const deleteStep = (idx: number) => {
    setPlan((prev) => {
      if (!prev) return prev;
      const steps = prev.steps.filter((_, i) => i !== idx);
      setSelectedStepIdx((cur) => Math.max(0, Math.min(cur, steps.length - 1)));
      return { ...prev, steps };
    });
  };

  const addStep = () => {
    setPlan((prev) => {
      if (!prev) return prev;
      const nextSteps = [...prev.steps, makeDefaultStep(newStepKind)];
      setSelectedStepIdx(nextSteps.length - 1);
      return { ...prev, steps: nextSteps };
    });
  };

  const handleRun = async () => {
    if (!plan || plan.steps.length === 0) return;
    setRunning(true);
    try {
      await onRunPlan(plan);
    } finally {
      setRunning(false);
    }
  };

  const activeStep = plan?.steps[selectedStepIdx] ?? null;

  return (
    <div className="page-scroll">
      {/* Preset Bar */}
      <div className="panel">
        <div className="panel-hdr">
          <span>Sweep Plan Presets &amp; Target DUT</span>
          <div className="row-inline">
            {state && state.latest_run_id > 0 && (
              <button type="button" className="btn btn-sm" onClick={onInspectLatestRun}>
                Inspect Run #{state.latest_run_id}
              </button>
            )}
            <button type="button" className="btn btn-sm" onClick={() => void onRefreshPresets()}>
              Reload Presets
            </button>
            <button
              type="button"
              className="btn btn-solid btn-sm"
              disabled={!plan || plan.steps.length === 0 || running || Boolean(state?.sweep_running)}
              onClick={() => void handleRun()}
            >
              {state?.sweep_running || running ? 'Sweep Running...' : 'Run Plan'}
            </button>
          </div>
        </div>
        <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
          <div className="pill-bar">
            {presets.map((pr) => (
              <button
                key={pr.id}
                type="button"
                className={`pill-btn ${selectedPresetId === pr.id ? 'active' : ''}`}
                onClick={() => applyPreset(pr.id)}
              >
                {pr.name} ({pr.step_count})
              </button>
            ))}
          </div>

          {plan && (
            <div className="grid-3">
              <div className="field">
                <label>Plan Name</label>
                <input
                  className="input"
                  value={plan.name}
                  onChange={(e) => setPlan({ ...plan, name: e.target.value })}
                />
              </div>
              <div className="field">
                <label>DUT Serial Number</label>
                <input
                  className="input mono"
                  value={plan.dut_serial}
                  onChange={(e) => setPlan({ ...plan, dut_serial: e.target.value })}
                />
              </div>
              <div className="field">
                <label>Safety Envelope (Clamped Server-Side)</label>
                <div className="input mono muted" style={{ background: 'var(--bg-subtle)' }}>
                  Max {plan.safety.max_source_dbm} dBm · {plan.safety.max_drain_voltage_v} V · {plan.safety.max_drain_current_a} A
                </div>
              </div>
            </div>
          )}
        </div>
      </div>

      {/* Live SSE Progress & Telemetry */}
      {(state?.sweep_running || progress) && (
        <div className="panel">
          <div className="panel-hdr">
            <span>
              Live Execution Progress {progress ? `— ${progress.step_name}` : ''}
            </span>
            <span className="mono muted">
              {progress ? `${progress.percent.toFixed(0)}% (${progress.current}/${progress.total})` : 'Idle'}
            </span>
          </div>
          <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
            <div className="progress-track">
              <div
                className="progress-fill"
                style={{ width: `${Math.max(0, Math.min(100, progress?.percent ?? 0))}%` }}
              />
            </div>
            <div className="row-between mono" style={{ fontSize: 11.5 }}>
              <span className="sec">{progress?.detail || 'Ready'}</span>
              {telemetry && (
                <span>
                  {fmtFreq(telemetry.freq_hz, 2)} · Pin {fmtNum(telemetry.pin_dbm, 1)} · Pout {fmtNum(telemetry.pout_dbm, 1)} dBm · Gain {fmtNum(telemetry.gain_db, 2)} dB · PAE {fmtNum(telemetry.pae_pct, 1)}% · {fmtNum(telemetry.vds_v, 1)}V/{fmtNum(telemetry.ids_a, 3)}A
                </span>
              )}
            </div>
          </div>
        </div>
      )}

      {/* Ordered Step List + Step Parameter Editor */}
      {plan && (
        <div className="grid-2" style={{ alignItems: 'start' }}>
          <div className="panel">
            <div className="panel-hdr">
              <span>Ordered Steps ({plan.steps.length})</span>
              <div className="row-inline">
                <select
                  className="select mono"
                  style={{ fontSize: 11.5, padding: '3px 7px' }}
                  value={newStepKind}
                  onChange={(e) => setNewStepKind(e.target.value as StepKind)}
                >
                  {ALL_STEP_KINDS.map((k) => (
                    <option key={k} value={k}>
                      {k}
                    </option>
                  ))}
                </select>
                <button type="button" className="btn btn-sm" onClick={addStep}>
                  + Add Step
                </button>
              </div>
            </div>
            <div style={{ overflowX: 'auto' }}>
              <table className="spec-table">
                <thead>
                  <tr>
                    <th style={{ width: 32 }}>#</th>
                    <th>Step</th>
                    <th>Summary</th>
                    <th style={{ width: 108 }}>Order</th>
                  </tr>
                </thead>
                <tbody>
                  {plan.steps.map((st, idx) => (
                    <tr
                      key={`${st.kind}-${idx}`}
                      className={`phase-row ${idx === selectedStepIdx ? 'selected' : ''}`}
                      onClick={() => setSelectedStepIdx(idx)}
                    >
                      <td className="mono muted">{idx + 1}</td>
                      <td>
                        <div style={{ fontWeight: 500 }}>{st.name || st.kind}</div>
                        <div className="mono muted" style={{ fontSize: 10.5 }}>
                          {st.kind}
                        </div>
                      </td>
                      <td className="mono muted" style={{ fontSize: 11.5 }}>
                        {summarizeStep(st)}
                      </td>
                      <td>
                        <div className="row-inline" style={{ gap: 4 }} onClick={(e) => e.stopPropagation()}>
                          <button
                            type="button"
                            className="btn btn-sm"
                            disabled={idx === 0}
                            onClick={() => moveStep(idx, -1)}
                            title="Move Up"
                          >
                            ↑
                          </button>
                          <button
                            type="button"
                            className="btn btn-sm"
                            disabled={idx === plan.steps.length - 1}
                            onClick={() => moveStep(idx, 1)}
                            title="Move Down"
                          >
                            ↓
                          </button>
                          <button
                            type="button"
                            className="btn btn-sm btn-danger"
                            onClick={() => deleteStep(idx)}
                            title="Delete Step"
                          >
                            ×
                          </button>
                        </div>
                      </td>
                    </tr>
                  ))}
                  {plan.steps.length === 0 && (
                    <tr>
                      <td colSpan={4} className="muted" style={{ textAlign: 'center', padding: 16 }}>
                        No steps in plan. Add a step above or pick a preset.
                      </td>
                    </tr>
                  )}
                </tbody>
              </table>
            </div>
          </div>

          {/* Step Inspector / Editor */}
          <div className="panel">
            <div className="panel-hdr">
              <span>
                Step Parameters {activeStep ? `(#${selectedStepIdx + 1} · ${activeStep.kind})` : ''}
              </span>
            </div>
            <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
              {!activeStep ? (
                <span className="muted">Select a step on the left to edit its parameters.</span>
              ) : (
                <StepEditor
                  step={activeStep}
                  onChange={(patch) => updateStep(selectedStepIdx, patch)}
                />
              )}
            </div>
          </div>
        </div>
      )}

      {/* Recent Live SSE Log Tail */}
      {logs.length > 0 && (
        <div className="panel">
          <div className="panel-hdr">
            <span>Live Execution Log Stream</span>
            <span className="mono muted">{logs.length} events</span>
          </div>
          <div style={{ maxHeight: 190, overflowY: 'auto' }}>
            <table className="spec-table">
              <tbody>
                {logs.slice(0, 30).map((lg, i) => (
                  <tr key={`${lg.timestamp_ms}-${i}`}>
                    <td className="mono muted" style={{ width: 96 }}>
                      {fmtTimestamp(lg.timestamp_ms)}
                    </td>
                    <td style={{ width: 76 }}>
                      <span
                        className={
                          lg.level === 'Error' || lg.level === 'Safety'
                            ? 'tag tag-fail'
                            : lg.level === 'Warn'
                            ? 'tag tag-warn'
                            : 'tag tag-neutral'
                        }
                      >
                        {lg.level}
                      </span>
                    </td>
                    <td className="mono muted" style={{ width: 120 }}>
                      {lg.source}
                    </td>
                    <td className="mono">{lg.message}</td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
        </div>
      )}
    </div>
  );
};

const StepEditor: React.FC<{
  step: SweepStep;
  onChange: (patch: Partial<SweepStep>) => void;
}> = ({ step, onChange }) => {
  const num = (v: string, fallback: number) => {
    const n = Number(v);
    return Number.isFinite(n) ? n : fallback;
  };

  return (
    <>
      <div className="grid-2">
        <div className="field">
          <label>Step Name</label>
          <input
            className="input"
            value={step.name}
            onChange={(e) => onChange({ name: e.target.value })}
          />
        </div>
        <div className="field">
          <label>Step Kind</label>
          <input className="input mono muted" value={step.kind} readOnly />
        </div>
      </div>

      {step.kind === 'Wait' && (
        <div className="field">
          <label>Dwell Duration (s)</label>
          <input
            type="number"
            step="0.1"
            min="0"
            max="60"
            className="input mono"
            value={step.wait_s}
            onChange={(e) => onChange({ wait_s: num(e.target.value, 0) })}
          />
        </div>
      )}

      {step.kind === 'SetBias' && (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
          {step.bias_channels.map((ch, idx) => (
            <div
              key={ch.channel}
              className="grid-4"
              style={{ padding: 8, border: '1px solid var(--border)', borderRadius: 6 }}
            >
              <div className="field">
                <label>CH{ch.channel} Label</label>
                <input
                  className="input"
                  value={ch.label}
                  onChange={(e) => {
                    const next = step.bias_channels.map((c, i) =>
                      i === idx ? { ...c, label: e.target.value } : c
                    );
                    onChange({ bias_channels: next });
                  }}
                />
              </div>
              <div className="field">
                <label>Target (V)</label>
                <input
                  type="number"
                  step="0.1"
                  className="input mono"
                  value={ch.target_voltage_v}
                  onChange={(e) => {
                    const next = step.bias_channels.map((c, i) =>
                      i === idx ? { ...c, target_voltage_v: num(e.target.value, c.target_voltage_v) } : c
                    );
                    onChange({ bias_channels: next });
                  }}
                />
              </div>
              <div className="field">
                <label>I Limit (A)</label>
                <input
                  type="number"
                  step="0.01"
                  className="input mono"
                  value={ch.current_limit_a}
                  onChange={(e) => {
                    const next = step.bias_channels.map((c, i) =>
                      i === idx ? { ...c, current_limit_a: num(e.target.value, c.current_limit_a) } : c
                    );
                    onChange({ bias_channels: next });
                  }}
                />
              </div>
              <div className="field">
                <label>Pinch-Off (V)</label>
                <input
                  type="number"
                  step="0.1"
                  className="input mono"
                  value={ch.pinch_off_v}
                  onChange={(e) => {
                    const next = step.bias_channels.map((c, i) =>
                      i === idx ? { ...c, pinch_off_v: num(e.target.value, c.pinch_off_v) } : c
                    );
                    onChange({ bias_channels: next });
                  }}
                />
              </div>
            </div>
          ))}
        </div>
      )}

      {(step.kind === 'CwPowerSweep' || step.kind === 'PulsedPowerSweep') && (
        <>
          <div className="grid-3">
            <div className="field">
              <label>Start Freq (GHz)</label>
              <input
                type="number"
                step="0.1"
                className="input mono"
                value={step.start_freq_hz / 1e9}
                onChange={(e) => onChange({ start_freq_hz: num(e.target.value, 2.4) * 1e9 })}
              />
            </div>
            <div className="field">
              <label>Stop Freq (GHz)</label>
              <input
                type="number"
                step="0.1"
                className="input mono"
                value={step.stop_freq_hz / 1e9}
                onChange={(e) => onChange({ stop_freq_hz: num(e.target.value, 2.4) * 1e9 })}
              />
            </div>
            <div className="field">
              <label>Freq Points</label>
              <input
                type="number"
                min="1"
                max="201"
                className="input mono"
                value={step.freq_points}
                onChange={(e) => onChange({ freq_points: Math.max(1, Math.round(num(e.target.value, 1))) })}
              />
            </div>
          </div>
          <div className="grid-3">
            <div className="field">
              <label>Start Pin (dBm)</label>
              <input
                type="number"
                step="1"
                className="input mono"
                value={step.start_pin_dbm}
                onChange={(e) => onChange({ start_pin_dbm: num(e.target.value, -15) })}
              />
            </div>
            <div className="field">
              <label>Stop Pin (dBm)</label>
              <input
                type="number"
                step="1"
                className="input mono"
                value={step.stop_pin_dbm}
                onChange={(e) => onChange({ stop_pin_dbm: num(e.target.value, 16) })}
              />
            </div>
            <div className="field">
              <label>Power Points</label>
              <input
                type="number"
                min="2"
                max="201"
                className="input mono"
                value={step.power_points}
                onChange={(e) => onChange({ power_points: Math.max(1, Math.round(num(e.target.value, 11))) })}
              />
            </div>
          </div>
          <div className="row-inline">
            <label className="check-row">
              <input
                type="checkbox"
                checked={step.enable_power_leveling}
                onChange={(e) => onChange({ enable_power_leveling: e.target.checked })}
              />
              Closed-Loop Pin Leveling (tol ±{step.level_tol_db} dB)
            </label>
          </div>
          {step.kind === 'PulsedPowerSweep' && (
            <div className="grid-4">
              <div className="field">
                <label>Period (µs)</label>
                <input
                  type="number"
                  step="1"
                  className="input mono"
                  value={step.pulse_plan.period_s * 1e6}
                  onChange={(e) =>
                    onChange({
                      pulse_plan: {
                        ...step.pulse_plan,
                        enabled: true,
                        period_s: Math.max(0.5, num(e.target.value, 100)) * 1e-6,
                      },
                    })
                  }
                />
              </div>
              <div className="field">
                <label>RF Delay (µs)</label>
                <input
                  type="number"
                  step="0.5"
                  className="input mono"
                  value={step.pulse_plan.rf_delay_s * 1e6}
                  onChange={(e) =>
                    onChange({
                      pulse_plan: {
                        ...step.pulse_plan,
                        enabled: true,
                        rf_delay_s: Math.max(0, num(e.target.value, 5)) * 1e-6,
                      },
                    })
                  }
                />
              </div>
              <div className="field">
                <label>RF Width (µs)</label>
                <input
                  type="number"
                  step="0.5"
                  className="input mono"
                  value={step.pulse_plan.rf_width_s * 1e6}
                  onChange={(e) =>
                    onChange({
                      pulse_plan: {
                        ...step.pulse_plan,
                        enabled: true,
                        rf_width_s: Math.max(0.1, num(e.target.value, 15)) * 1e-6,
                      },
                    })
                  }
                />
              </div>
              <div className="field">
                <label>Gate Width (µs)</label>
                <input
                  type="number"
                  step="0.5"
                  className="input mono"
                  value={step.pulse_plan.sensor_gate_width_s * 1e6}
                  onChange={(e) =>
                    onChange({
                      pulse_plan: {
                        ...step.pulse_plan,
                        enabled: true,
                        sensor_gate_width_s: Math.max(0.1, num(e.target.value, 8)) * 1e-6,
                      },
                    })
                  }
                />
              </div>
            </div>
          )}
        </>
      )}

      {(step.kind === 'VnaSweep' || step.kind === 'Vna4PortTdrSweep') && (
        <div className="grid-3">
          <div className="field">
            <label>Start Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.start_freq_hz / 1e9}
              onChange={(e) => onChange({ start_freq_hz: num(e.target.value, 1) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Stop Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.stop_freq_hz / 1e9}
              onChange={(e) => onChange({ stop_freq_hz: num(e.target.value, 4) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Trace Points</label>
            <input
              type="number"
              min="2"
              max="2001"
              className="input mono"
              value={step.trace_points}
              onChange={(e) => onChange({ trace_points: Math.max(2, Math.round(num(e.target.value, 21))) })}
            />
          </div>
          <div className="field">
            <label>IF BW (kHz)</label>
            <input
              type="number"
              className="input mono"
              value={step.if_bw_hz / 1e3}
              onChange={(e) => onChange({ if_bw_hz: num(e.target.value, 10) * 1e3 })}
            />
          </div>
          <div className="field">
            <label>VNA Power (dBm)</label>
            <input
              type="number"
              className="input mono"
              value={step.vna_power_dbm}
              onChange={(e) => onChange({ vna_power_dbm: num(e.target.value, -10) })}
            />
          </div>
          {step.kind === 'Vna4PortTdrSweep' && (
            <div className="field">
              <label>Velocity Factor (TDR)</label>
              <input
                type="number"
                step="0.01"
                className="input mono"
                value={step.velocity_factor}
                onChange={(e) => onChange({ velocity_factor: num(e.target.value, 0.695) })}
              />
            </div>
          )}
        </div>
      )}

      {step.kind === 'SpectrumCapture' && (
        <div className="grid-3">
          <div className="field">
            <label>Start Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.start_freq_hz / 1e9}
              onChange={(e) => onChange({ start_freq_hz: num(e.target.value, 1) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Stop Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.stop_freq_hz / 1e9}
              onChange={(e) => onChange({ stop_freq_hz: num(e.target.value, 10) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Fundamental (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.fundamental_hz / 1e9}
              onChange={(e) => onChange({ fundamental_hz: num(e.target.value, 2.4) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>RBW (kHz)</label>
            <input
              type="number"
              className="input mono"
              value={step.rbw_hz / 1e3}
              onChange={(e) => onChange({ rbw_hz: num(e.target.value, 100) * 1e3 })}
            />
          </div>
          <div className="field">
            <label>Main BW (MHz)</label>
            <input
              type="number"
              className="input mono"
              value={step.main_bw_hz / 1e6}
              onChange={(e) => onChange({ main_bw_hz: num(e.target.value, 20) * 1e6 })}
            />
          </div>
          <div className="field">
            <label>Adj Offset (MHz)</label>
            <input
              type="number"
              className="input mono"
              value={step.adj_offset_hz / 1e6}
              onChange={(e) => onChange({ adj_offset_hz: num(e.target.value, 25) * 1e6 })}
            />
          </div>
        </div>
      )}

      {step.kind === 'SwitchRoute' && (
        <div className="grid-3">
          <div className="field">
            <label>Bank</label>
            <input
              type="number"
              min="1"
              className="input mono"
              value={step.switch_route.bank}
              onChange={(e) =>
                onChange({ switch_route: { ...step.switch_route, bank: Math.round(num(e.target.value, 1)) } })
              }
            />
          </div>
          <div className="field">
            <label>Port (1=DUT, 2..6=SOLT)</label>
            <input
              type="number"
              min="1"
              className="input mono"
              value={step.switch_route.port}
              onChange={(e) =>
                onChange({ switch_route: { ...step.switch_route, port: Math.round(num(e.target.value, 1)) } })
              }
            />
          </div>
          <div className="field">
            <label>Label</label>
            <input
              className="input"
              value={step.switch_route.label}
              onChange={(e) =>
                onChange({ switch_route: { ...step.switch_route, label: e.target.value } })
              }
            />
          </div>
        </div>
      )}

      {step.kind === 'NoiseFigureSweep' && (
        <div className="grid-3">
          <div className="field">
            <label>Start Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.start_freq_hz / 1e9}
              onChange={(e) => onChange({ start_freq_hz: num(e.target.value, 1) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Stop Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.stop_freq_hz / 1e9}
              onChange={(e) => onChange({ stop_freq_hz: num(e.target.value, 4) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Freq Points</label>
            <input
              type="number"
              min="1"
              className="input mono"
              value={step.freq_points}
              onChange={(e) => onChange({ freq_points: Math.max(1, Math.round(num(e.target.value, 7))) })}
            />
          </div>
        </div>
      )}

      {step.kind === 'TwoToneImd3Sweep' && (
        <div className="grid-3">
          <div className="field">
            <label>Center Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.start_freq_hz / 1e9}
              onChange={(e) => {
                const hz = num(e.target.value, 2.4) * 1e9;
                onChange({ start_freq_hz: hz, stop_freq_hz: hz });
              }}
            />
          </div>
          <div className="field">
            <label>Tone Spacing (MHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.tone_spacing_hz / 1e6}
              onChange={(e) => onChange({ tone_spacing_hz: num(e.target.value, 1) * 1e6 })}
            />
          </div>
          <div className="field">
            <label>Power Points</label>
            <input
              type="number"
              min="1"
              className="input mono"
              value={step.power_points}
              onChange={(e) => onChange({ power_points: Math.max(1, Math.round(num(e.target.value, 3))) })}
            />
          </div>
        </div>
      )}

      {step.kind === 'PhaseNoiseSweep' && (
        <div className="grid-3">
          <div className="field">
            <label>Carrier (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.fundamental_hz / 1e9}
              onChange={(e) => onChange({ fundamental_hz: num(e.target.value, 2.4) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Start Offset (kHz)</label>
            <input
              type="number"
              className="input mono"
              value={step.pn_start_offset_hz / 1e3}
              onChange={(e) => onChange({ pn_start_offset_hz: num(e.target.value, 1) * 1e3 })}
            />
          </div>
          <div className="field">
            <label>Stop Offset (MHz)</label>
            <input
              type="number"
              className="input mono"
              value={step.pn_stop_offset_hz / 1e6}
              onChange={(e) => onChange({ pn_stop_offset_hz: num(e.target.value, 10) * 1e6 })}
            />
          </div>
        </div>
      )}

      {step.kind === 'IqEvmDpdCapture' && (
        <div className="grid-3">
          <div className="field">
            <label>Carrier (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.fundamental_hz / 1e9}
              onChange={(e) => onChange({ fundamental_hz: num(e.target.value, 2.4) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>QAM Order</label>
            <select
              className="select mono"
              value={step.qam_order}
              onChange={(e) => onChange({ qam_order: Number(e.target.value) })}
            >
              <option value={16}>16-QAM</option>
              <option value={64}>64-QAM</option>
              <option value={256}>256-QAM</option>
            </select>
          </div>
          <div className="field">
            <label>Symbols</label>
            <input
              type="number"
              min="16"
              max="4096"
              className="input mono"
              value={step.iq_num_symbols}
              onChange={(e) => onChange({ iq_num_symbols: Math.round(num(e.target.value, 256)) })}
            />
          </div>
          <label className="check-row">
            <input
              type="checkbox"
              checked={step.enable_dpd}
              onChange={(e) => onChange({ enable_dpd: e.target.checked })}
            />
            Enable Memory-Polynomial DPD
          </label>
        </div>
      )}

      {step.kind === 'LoadPullSweep' && (
        <div className="grid-4">
          <div className="field">
            <label>Freq (GHz)</label>
            <input
              type="number"
              step="0.1"
              className="input mono"
              value={step.fundamental_hz / 1e9}
              onChange={(e) => onChange({ fundamental_hz: num(e.target.value, 2.4) * 1e9 })}
            />
          </div>
          <div className="field">
            <label>Max |ΓL|</label>
            <input
              type="number"
              step="0.05"
              min="0.1"
              max="0.95"
              className="input mono"
              value={step.load_pull_max_gamma}
              onChange={(e) => onChange({ load_pull_max_gamma: num(e.target.value, 0.72) })}
            />
          </div>
          <div className="field">
            <label>Rings</label>
            <input
              type="number"
              min="1"
              max="8"
              className="input mono"
              value={step.load_pull_rings}
              onChange={(e) => onChange({ load_pull_rings: Math.round(num(e.target.value, 3)) })}
            />
          </div>
          <div className="field">
            <label>Angles</label>
            <input
              type="number"
              min="4"
              max="36"
              className="input mono"
              value={step.load_pull_angles}
              onChange={(e) => onChange({ load_pull_angles: Math.round(num(e.target.value, 12)) })}
            />
          </div>
        </div>
      )}

      {step.kind === 'WaferMapSweep' && (
        <div className="grid-2">
          <div className="field">
            <label>Wafer ID</label>
            <input
              className="input mono"
              value={step.wafer_id}
              onChange={(e) => onChange({ wafer_id: e.target.value })}
            />
          </div>
          <div className="field">
            <label>Wafer Radius (Dies)</label>
            <input
              type="number"
              min="1"
              max="10"
              className="input mono"
              value={step.wafer_radius_dies}
              onChange={(e) => onChange({ wafer_radius_dies: Math.round(num(e.target.value, 3)) })}
            />
          </div>
        </div>
      )}
    </>
  );
};
