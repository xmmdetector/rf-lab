export type ThemeMode = 'dark' | 'light';

export type NavTab =
  | 'runs'
  | 'plans'
  | 'bench'
  | 'chronograph'
  | 'calibration'
  | 'bias'
  | 'catalog'
  | 'security';

export type RoleName =
  | 'Source'
  | 'Pin'
  | 'Pout'
  | 'Bias'
  | 'Chronograph'
  | 'VNA'
  | 'SpectrumAnalyzer'
  | 'SwitchMatrix'
  | 'NoiseSource'
  | 'Oscilloscope'
  | 'AWG'
  | 'LoadPullTuner'
  | 'WaferProber'
  | 'AuxSource';

export const ALL_ROLES: readonly RoleName[] = [
  'Source',
  'Pin',
  'Pout',
  'Bias',
  'Chronograph',
  'VNA',
  'SpectrumAnalyzer',
  'SwitchMatrix',
  'NoiseSource',
  'Oscilloscope',
  'AWG',
  'LoadPullTuner',
  'WaferProber',
  'AuxSource',
] as const;

export type StepKind =
  | 'SetBias'
  | 'Wait'
  | 'CwPowerSweep'
  | 'PulsedPowerSweep'
  | 'VnaSweep'
  | 'SpectrumCapture'
  | 'SwitchRoute'
  | 'NoiseFigureSweep'
  | 'TwoToneImd3Sweep'
  | 'PhaseNoiseSweep'
  | 'Vna4PortTdrSweep'
  | 'IqEvmDpdCapture'
  | 'LoadPullSweep'
  | 'WaferMapSweep';

export const ALL_STEP_KINDS: readonly StepKind[] = [
  'SetBias',
  'Wait',
  'CwPowerSweep',
  'PulsedPowerSweep',
  'VnaSweep',
  'SpectrumCapture',
  'SwitchRoute',
  'NoiseFigureSweep',
  'TwoToneImd3Sweep',
  'PhaseNoiseSweep',
  'Vna4PortTdrSweep',
  'IqEvmDpdCapture',
  'LoadPullSweep',
  'WaferMapSweep',
] as const;

export type ReadinessStatus = 'Available' | 'NeedsCalibration' | 'Blocked';
export type SpecOutcome = 'Pass' | 'Marginal' | 'Fail' | 'NotEvaluated';

export interface ComplexVal {
  re: number;
  im: number;
}

export interface FrequencyRange {
  min_hz: number;
  max_hz: number;
}

export interface PowerRange {
  min_dbm: number;
  max_dbm: number;
}

export interface InstrumentCapabilities {
  manufacturer: string;
  model: string;
  profile_id: string;
  supported_roles: RoleName[];
  freq_range: FrequencyRange;
  power_range: PowerRange;
  supports_pulse: boolean;
  min_pulse_width_s: number;
  max_prf_hz: number;
  supports_ext_trigger: boolean;
  supports_10mhz_ref: boolean;
  num_channels: number;
  num_ports: number;
  max_voltage_v: number;
  max_current_a: number;
  min_rbw_hz: number;
  settling_time_s: number;
}

export interface DriverProfileItem {
  profile_id: string;
  manufacturer: string;
  model: string;
  idn_match: string;
  dialect: string;
  supported_roles: RoleName[];
  capabilities: InstrumentCapabilities;
}

export interface ProfilesResponse {
  total: number;
  count: number;
  profiles: DriverProfileItem[];
}

export interface RoleAssignment {
  role: RoleName;
  resource_address: string;
  profile_id: string;
  connected: boolean;
  idn: string;
  capabilities: InstrumentCapabilities;
}

export interface ScanEntry {
  kind: string;
  name: string;
  status: ReadinessStatus;
  reasons: string[];
  required_roles: RoleName[];
  missing_roles: RoleName[];
}

export interface ScanReport {
  timestamp_ms: number;
  bench: RoleAssignment[];
  measurements: ScanEntry[];
}

export interface BiasChannelConfig {
  channel: number;
  label: string;
  target_voltage_v: number;
  current_limit_a: number;
  pinch_off_v: number;
  ramp_step_v: number;
  ramp_delay_s: number;
  is_gate: boolean;
}

export interface BiasReading {
  channel: number;
  voltage_v: number;
  current_a: number;
  output_enabled: boolean;
  in_compliance: boolean;
}

