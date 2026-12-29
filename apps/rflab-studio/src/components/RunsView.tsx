import React, { useEffect, useMemo, useState } from 'react';
import {
  complexDb,
  complexDeg,
  fmtDurationMs,
  fmtFreq,
  fmtGammaPolar,
  fmtImpedance,
  fmtLimits,
  fmtNum,
  type MeasurementEvaluation,
  type RunRecord,
  type StudioState,
  type SweepExecutionOutput,
  type ThemeMode,
  type WaferDieResult,
} from '../types/rflab';
import {
  Imd3Plot,
  IqEvmPlot,
  LoadPullPlot,
  NoiseFigurePlot,
  PhaseNoisePlot,
  PowerSweepPlot,
  SpectrumPlot,
  Vna2PortPlot,
  Vna4PortTdrPlot,
  WaferMapPlot,
} from './CanvasPlots';

interface RunsViewProps {
  state: StudioState | null;
  run: RunRecord | null;
  loadingRun: boolean;
  busyAction: boolean;
  theme: ThemeMode;
  onLaunchSandboxAndSuite: () => void;
  onGoSmartConnect: () => void;
}

interface PlotTarget {
  key: string;
  label: string;
  kind:
    | 'power'
    | 'vna'
    | 'spectrum'
    | 'nf'
    | 'imd3'
    | 'pn'
    | 'vna4p'
    | 'iq'
    | 'loadpull'
    | 'wafer';
  index: number;
}

function listAvailablePlots(out: SweepExecutionOutput): PlotTarget[] {
  const list: PlotTarget[] = [];
  out.power_results.forEach((r, i) =>
    list.push({ key: `power_${i + 1}`, label: r.plan_name || `Power #${i + 1}`, kind: 'power', index: i })
  );
  out.vna_results.forEach((r, i) =>
    list.push({ key: `vna_${i + 1}`, label: r.plan_name || `VNA 2P #${i + 1}`, kind: 'vna', index: i })
  );
  out.vna4port_results.forEach((r, i) =>
    list.push({ key: `vna4p_${i + 1}`, label: r.plan_name || `VNA 4P/TDR #${i + 1}`, kind: 'vna4p', index: i })
  );
  out.spectrum_results.forEach((r, i) =>
    list.push({ key: `spectrum_${i + 1}`, label: r.plan_name || `Spectrum #${i + 1}`, kind: 'spectrum', index: i })
  );
  out.noise_figure_results.forEach((r, i) =>
    list.push({ key: `nf_${i + 1}`, label: r.plan_name || `Noise Fig #${i + 1}`, kind: 'nf', index: i })
  );
  out.imd3_results.forEach((r, i) =>
    list.push({ key: `imd3_${i + 1}`, label: r.plan_name || `IMD3 #${i + 1}`, kind: 'imd3', index: i })
  );
  out.phase_noise_results.forEach((r, i) =>
    list.push({ key: `pn_${i + 1}`, label: r.plan_name || `Phase Noise #${i + 1}`, kind: 'pn', index: i })
  );
  out.iq_evm_results.forEach((r, i) =>
    list.push({ key: `iq_${i + 1}`, label: r.plan_name || `IQ/DPD #${i + 1}`, kind: 'iq', index: i })
  );
  out.load_pull_results.forEach((r, i) =>
    list.push({ key: `loadpull_${i + 1}`, label: r.plan_name || `Load-Pull #${i + 1}`, kind: 'loadpull', index: i })
  );
  out.wafer_map_results.forEach((r, i) =>
    list.push({ key: `wafer_${i + 1}`, label: r.plan_name || `Wafer #${i + 1}`, kind: 'wafer', index: i })
  );
  return list;
}

function outcomeTagClass(outcome: MeasurementEvaluation['outcome']): string {
  if (outcome === 'Pass') return 'tag tag-pass';
  if (outcome === 'Marginal') return 'tag tag-warn';
  if (outcome === 'Fail') return 'tag tag-fail';
  return 'tag tag-neutral';
}

function outcomeLabel(outcome: MeasurementEvaluation['outcome']): string {
  if (outcome === 'Pass') return 'PASS';
  if (outcome === 'Marginal') return 'MARGINAL';
  if (outcome === 'Fail') return 'FAIL';
  return 'INFO';
}

export const RunsView: React.FC<RunsViewProps> = ({
  state,
  run,
  loadingRun,
  busyAction,
  theme,
  onLaunchSandboxAndSuite,
  onGoSmartConnect,
}) => {
  const [selectedEvalIdx, setSelectedEvalIdx] = useState<number>(0);
  const [manualPlotKey, setManualPlotKey] = useState<string | null>(null);
  const [selectedDie, setSelectedDie] = useState<WaferDieResult | null>(null);

  useEffect(() => {
    setSelectedEvalIdx(0);
    setManualPlotKey(null);
    setSelectedDie(null);
  }, [run?.run_id]);

  const plots = useMemo(() => (run ? listAvailablePlots(run.output) : []), [run]);

  if (!run) {
    return (
      <div className="empty-state">
        <div className="empty-card">
          <div className="row-between">
            <h2>No Measurement Runs Captured Yet</h2>
            <span className="tag tag-neutral">
              {state ? `${state.roles_connected}/${state.roles_total} Roles` : 'Connecting'}
            </span>
          </div>
          <p>
            Launch the full 14-instrument mixed-brand virtual RF bench (Keysight, Rohde &amp; Schwarz,
            Keithley, Maury, FormFactor) with ground-truth scalar + 12-term SOLT calibration and
            execute the complete GaN PA Pro characterization suite in one click — or attach real
            VISA / HiSLIP / SCPI hardware directly.
          </p>
          <div className="row-inline" style={{ marginTop: 4 }}>
            <button
              type="button"
              className="btn btn-solid"
              disabled={busyAction || Boolean(state?.sweep_running)}
              onClick={onLaunchSandboxAndSuite}
            >
              {busyAction || state?.sweep_running
                ? 'Running Sandbox & Full Suite...'
                : 'Start 14-Instrument Virtual Sandbox & Run Full Suite'}
            </button>
            <button type="button" className="btn" onClick={onGoSmartConnect}>
              Smart Connect Real Hardware (IP / VISA)
            </button>
          </div>
          {loadingRun && <span className="mono muted">Loading run record...</span>}
        </div>
      </div>
    );
  }

  const out = run.output;
  const evals = out.evaluations;
  const clampedEvalIdx = Math.min(selectedEvalIdx, Math.max(0, evals.length - 1));
  const selectedEval = evals[clampedEvalIdx] ?? null;

  const activePlotKey = manualPlotKey ?? selectedEval?.plot_ref ?? plots[0]?.key ?? null;
  const activePlot = plots.find((p) => p.key === activePlotKey) ?? plots[0] ?? null;

  const passTotal = run.eval_pass_count + run.eval_marginal_count;
  const evalCount = evals.length;

  const calSummary = (() => {
    const parts: string[] = [];
    if (state?.vna_cal.calibrated) parts.push(`SOLT 12-Term (${state.vna_cal.points} pts)`);
    if (state?.scalar_cal.pin_loaded && state?.scalar_cal.pout_loaded) parts.push('Scalar S2P');
    return parts.length > 0 ? parts.join(' + ') : 'Uncalibrated';
  })();

  const safetySummary = state?.aborted
    ? `ABORTED: ${state.abort_reason || 'Interlock tripped'}`
    : state?.safety_limits.enforce_pinch_off_sequence
    ? `Pinch-Off Enforced · Max ${fmtNum(state.safety_limits.max_source_dbm, 0)} dBm / ${fmtNum(state.safety_limits.max_drain_voltage_v, 0)} V`
    : 'Active';

  const kvRows = buildKvSummary(out, activePlot, selectedDie);

  return (
    <>
      <section className="meta-strip">
        <div className="meta-item">
          <span className="meta-k">DUT Serial</span>
          <span className="meta-v">{run.dut_serial}</span>
        </div>
        <div className="meta-item">
          <span className="meta-k">Total Duration</span>
          <span className="meta-v">{fmtDurationMs(run.total_duration_ms)}</span>
        </div>
        <div className="meta-item">
          <span className="meta-k">Measurements</span>
          <span className="meta-v">
            {passTotal} / {evalCount} Passed
            {run.eval_fail_count > 0 ? ` · ${run.eval_fail_count} Failed` : ''}
          </span>
        </div>
        <div className="meta-item">
          <span className="meta-k">Calibration</span>
          <span className="meta-v">{calSummary}</span>
        </div>
        <div className="meta-item">
          <span className="meta-k">Safety Interlock</span>
          <span className="meta-v" style={state?.aborted ? { color: 'var(--fail-fg)' } : undefined}>
            {safetySummary}
          </span>
        </div>
      </section>

      <div className="workspace">
        {/* Left: Authentic TofuPilot Phases & Measurements Spec Table */}
        <section className="phases-pane">
          <div className="pane-h">
            <h2>Phases &amp; Measurements</h2>
            <span className="mono muted">
              {evalCount} metrics · {run.eval_fail_count} failures · click row to inspect plot
            </span>
          </div>

          {evals.length === 0 ? (
            <div className="panel">
              <div className="panel-body muted">
                No spec evaluations recorded for this run ({plots.length} plot datasets available on the right).
              </div>
            </div>
          ) : (
            <div className="table-wrap">
              <table className="spec-table">
                <thead>
                  <tr>
                    <th>Phase / Measurement</th>
                    <th>Value</th>
                    <th>Spec Limits</th>
                    <th>Margin</th>
                    <th>Time</th>
                    <th>Status</th>
                  </tr>
                </thead>
                <tbody>
                  {evals.map((ev, idx) => {
                    const isSelected = manualPlotKey === null ? idx === clampedEvalIdx : ev.plot_ref === activePlotKey && idx === clampedEvalIdx;
                    const markerPct = Math.max(2, Math.min(98, ev.normalized_pos * 100));
                    const markerCls =
                      ev.outcome === 'Fail'
                        ? 'limit-marker fail'
                        : ev.outcome === 'Marginal'
                        ? 'limit-marker warn'
                        : 'limit-marker';
                    return (
                      <tr
                        key={`${ev.phase_name}-${ev.metric_name}-${idx}`}
                        className={`phase-row ${isSelected ? 'selected' : ''}`}
                        onClick={() => {
                          setSelectedEvalIdx(idx);
                          setManualPlotKey(null);
                          setSelectedDie(null);
                        }}
                      >
                        <td>
                          <div style={{ fontWeight: 500 }}>{ev.metric_name}</div>
                          <div className="muted" style={{ fontSize: 11 }}>
                            {ev.phase_name}
                          </div>
                        </td>
                        <td className="mono" style={{ fontWeight: 600 }}>
                          {fmtNum(ev.measured_value, 2)} {ev.unit}
                        </td>
                        <td className="mono muted">
                          {fmtLimits(ev.min_limit, ev.max_limit, ev.unit)}
                        </td>
                        <td>
                          <div className="limit-bar" title={`Normalized position ${(ev.normalized_pos * 100).toFixed(0)}%`}>
                            <div className="limit-track">
                              <div className="limit-ok" />
                              <div className={markerCls} style={{ left: `${markerPct}%` }} />
                            </div>
                          </div>
                        </td>
                        <td className="mono muted">{fmtDurationMs(ev.duration_ms)}</td>
                        <td>
                          <span className={outcomeTagClass(ev.outcome)}>{outcomeLabel(ev.outcome)}</span>
                        </td>
                      </tr>
                    );
                  })}
                </tbody>
              </table>
            </div>
          )}
        </section>

        {/* Right: High-DPI Interactive Canvas Plot Inspector + Key-Value Summary */}
        <section className="detail-pane">
          {plots.length > 1 && (
            <div className="pill-bar">
              {plots.map((pt) => (
                <button
                  key={pt.key}
                  type="button"
                  className={`pill-btn ${activePlot?.key === pt.key ? 'active' : ''}`}
                  onClick={() => {
                    setManualPlotKey(pt.key);
                    setSelectedDie(null);
                  }}
                >
                  {pt.label}
                </button>
              ))}
            </div>
          )}

          {activePlot ? (
            renderPlot(out, activePlot, theme, selectedDie, setSelectedDie)
          ) : (
            <div className="panel">
              <div className="panel-body muted">No plot dataset in this run.</div>
            </div>
          )}

          {kvRows.length > 0 && (
            <div className="kv-list">
              {kvRows.map(([k, v]) => (
                <div className="kv-row" key={k}>
                  <span className="sec">{k}</span>
                  <span className="mono" style={{ fontWeight: 600 }}>
                    {v}
                  </span>
                </div>
              ))}
            </div>
          )}
        </section>
      </div>
    </>
  );
};