export interface PulseTimingPlan {
  enabled: boolean;
  period_s: number;
  drain_delay_s: number;
  drain_width_s: number;
  rf_delay_s: number;
  rf_width_s: number;
  sensor_gate_delay_s: number;
  sensor_gate_width_s: number;
  ref_clock_hz: number;
  use_external_trigger: boolean;
  pulsed_drain: boolean;
}

export interface TimingViolation {
  code: string;
  severity: 'error' | 'warning' | string;
  message: string;
}

export interface ChronographTrackSegment {
  name: string;
  delay_s: number;
  width_s: number;
  period_s: number;
  color_hint: string;
}

export interface ChronographValidationResponse {
  valid: boolean;
  duty_cycle_pct: number;
  prf_hz: number;
  violations: TimingViolation[];
  timeline: ChronographTrackSegment[];
}

export interface SafetyLimits {
  max_source_dbm: number;
  max_drain_current_a: number;
  max_gate_current_a: number;
  max_drain_voltage_v: number;
  enforce_pinch_off_sequence: boolean;
  watchdog_poll_ms: number;
}

export interface FaultInjectionState {
  available: boolean;
  inject_drain_overcurrent: boolean;
  inject_overrange_sentinel: boolean;
  inject_pin_disconnect: boolean;
  inject_vna_systematic_errors: boolean;
}

export interface ScalarLossPoint {
  freq_hz: number;
  loss_db: number;
}

export interface ScalarCalState {
  pin_loaded: boolean;
  pout_loaded: boolean;
  pin_points: number;
  pout_points: number;
  pin_min_hz: number;
  pin_max_hz: number;
  pout_min_hz: number;
  pout_max_hz: number;
  calibrated_timestamp_ms: number;
  max_age_hours: number;
  valid_1_to_6ghz: boolean;
  pin_table: ScalarLossPoint[];
  pout_table: ScalarLossPoint[];
}

export interface VnaCalState {
  calibrated: boolean;
  points: number;
  min_hz: number;
  max_hz: number;
}

export interface SecurityStatus {
  auth_enabled: boolean;
  allow_remote_plugins: boolean;
  mcp_armed_for_rf: boolean;
  max_body_bytes: number;
  hard_ceilings: SafetyLimits;
  raw_scpi_mcp_tool_exposed: boolean;
}

export interface ProgressEventData {
  step_name: string;
  current: number;
  total: number;
  percent: number;
  detail: string;
}

export interface TelemetryEventData {
  freq_hz: number;
  pin_dbm: number;
  pout_dbm: number;
  gain_db: number;
  pae_pct: number;
  vds_v: number;
  ids_a: number;
  vgs_v: number;
  igs_a: number;
}

export interface LogEventData {
  timestamp_ms: number;
  level: string;
  source: string;
  message: string;
}

export interface HealthResponse {
  ok: boolean;
  status: string;
  version: string;
  auth_enabled: boolean;
  sandbox_running: boolean;
  mcp_armed_for_rf: boolean;
  sweep_running: boolean;
  aborted: boolean;
  profiles_loaded: number;
}

export interface StudioState {
  timestamp_ms: number;
  sandbox_running: boolean;
  sandbox_endpoints: Record<string, string>;
  roles_total: number;
  roles_connected: number;
  assignments: RoleAssignment[];
  profiles_loaded: number;
  scalar_cal: ScalarCalState;
  vna_cal: VnaCalState;
  safety_limits: SafetyLimits;
  hard_ceilings: SafetyLimits;
  faults: FaultInjectionState;
  aborted: boolean;
  abort_reason: string;
  sweep_running: boolean;
  active_plan_name: string;
  active_dut_serial: string;
  last_sweep_error: string;
  latest_progress: ProgressEventData | null;
  latest_telemetry: TelemetryEventData | null;
  latest_scan: ScanReport | null;
  live_bias: BiasReading[];
  run_count: number;
  latest_run_id: number;
  security: SecurityStatus;
  event_reason?: string;
}

export interface SwitchRoute {
  bank: number;
  port: number;
  label: string;
}

export interface SpecLimit {
  metric_name: string;
  unit: string;
  min_val: number | null;
  max_val: number | null;
}