function renderPlot(
  out: SweepExecutionOutput,
  target: PlotTarget,
  theme: ThemeMode,
  selectedDie: WaferDieResult | null,
  onSelectDie: (d: WaferDieResult) => void
): React.ReactNode {
  switch (target.kind) {
    case 'power':
      return <PowerSweepPlot data={out.power_results[target.index]} theme={theme} />;
    case 'vna':
      return <Vna2PortPlot data={out.vna_results[target.index]} theme={theme} />;
    case 'vna4p':
      return <Vna4PortTdrPlot data={out.vna4port_results[target.index]} theme={theme} />;
    case 'spectrum':
      return <SpectrumPlot data={out.spectrum_results[target.index]} theme={theme} />;
    case 'nf':
      return <NoiseFigurePlot data={out.noise_figure_results[target.index]} theme={theme} />;
    case 'imd3':
      return <Imd3Plot data={out.imd3_results[target.index]} theme={theme} />;
    case 'pn':
      return <PhaseNoisePlot data={out.phase_noise_results[target.index]} theme={theme} />;
    case 'iq':
      return <IqEvmPlot data={out.iq_evm_results[target.index]} theme={theme} />;
    case 'loadpull':
      return <LoadPullPlot data={out.load_pull_results[target.index]} theme={theme} />;
    case 'wafer':
      return (
        <WaferMapPlot
          data={out.wafer_map_results[target.index]}
          theme={theme}
          selectedDie={selectedDie}
          onSelectDie={onSelectDie}
        />
      );
  }
}