export interface SweepStep {
  kind: StepKind;
  name: string;
  wait_s: number;
  bias_channels: BiasChannelConfig[];
  start_freq_hz: number;
  stop_freq_hz: number;
  freq_points: number;
  start_pin_dbm: number;
  stop_pin_dbm: number;
  power_points: number;
  enable_power_leveling: boolean;
  level_tol_db: number;
  pulse_plan: PulseTimingPlan;
  if_bw_hz: number;
  rbw_hz: number;
  trace_points: number;
  vna_power_dbm: number;
  fundamental_hz: number;
  main_bw_hz: number;
  adj_offset_hz: number;
  adj_bw_hz: number;
  switch_route: SwitchRoute;
  tone_spacing_hz: number;
  pn_start_offset_hz: number;
  pn_stop_offset_hz: number;
  qam_order: number;
  iq_sample_rate_hz: number;
  iq_num_symbols: number;
  enable_dpd: boolean;
  load_pull_max_gamma: number;
  load_pull_rings: number;
  load_pull_angles: number;
  wafer_radius_dies: number;
  wafer_id: string;
  velocity_factor: number;
}

export interface SweepPlan {
  name: string;
  dut_serial: string;
  safety: SafetyLimits;
  spec_limits: SpecLimit[];
  steps: SweepStep[];
}

export interface PresetPlanInfo {
  id: string;
  name: string;
  description: string;
  step_count: number;
  plan: SweepPlan;
}

export interface PresetsResponse {
  presets: PresetPlanInfo[];
}

export interface PowerSweepPoint {
  freq_hz: number;
  target_pin_dbm: number;
  source_set_dbm: number;
  pin_meas_dbm: number;
  pout_meas_dbm: number;
  pin_dut_dbm: number;
  pout_dut_dbm: number;
  gain_db: number;
  vds_v: number;
  ids_a: number;
  vgs_v: number;
  igs_a: number;
  dc_power_w: number;
  pae_pct: number;
  drain_eff_pct: number;
  pulsed: boolean;
  duty_cycle: number;
}

export interface PowerSweepResult {
  plan_name: string;
  timestamp_ms: number;
  points: PowerSweepPoint[];
  small_signal_gain_db: number;
  p1db_in_dbm: number;
  p1db_out_dbm: number;
  psat_dbm: number;
  max_pae_pct: number;
  aborted: boolean;
  abort_reason: string;
}

export interface VnaPoint {
  freq_hz: number;
  s11: ComplexVal;
  s21: ComplexVal;
  s12: ComplexVal;
  s22: ComplexVal;
}

export interface VnaSweepResult {
  plan_name: string;
  timestamp_ms: number;
  z0_ohms: number;
  calibrated: boolean;
  points: VnaPoint[];
}

export interface HarmonicPeak {
  order: number;
  freq_hz: number;
  power_dbm: number;
  dbc: number;
}

export interface SpectrumResult {
  plan_name: string;
  timestamp_ms: number;
  start_hz: number;
  stop_hz: number;
  rbw_hz: number;
  freqs_hz: number[];
  power_dbm: number[];
  harmonics: HarmonicPeak[];
  channel_power_dbm: number;
  acpr_lower_dbc: number;
  acpr_upper_dbc: number;
}

export interface NoiseFigurePoint {
  freq_hz: number;
  enr_db: number;
  y_factor_db: number;
  nf_total_db: number;
  rx_nf_db: number;
  dut_gain_db: number;
  nf_dut_db: number;
}

export interface NoiseFigureResult {
  plan_name: string;
  timestamp_ms: number;
  points: NoiseFigurePoint[];
  avg_nf_db: number;
  min_nf_db: number;
  max_nf_db: number;
}

export interface Imd3Point {
  center_freq_hz: number;
  tone_spacing_hz: number;
  pin_per_tone_dbm: number;
  p_fund_low_dbm: number;
  p_fund_high_dbm: number;
  p_im3_low_dbm: number;
  p_im3_high_dbm: number;
  imd3_dbc: number;
  oip3_dbm: number;
  iip3_dbm: number;
  sfdr_db: number;
}

export interface Imd3Result {
  plan_name: string;
  timestamp_ms: number;
  points: Imd3Point[];
  avg_oip3_dbm: number;
  avg_iip3_dbm: number;
}

export interface PhaseNoisePoint {
  offset_hz: number;
  dbc_per_hz: number;
}

export interface PhaseNoiseResult {
  plan_name: string;
  timestamp_ms: number;
  carrier_hz: number;
  integrate_start_hz: number;
  integrate_stop_hz: number;
  points: PhaseNoisePoint[];
  rms_jitter_fs: number;
  integrated_phase_deg: number;
  spot_10khz_dbc: number;
  spot_1mhz_dbc: number;
}

export interface Vna4PortPoint {
  freq_hz: number;
  se: ComplexVal[];
  sdd11: ComplexVal;
  sdd21: ComplexVal;
  sdd12: ComplexVal;
  sdd22: ComplexVal;
  scd21: ComplexVal;
  sdc21: ComplexVal;
  scc21: ComplexVal;
}

export interface TdrPoint {
  time_ns: number;
  distance_mm: number;
  rho: number;
  impedance_ohm: number;
}

export interface Vna4PortResult {
  plan_name: string;
  timestamp_ms: number;
  z0_ohms: number;
  trl_calibrated: boolean;
  points: Vna4PortPoint[];
  tdr_trace: TdrPoint[];
  min_sdd21_db: number;
  max_scd21_db: number;
  peak_tdr_ohm: number;
}

export interface IqEvmResult {
  plan_name: string;
  timestamp_ms: number;
  qam_order: number;
  sample_rate_hz: number;
  evm_no_dpd_pct: number;
  evm_dpd_pct: number;
  mer_db: number;
  eye_height_norm: number;
  eye_width_ui: number;
  rx_symbols_raw: ComplexVal[];
  rx_symbols_dpd: ComplexVal[];
  dpd_coeffs: ComplexVal[];
  eye_time_ui: number[];
  eye_trace_v: number[];
}

export interface LoadPullPoint {
  gamma_load: ComplexVal;
  z_load_ohm: ComplexVal;
  pout_dbm: number;
  gain_db: number;
  pae_pct: number;
}

export interface LoadPullContour {
  level_value: number;
  metric: string;
  gamma_ring: ComplexVal[];
}

export interface LoadPullResult {
  plan_name: string;
  timestamp_ms: number;
  freq_hz: number;
  pin_dbm: number;
  points: LoadPullPoint[];
  opt_gamma_pae: ComplexVal;
  max_pae_pct: number;
  opt_gamma_pout: ComplexVal;
  max_pout_dbm: number;
  pae_contours: LoadPullContour[];
  pout_contours: LoadPullContour[];
}

export interface WaferDieResult {
  col: number;
  row: number;
  gain_db: number;
  p1db_dbm: number;
  pae_pct: number;
  nf_db: number;
  outcome: SpecOutcome;
}

export interface WaferMapResult {
  plan_name: string;
  wafer_id: string;
  timestamp_ms: number;
  wafer_radius_dies: number;
  dies: WaferDieResult[];
  pass_count: number;
  marginal_count: number;
  fail_count: number;
  yield_pct: number;
}

export interface MeasurementEvaluation {
  phase_name: string;
  metric_name: string;
  unit: string;
  measured_value: number;
  min_limit: number | null;
  max_limit: number | null;
  normalized_pos: number;
  duration_ms: number;
  outcome: SpecOutcome;
  plot_ref: string;
}

export interface SweepExecutionOutput {
  plan_name: string;
  dut_serial: string;
  timestamp_ms: number;
  total_duration_ms: number;
  aborted: boolean;
  abort_reason: string;
  overall_pass: boolean;
  power_results: PowerSweepResult[];
  vna_results: VnaSweepResult[];
  spectrum_results: SpectrumResult[];
  noise_figure_results: NoiseFigureResult[];
  imd3_results: Imd3Result[];
  phase_noise_results: PhaseNoiseResult[];
  vna4port_results: Vna4PortResult[];
  iq_evm_results: IqEvmResult[];
  load_pull_results: LoadPullResult[];
  wafer_map_results: WaferMapResult[];
  evaluations: MeasurementEvaluation[];
}

export interface RunSummary {
  run_id: number;
  plan_name: string;
  dut_serial: string;
  timestamp_ms: number;
  overall_pass: boolean;
  total_duration_ms: number;
  aborted: boolean;
  abort_reason: string;
  eval_pass_count: number;
  eval_marginal_count: number;
  eval_fail_count: number;
  power_count: number;
  vna_count: number;
  spectrum_count: number;
  nf_count: number;
  imd3_count: number;
  phase_noise_count: number;
  vna4port_count: number;
  iq_evm_count: number;
  load_pull_count: number;
  wafer_map_count: number;
}

export interface RunRecord extends RunSummary {
  output: SweepExecutionOutput;
}

export interface RunsListResponse {
  count: number;
  runs: RunSummary[];
}

export interface ResourceInfo {
  address: string;
  kind: string;
  reachable: boolean;
  idn: string;
  manufacturer: string;
  model: string;
  serial: string;
  firmware: string;
}

export interface DiscoverResponse {
  count: number;
  visa_available: boolean;
  visa_dll: string;
  resources: ResourceInfo[];
}