function buildKvSummary(
  out: SweepExecutionOutput,
  target: PlotTarget | null,
  selectedDie: WaferDieResult | null
): [string, string][] {
  if (!target) return [];
  switch (target.kind) {
    case 'power': {
      const r = out.power_results[target.index];
      if (!r) return [];
      const first = r.points[0];
      const last = r.points[r.points.length - 1];
      return [
        ['Small-Signal Gain', `${fmtNum(r.small_signal_gain_db)} dB`],
        ['P1dB (In / Out)', `${fmtNum(r.p1db_in_dbm, 2, true)} / ${fmtNum(r.p1db_out_dbm, 2, true)} dBm`],
        ['Psat', `${fmtNum(r.psat_dbm, 2, true)} dBm`],
        ['Peak PAE', `${fmtNum(r.max_pae_pct, 2)} %`],
        ['Mode / Duty Cycle', first?.pulsed ? `Pulsed (${(first.duty_cycle * 100).toFixed(1)}%)` : 'CW (100%)'],
        ['Bias @ Peak (Vds / Ids)', last ? `${fmtNum(last.vds_v, 2)} V / ${fmtNum(last.ids_a, 3)} A` : '—'],
      ];
    }
    case 'vna': {
      const r = out.vna_results[target.index];
      if (!r || r.points.length === 0) return [];
      const mid = r.points[Math.floor(r.points.length / 2)];
      return [
        ['Frequency Span', `${fmtFreq(r.points[0].freq_hz, 2)} .. ${fmtFreq(r.points[r.points.length - 1].freq_hz, 2)}`],
        ['Calibration State', r.calibrated ? '12-Term SOLT Applied' : 'Uncalibrated (Raw)'],
        [`S21 @ ${fmtFreq(mid.freq_hz, 2)}`, `${fmtNum(complexDb(mid.s21))} dB ∠ ${fmtNum(complexDeg(mid.s21), 1)}°`],
        [`S11 @ ${fmtFreq(mid.freq_hz, 2)}`, `${fmtNum(complexDb(mid.s11))} dB`],
        [`S22 @ ${fmtFreq(mid.freq_hz, 2)}`, `${fmtNum(complexDb(mid.s22))} dB`],
        ['Reference Impedance Z0', `${fmtNum(r.z0_ohms, 1)} Ω`],
      ];
    }
    case 'vna4p': {
      const r = out.vna4port_results[target.index];
      if (!r) return [];
      return [
        ['Min Differential |SDD21|', `${fmtNum(r.min_sdd21_db)} dB`],
        ['Max Mode Conversion |SCD21|', `${fmtNum(r.max_scd21_db)} dB`],
        ['Peak TDR Impedance', `${fmtNum(r.peak_tdr_ohm, 2)} Ω`],
        ['Calibration', r.trl_calibrated ? 'TRL Calibrated' : 'Standard 4-Port'],
        ['Frequency / TDR Samples', `${r.points.length} freq pts · ${r.tdr_trace.length} TDR bins`],
      ];
    }
    case 'spectrum': {
      const r = out.spectrum_results[target.index];
      if (!r) return [];
      const rows: [string, string][] = [
        ['Span / RBW', `${fmtFreq(r.start_hz, 2)} .. ${fmtFreq(r.stop_hz, 2)} · RBW ${fmtFreq(r.rbw_hz, 0)}`],
        ['Channel Power', `${fmtNum(r.channel_power_dbm, 2, true)} dBm`],
        ['ACPR (Lower / Upper)', `${fmtNum(r.acpr_lower_dbc, 2)} / ${fmtNum(r.acpr_upper_dbc, 2)} dBc`],
      ];
      r.harmonics.slice(0, 3).forEach((h) => {
        rows.push([
          `Harmonic H${h.order} @ ${fmtFreq(h.freq_hz, 2)}`,
          `${fmtNum(h.power_dbm, 2, true)} dBm (${fmtNum(h.dbc, 2)} dBc)`,
        ]);
      });
      return rows;
    }
    case 'nf': {
      const r = out.noise_figure_results[target.index];
      if (!r) return [];
      const first = r.points[0];
      return [
        ['Average DUT Noise Figure', `${fmtNum(r.avg_nf_db, 2)} dB`],
        ['Min / Max NF', `${fmtNum(r.min_nf_db, 2)} dB / ${fmtNum(r.max_nf_db, 2)} dB`],
        ['Noise Source ENR (Pt 1)', first ? `${fmtNum(first.enr_db, 2)} dB` : '—'],
        ['2nd-Stage Rx NF De-embedded', first ? `${fmtNum(first.rx_nf_db, 2)} dB` : '—'],
        ['Associated Gain (Pt 1)', first ? `${fmtNum(first.dut_gain_db, 2)} dB` : '—'],
      ];
    }
    case 'imd3': {
      const r = out.imd3_results[target.index];
      if (!r) return [];
      const last = r.points[r.points.length - 1];
      return [
        ['Average OIP3', `${fmtNum(r.avg_oip3_dbm, 2, true)} dBm`],
        ['Average IIP3', `${fmtNum(r.avg_iip3_dbm, 2, true)} dBm`],
        ['IMD3 @ Highest Pin', last ? `${fmtNum(last.imd3_dbc, 2)} dBc` : '—'],
        ['SFDR @ Highest Pin', last ? `${fmtNum(last.sfdr_db, 1)} dB` : '—'],
        ['Tone Spacing Δf', last ? fmtFreq(last.tone_spacing_hz, 2) : '—'],
      ];
    }
    case 'pn': {
      const r = out.phase_noise_results[target.index];
      if (!r) return [];
      return [
        ['Carrier Frequency', fmtFreq(r.carrier_hz, 3)],
        ['RMS Phase Jitter', `${fmtNum(r.rms_jitter_fs, 2)} fs`],
        ['Integrated Phase Noise', `${fmtNum(r.integrated_phase_deg, 4)} °`],
        ['Spot @ 10 kHz Offset', `${fmtNum(r.spot_10khz_dbc, 2)} dBc/Hz`],
        ['Spot @ 1 MHz Offset', `${fmtNum(r.spot_1mhz_dbc, 2)} dBc/Hz`],
        ['Integration Window', `${fmtFreq(r.integrate_start_hz, 0)} .. ${fmtFreq(r.integrate_stop_hz, 0)}`],
      ];
    }
    case 'iq': {
      const r = out.iq_evm_results[target.index];
      if (!r) return [];
      return [
        ['Modulation / Sample Rate', `${r.qam_order}-QAM @ ${fmtFreq(r.sample_rate_hz, 1)}`],
        ['RMS EVM (Pre-DPD Raw)', `${fmtNum(r.evm_no_dpd_pct, 2)} %`],
        ['RMS EVM (Post-DPD)', `${fmtNum(r.evm_dpd_pct, 2)} %`],
        ['MER (Post-DPD)', `${fmtNum(r.mer_db, 2)} dB`],
        ['Eye Opening (Height / Width)', `${fmtNum(r.eye_height_norm, 3)} / ${fmtNum(r.eye_width_ui, 3)} UI`],
        ['Memory-Poly DPD Coeffs', `${r.dpd_coeffs.length} taps · ${r.rx_symbols_dpd.length} symbols`],
      ];
    }
    case 'loadpull': {
      const r = out.load_pull_results[target.index];
      if (!r) return [];
      const optPaePt = r.points.reduce(
        (best, cur) => (cur.pae_pct > best.pae_pct ? cur : best),
        r.points[0]
      );
      return [
        ['Frequency / Drive Pin', `${fmtFreq(r.freq_hz, 3)} @ ${fmtNum(r.pin_dbm, 1, true)} dBm`],
        ['Peak PAE', `${fmtNum(r.max_pae_pct, 2)} %`],
        ['Optimal ΓL (PAE)', fmtGammaPolar(r.opt_gamma_pae)],
        ['Optimal Z_load (PAE)', optPaePt ? fmtImpedance(optPaePt.z_load_ohm) : '—'],
        ['Peak Pout', `${fmtNum(r.max_pout_dbm, 2, true)} dBm`],
        ['Optimal ΓL (Pout)', fmtGammaPolar(r.opt_gamma_pout)],
      ];
    }
    case 'wafer': {
      const r = out.wafer_map_results[target.index];
      if (!r) return [];
      const rows: [string, string][] = [
        ['Wafer ID', r.wafer_id],
        ['Yield', `${fmtNum(r.yield_pct, 2)} % (${r.pass_count} Pass · ${r.marginal_count} Marginal · ${r.fail_count} Fail)`],
        ['Total Screened Dies', String(r.dies.length)],
      ];
      if (selectedDie) {
        rows.push(
          ['Selected Die', `(${selectedDie.col}, ${selectedDie.row}) — ${selectedDie.outcome.toUpperCase()}`],
          ['Die Gain / P1dB', `${fmtNum(selectedDie.gain_db, 2)} dB / ${fmtNum(selectedDie.p1db_dbm, 2)} dBm`],
          ['Die PAE / NF', `${fmtNum(selectedDie.pae_pct, 1)} % / ${fmtNum(selectedDie.nf_db, 2)} dB`]
        );
      }
      return rows;
    }
  }
}