export interface SmartConnectResponse {
  ok: boolean;
  role: RoleName;
  profile_id: string;
  resolved_address: string;
  idn: string;
  match_source: string;
  candidates_tried: string[];
  assigned: RoleAssignment;
}

export interface SandboxStartResponse {
  ok: boolean;
  already_running: boolean;
  assigned_count: number;
  assigned_roles: RoleAssignment[];
  warnings: string[];
  scan: ScanReport;
  initial_run: RunRecord | null;
}

export interface WireTraceEntry {
  timestamp_ms: number;
  direction: 'TX' | 'RX';
  is_tx: boolean;
  resource: string;
  payload: string;
}

export interface WireTraceResponse {
  count: number;
  entries: WireTraceEntry[];
}

export interface AuditEntry {
  timestamp_ms: number;
  actor: string;
  action: string;
  allowed: boolean;
  detail: string;
}

export interface AuditResponse {
  count: number;
  entries: AuditEntry[];
}

export interface ExportRunResponse {
  ok: boolean;
  run_id: number;
  output_dir: string;
  files: string[];
}

// ---------------------------------------------------------------------------
// Engineering math & formatting helpers
// ---------------------------------------------------------------------------

export function fmtFreq(hz: number, digits = 3): string {
  if (!Number.isFinite(hz)) return '—';
  const a = Math.abs(hz);
  if (a >= 1e9) return `${(hz / 1e9).toFixed(digits)} GHz`;
  if (a >= 1e6) return `${(hz / 1e6).toFixed(digits)} MHz`;
  if (a >= 1e3) return `${(hz / 1e3).toFixed(digits)} kHz`;
  return `${hz.toFixed(1)} Hz`;
}

export function fmtDurationMs(ms: number): string {
  if (!Number.isFinite(ms)) return '—';
  if (ms >= 1000) return `${(ms / 1000).toFixed(2)} s`;
  return `${ms.toFixed(0)} ms`;
}

export function fmtNum(v: number, digits = 2, signed = false): string {
  if (!Number.isFinite(v)) return '—';
  const s = v.toFixed(digits);
  return signed && v > 0 ? `+${s}` : s;
}

export function fmtLimits(minVal: number | null, maxVal: number | null, unit: string): string {
  const u = unit ? ` ${unit}` : '';
  if (minVal !== null && maxVal !== null) {
    return `${minVal} .. ${maxVal}${u}`;
  }
  if (minVal !== null) {
    return `≥ ${minVal}${u}`;
  }
  if (maxVal !== null) {
    return `≤ ${maxVal}${u}`;
  }
  return 'Info';
}

export function fmtTimestamp(ms: number): string {
  if (!ms || !Number.isFinite(ms)) return '—';
  const d = new Date(ms);
  const hh = String(d.getHours()).padStart(2, '0');
  const mm = String(d.getMinutes()).padStart(2, '0');
  const ss = String(d.getSeconds()).padStart(2, '0');
  const mmm = String(d.getMilliseconds()).padStart(3, '0');
  return `${hh}:${mm}:${ss}.${mmm}`;
}

export function complexMag(c: ComplexVal | undefined): number {
  if (!c) return 0;
  return Math.hypot(c.re, c.im);
}

export function complexDb(c: ComplexVal | undefined): number {
  const m = complexMag(c);
  if (m <= 1e-15) return -140;
  return 20 * Math.log10(m);
}

export function complexDeg(c: ComplexVal | undefined): number {
  if (!c) return 0;
  return (Math.atan2(c.im, c.re) * 180) / Math.PI;
}

export function gammaToZ(g: ComplexVal, z0 = 50): ComplexVal {
  // Z = Z0 * (1 + g) / (1 - g)
  const nr = 1 + g.re;
  const ni = g.im;
  const dr = 1 - g.re;
  const di = -g.im;
  const denom = dr * dr + di * di;
  if (denom < 1e-12) return { re: 1e6, im: 0 };
  return {
    re: (z0 * (nr * dr + ni * di)) / denom,
    im: (z0 * (ni * dr - nr * di)) / denom,
  };
}

export function fmtImpedance(z: ComplexVal): string {
  const sign = z.im >= 0 ? '+' : '-';
  return `${z.re.toFixed(1)} ${sign} j${Math.abs(z.im).toFixed(1)} Ω`;
}

export function fmtGammaPolar(g: ComplexVal): string {
  const mag = complexMag(g);
  const deg = complexDeg(g);
  return `${mag.toFixed(3)} ∠ ${deg >= 0 ? '+' : ''}${deg.toFixed(1)}°`;
}
