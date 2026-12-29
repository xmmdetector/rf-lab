import React, { useCallback, useEffect, useRef, useState } from 'react';
import {
  api,
  ApiError,
  initTokenFromUrl,
  setStoredToken,
  subscribeStudioEvents,
} from './api/client';
import { BenchView } from './components/BenchView';
import {
  DriverCatalogView,
  SecurityAndLogsView,
} from './components/CatalogAndSecurityViews';
import {
  BiasSafetyView,
  CalibrationView,
  ChronographView,
} from './components/ChronoCalBiasViews';
import { RunsView } from './components/RunsView';
import { SweepBuilderView } from './components/SweepBuilderView';
import {
  fmtNum,
  type LogEventData,
  type NavTab,
  type PresetPlanInfo,
  type ProgressEventData,
  type RunRecord,
  type RunSummary,
  type StudioState,
  type SweepPlan,
  type TelemetryEventData,
  type ThemeMode,
} from './types/rflab';

const THEME_STORAGE_KEY = 'rflab_theme';

function loadInitialTheme(): ThemeMode {
  try {
    const saved = localStorage.getItem(THEME_STORAGE_KEY);
    if (saved === 'light' || saved === 'dark') return saved;
  } catch {
    // ignore
  }
  return 'dark'; // Neutral Zinc Dark default
}

interface Notice {
  text: string;
  tone: 'pass' | 'warn' | 'fail';
}

export const App: React.FC = () => {
  const [theme, setTheme] = useState<ThemeMode>(loadInitialTheme);
  const [activeTab, setActiveTab] = useState<NavTab>('runs');
  const [focusSmartConnect, setFocusSmartConnect] = useState(false);

  // Auth & live connectivity
  const [token, setToken] = useState<string>(() => initTokenFromUrl());
  const [tokenInput, setTokenInput] = useState<string>('');
  const [authChecked, setAuthChecked] = useState<boolean>(false);
  const [authEnabled, setAuthEnabled] = useState<boolean>(true);
  const [tokenVerified, setTokenVerified] = useState<boolean>(false);
  const [authRequired, setAuthRequired] = useState<boolean>(false);
  const [serverUnreachable, setServerUnreachable] = useState<boolean>(false);
  const [serverError, setServerError] = useState<string | null>(null);
  const [sseConnected, setSseConnected] = useState<boolean>(false);

  // Live server state & runs
  const [studioState, setStudioState] = useState<StudioState | null>(null);
  const [presets, setPresets] = useState<PresetPlanInfo[]>([]);
  const [runsList, setRunsList] = useState<RunSummary[]>([]);
  const [selectedRunId, setSelectedRunId] = useState<number>(0);
  const [selectedRun, setSelectedRun] = useState<RunRecord | null>(null);
  const [loadingRun, setLoadingRun] = useState<boolean>(false);

  // Real-time SSE progress, telemetry & logs
  const [progress, setProgress] = useState<ProgressEventData | null>(null);
  const [telemetry, setTelemetry] = useState<TelemetryEventData | null>(null);
  const [liveLogs, setLiveLogs] = useState<LogEventData[]>([]);

  // Inline feedback & busy states
  const [notice, setNotice] = useState<Notice | null>(null);
  const [busyAction, setBusyAction] = useState<boolean>(false);

  const selectedRunIdRef = useRef<number>(0);
  selectedRunIdRef.current = selectedRunId;
  const loadRunSeqRef = useRef<number>(0);

  const notify = useCallback((text: string, tone: 'pass' | 'warn' | 'fail' = 'pass') => {
    setNotice({ text, tone });
  }, []);

  // Sync theme to document root & localStorage
  useEffect(() => {
    document.documentElement.setAttribute('data-mode', theme);
    try {
      localStorage.setItem(THEME_STORAGE_KEY, theme);
    } catch {
      // ignore
    }
  }, [theme]);

  const loadRunById = useCallback(async (runId: number) => {
    const seq = ++loadRunSeqRef.current;
    if (runId <= 0) {
      setSelectedRun(null);
      setLoadingRun(false);
      return;
    }
    setLoadingRun(true);
    try {
      const rec = await api.getRun(runId);
      if (seq !== loadRunSeqRef.current) return; // Discard stale out-of-order response.
      setSelectedRun(rec);
    } catch (err) {
      if (seq !== loadRunSeqRef.current) return;
      if (err instanceof ApiError && err.status === 401) {
        setAuthRequired(true);
        setTokenVerified(false);
      } else if (err instanceof ApiError && err.status !== 0) {
        setServerError(`HTTP ${err.status}: ${err.message}`);
      }
    } finally {
      if (seq === loadRunSeqRef.current) {
        setLoadingRun(false);
      }
    }
  }, []);

  const refreshRuns = useCallback(
    async (preferLatest = false) => {
      try {
        const res = await api.getRuns();
        setRunsList(res.runs);
        if (res.runs.length === 0) {
          setSelectedRunId(0);
          setSelectedRun(null);
          return;
        }
        const newestId = res.runs[0].run_id;
        const targetId =
          preferLatest || selectedRunIdRef.current === 0
            ? newestId
            : res.runs.some((r) => r.run_id === selectedRunIdRef.current)
            ? selectedRunIdRef.current
            : newestId;
        setSelectedRunId(targetId);
        await loadRunById(targetId);
      } catch (err) {
        if (err instanceof ApiError && err.status === 401) {
          setAuthRequired(true);
          setTokenVerified(false);
        }
      }
    },
    [loadRunById]
  );

  const refreshPresets = useCallback(async () => {
    try {
      const res = await api.getPresets();
      setPresets(res.presets);
    } catch {
      // handled by state fetch
    }
  }, []);

  const refreshState = useCallback(async () => {
    try {
      const health = await api.getHealth();
      setServerUnreachable(false);
      setServerError(null);
      setAuthEnabled(health.auth_enabled);
      setAuthChecked(true);
      if (health.auth_enabled && !token) {
        setAuthRequired(true);
        setTokenVerified(false);
        return;
      }
      const st = await api.getState();
      setAuthRequired(false);
      setTokenVerified(true);
      setStudioState(st);
      if (st.latest_progress) setProgress(st.latest_progress);
      if (st.latest_telemetry) setTelemetry(st.latest_telemetry);
    } catch (err) {
      if (err instanceof ApiError) {
        if (err.status === 401) {
          setAuthChecked(true);
          setAuthRequired(true);
          setTokenVerified(false);
          setServerUnreachable(false);
          setServerError(null);
          return;
        }
        if (err.status === 0) {
          setServerUnreachable(true);
          setServerError(null);
          return;
        }
        setServerUnreachable(false);
        setServerError(`Server returned HTTP ${err.status}: ${err.message}`);
        return;
      }
      setServerUnreachable(true);
    }
  }, [token]);

  // Initial load + reload on token change
  useEffect(() => {
    let active = true;
    setAuthChecked(false);
    setTokenVerified(false);
    (async () => {
      try {
        const health = await api.getHealth();
        if (!active) return;
        setServerUnreachable(false);
        setServerError(null);
        setAuthEnabled(health.auth_enabled);
        setAuthChecked(true);
        if (health.auth_enabled && !token) {
          setAuthRequired(true);
          setTokenVerified(false);
          return;
        }
        const [st, pr] = await Promise.all([api.getState(), api.getPresets()]);
        if (!active) return;
        setAuthRequired(false);
        setTokenVerified(true);
        setStudioState(st);
        setPresets(pr.presets);
        if (st.latest_progress) setProgress(st.latest_progress);
        if (st.latest_telemetry) setTelemetry(st.latest_telemetry);
        await refreshRuns(true);
      } catch (err) {
        if (!active) return;
        if (err instanceof ApiError) {
          if (err.status === 401) {
            setAuthChecked(true);
            setAuthRequired(true);
            setTokenVerified(false);
            setServerUnreachable(false);
            setServerError(null);
          } else if (err.status === 0) {
            setServerUnreachable(true);
            setServerError(null);
          } else {
            setServerUnreachable(false);
            setServerError(`Server returned HTTP ${err.status}: ${err.message}`);
          }
        } else {
          setServerUnreachable(true);
        }
      }
    })();
    return () => {
      active = false;
    };
  }, [token, refreshRuns]);

  // Live SSE Event Stream subscription (gated on verified boot to avoid spurious 401s)
  useEffect(() => {
    const canStream =
      authChecked && (!authEnabled || tokenVerified) && !authRequired && !serverUnreachable;
    if (!canStream) {
      setSseConnected(false);
      return;
    }
    const unsub = subscribeStudioEvents(token, {
      onOpen: () => {
        setSseConnected(true);
        setServerUnreachable(false);
        setServerError(null);
      },
      onError: (status) => {
        setSseConnected(false);
        if (status === 0) {
          setServerUnreachable(true);
        }
      },
      onAuthError: (status) => {
        setSseConnected(false);
        if (status === 401) {
          setTokenVerified(false);
          setAuthRequired(true);
        } else {
          setServerError(`SSE authorization error (HTTP ${status})`);
        }
      },
      onState: (st) => {
        setStudioState(st);
        setAuthRequired(false);
        setTokenVerified(true);
        setServerUnreachable(false);
        setServerError(null);
        if (st.latest_progress) setProgress(st.latest_progress);
        if (st.latest_telemetry) setTelemetry(st.latest_telemetry);
        if (st.event_reason === 'sweep_completed') {
          void refreshRuns(true);
          notify(`Sweep completed — Run #${st.latest_run_id} ready.`, 'pass');
        } else if (st.event_reason === 'sweep_failed') {
          notify(`Sweep failed: ${st.last_sweep_error || 'See logs'}`, 'fail');
        } else if (st.event_reason === 'aborted') {
          notify(`EMERGENCY ABORT: ${st.abort_reason || 'RF OFF & Safe Pinch-Off'}`, 'fail');
        }
      },
      onProgress: (p) => setProgress(p),
      onTelemetry: (t) => setTelemetry(t),
      onLog: (lg) =>
        setLiveLogs((prev) => [lg, ...prev].slice(0, 120)),
    });
    return () => {
      unsub();
      setSseConnected(false);
    };
  }, [token, authChecked, authEnabled, tokenVerified, authRequired, serverUnreachable, refreshRuns, notify]);

  // Global F12 Emergency Abort hotkey
  const triggerEmergencyAbort = useCallback(async () => {
    try {
      await api.triggerAbort('Operator emergency abort [F12]');
      notify('EMERGENCY ABORT SENT: RF OFF + Safe Pinch-Off Sequence initiated.', 'fail');
      await refreshState();
    } catch (err) {
      notify(err instanceof Error ? err.message : 'Abort command failed', 'fail');
    }
  }, [notify, refreshState]);

  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === 'F12') {
        if (e.repeat) return;
        e.preventDefault();
        void triggerEmergencyAbort();
      }
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, [triggerEmergencyAbort]);

  const handleResetAbort = async () => {
    try {
      await api.resetAbort();
      notify('Abort latch cleared. Bench ready.', 'pass');
      await refreshState();
    } catch (err) {
      notify(err instanceof Error ? err.message : 'Reset abort failed', 'fail');
    }
  };

  // Zero-friction 1-click Virtual Sandbox + Full GaN PA Pro Suite
  const handleLaunchSandboxAndSuite = async () => {
    setBusyAction(true);
    try {
      notify('Starting 14-instrument virtual sandbox with ground-truth Scalar + SOLT cal...', 'warn');
      await api.startSandbox(false);
      await api.runSweepPreset('full_gan_pa_pro', undefined, false);
      notify('Full GaN PA Pro Suite running — streaming live telemetry...', 'pass');
      await refreshState();
    } catch (err) {
      notify(err instanceof Error ? err.message : 'Failed to start sandbox & suite', 'fail');
    } finally {
      setBusyAction(false);
    }
  };

  const handleRerunCurrent = async () => {
    setBusyAction(true);
    try {
      const matchingPreset = presets.find((p) => p.name === selectedRun?.plan_name);
      const presetId = matchingPreset?.id ?? 'full_gan_pa_pro';
      await api.runSweepPreset(presetId, selectedRun?.dut_serial, false);
      notify(`Started re-run (${presetId}) on ${selectedRun?.dut_serial || 'default DUT'}.`, 'pass');
    } catch (err) {
      notify(err instanceof Error ? err.message : 'Re-run failed', 'fail');
    } finally {
      setBusyAction(false);
    }
  };

  const handleExportCurrentRun = async () => {
    if (!selectedRun) return;
    setBusyAction(true);
    try {
      const res = await api.exportRun(selectedRun.run_id);
      notify(`Exported ${res.files.length} file(s) to ${res.output_dir}`, 'pass');
    } catch (err) {
      notify(err instanceof Error ? err.message : 'Export failed', 'fail');
    } finally {
      setBusyAction(false);
    }
  };

  const handleRunCustomPlan = async (plan: SweepPlan) => {
    try {
      await api.runSweepPlan(plan, false);
      notify(`Running sweep plan '${plan.name}' for ${plan.dut_serial}...`, 'pass');
    } catch (err) {
      notify(err instanceof Error ? err.message : 'Sweep plan execution failed', 'fail');
    }
  };

  const handleApplyToken = (e: React.FormEvent) => {
    e.preventDefault();
    const cleaned = tokenInput.trim();
    if (!cleaned) return;
    setStoredToken(cleaned);
    setToken(cleaned);
    setTokenInput('');
    setAuthRequired(false);
  };

  // Sidebar live bias snippet
  const drainBias = studioState?.live_bias.find((b) => b.channel === 2);
  const gateBias = studioState?.live_bias.find((b) => b.channel === 1);

  const navTitleMap: Record<NavTab, string> = {
    runs: 'Runs & Measurements',
    plans: 'Sweep Plans',
    bench: 'Bench & Hardware',
    chronograph: 'Chronograph Timing',
    calibration: 'Calibration',
    bias: 'Bias & Safety',
    catalog: 'Driver Catalog',
    security: 'AI / MCP, Security & Logs',
  };

  const runBadge = (() => {
    if (studioState?.sweep_running) return { cls: 'tag tag-warn', label: 'RUNNING' };
    if (!selectedRun) return null;
    if (selectedRun.aborted) return { cls: 'tag tag-fail', label: 'ABORTED' };
    return selectedRun.overall_pass
      ? { cls: 'tag tag-pass', label: 'PASS' }
      : { cls: 'tag tag-fail', label: 'FAIL' };
  })();

  return (
    <div className="layout">
      {/* Left 224px TofuPilot Engineering Sidebar */}
      <aside className="nav">
        <div className="org">
          <div className="org-name">
            <span className="org-mark">RF</span> RF Lab Station
          </div>
          <span
            className={`status-dot ${
              serverUnreachable ? 'err' : sseConnected ? 'ok' : 'warn'
            }`}
            title={
              serverUnreachable
                ? 'Server unreachable'
                : sseConnected
                ? 'Live SSE connected'
                : 'Connecting SSE'
            }
          />
        </div>

        <div className="nav-sec">
          <div className="nav-lbl">Test Execution</div>
          <button
            type="button"
            className={`nav-a ${activeTab === 'runs' ? 'active' : ''}`}
            onClick={() => setActiveTab('runs')}
          >
            <span>Runs &amp; Measurements</span>
            <span className="nav-cnt">{studioState?.run_count ?? runsList.length}</span>
          </button>
          <button
            type="button"
            className={`nav-a ${activeTab === 'plans' ? 'active' : ''}`}
            onClick={() => setActiveTab('plans')}
          >
            <span>Sweep Plans</span>
            <span className="nav-cnt">{presets.length || '—'}</span>
          </button>
          <button
            type="button"
            className={`nav-a ${activeTab === 'chronograph' ? 'active' : ''}`}
            onClick={() => setActiveTab('chronograph')}
          >
            <span>Chronograph Timing</span>
            <span className="nav-cnt">µs</span>
          </button>
        </div>

        <div className="nav-sec">
          <div className="nav-lbl">Bench &amp; Traceability</div>
          <button
            type="button"
            className={`nav-a ${activeTab === 'bench' ? 'active' : ''}`}
            onClick={() => {
              setFocusSmartConnect(false);
              setActiveTab('bench');
            }}
          >
            <span>Bench &amp; Hardware</span>
            <span className="nav-cnt">
              {studioState ? `${studioState.roles_connected}/${studioState.roles_total}` : '0/14'}
            </span>
          </button>
          <button
            type="button"
            className={`nav-a ${activeTab === 'calibration' ? 'active' : ''}`}
            onClick={() => setActiveTab('calibration')}
          >
            <span>Calibration</span>
            <span className="nav-cnt">
              {studioState?.vna_cal.calibrated ? 'SOLT' : 'Raw'}
            </span>
          </button>
          <button
            type="button"
            className={`nav-a ${activeTab === 'bias' ? 'active' : ''}`}
            onClick={() => setActiveTab('bias')}
          >
            <span>Bias &amp; Safety</span>
            <span className="nav-cnt">
              {studioState?.aborted ? 'TRIP' : 'SAFE'}
            </span>
          </button>
          <button
            type="button"
            className={`nav-a ${activeTab === 'catalog' ? 'active' : ''}`}
            onClick={() => setActiveTab('catalog')}
          >
            <span>Driver Catalog</span>
            <span className="nav-cnt">{studioState?.profiles_loaded ?? '—'}</span>
          </button>
          <button
            type="button"
            className={`nav-a ${activeTab === 'security' ? 'active' : ''}`}
            onClick={() => setActiveTab('security')}
          >
            <span>AI / MCP &amp; Logs</span>
            <span className="nav-cnt">
              {studioState?.security.mcp_armed_for_rf ? 'ARM' : 'RO'}
            </span>
          </button>
        </div>

        {/* Live Compact Bench Telemetry Card */}
        <div className="bench-box">
          <div className="bench-box-hdr">
            <span>{studioState?.sandbox_running ? 'Virtual RF Bench' : 'Bench Status'}</span>
            <span className="mono muted">
              {studioState ? `${studioState.roles_connected}/${studioState.roles_total}` : '—'}
            </span>
          </div>
          <div className="bench-row">
            <span className="muted">Link</span>
            <span style={{ color: sseConnected ? 'var(--pass-fg)' : 'var(--warn-fg)' }}>
              {serverUnreachable ? 'OFFLINE' : sseConnected ? 'SSE LIVE' : 'HTTP'}
            </span>
          </div>
          <div className="bench-row">
            <span className="muted">Drain</span>
            <span>
              {drainBias
                ? `${fmtNum(drainBias.voltage_v, 1)}V · ${fmtNum(drainBias.current_a, 2)}A`
                : telemetry
                ? `${fmtNum(telemetry.vds_v, 1)}V · ${fmtNum(telemetry.ids_a, 2)}A`
                : '—'}
            </span>
          </div>
          <div className="bench-row">
            <span className="muted">Gate</span>
            <span>
              {gateBias ? `${fmtNum(gateBias.voltage_v, 2)}V` : telemetry ? `${fmtNum(telemetry.vgs_v, 2)}V` : '—'}
            </span>
          </div>
          <div className="bench-row">
            <span className="muted">Cal</span>
            <span>
              {studioState?.vna_cal.calibrated && studioState?.scalar_cal.valid_1_to_6ghz
                ? 'SOLT + S2P'
                : studioState?.vna_cal.calibrated
                ? 'SOLT Only'
                : studioState?.scalar_cal.pin_loaded
                ? 'Scalar S2P'
                : 'None'}
            </span>
          </div>
        </div>
      </aside>

      {/* Main Content Area */}
      <div className="content">
        {/* Top 48px Breadcrumb Header */}
        <header className="header">
          <div className="crumbs">
            <span>RF Lab</span>
            <span>/</span>
            {activeTab === 'runs' && selectedRun ? (
              <>
                <span>{selectedRun.dut_serial}</span>
                <span>/</span>
                <strong>Run #{selectedRun.run_id}</strong>
                {runBadge && (
                  <span className={runBadge.cls} style={{ marginLeft: 4 }}>
                    {runBadge.label}
                  </span>
                )}
              </>
            ) : (
              <>
                <strong>{navTitleMap[activeTab]}</strong>
                {studioState?.sweep_running && (
                  <span className="tag tag-warn" style={{ marginLeft: 4 }}>
                    RUNNING
                  </span>
                )}
              </>
            )}
          </div>

          <div className="header-actions">
            {activeTab === 'runs' && runsList.length > 0 && (
              <select
                className="select mono"
                style={{ maxWidth: 210, fontSize: 11.5 }}
                value={selectedRunId}
                aria-label="Select measurement run"
                onChange={(e) => {
                  const id = Number(e.target.value);
                  setSelectedRunId(id);
                  void loadRunById(id);
                }}
              >
                {runsList.map((r) => (
                  <option key={r.run_id} value={r.run_id}>
                    Run #{r.run_id} · {r.dut_serial} ({r.aborted ? 'ABORTED' : r.overall_pass ? 'PASS' : 'FAIL'})
                  </option>
                ))}
              </select>
            )}

            <button
              type="button"
              className="btn"
              onClick={() => setTheme((t) => (t === 'dark' ? 'light' : 'dark'))}
              title="Toggle Zinc Dark / Crisp Light theme"
            >
              {theme === 'dark' ? 'Crisp Light' : 'Zinc Dark'}
            </button>

            {activeTab === 'runs' && selectedRun && (
              <>
                <button
                  type="button"
                  className="btn"
                  disabled={busyAction}
                  onClick={() => void handleExportCurrentRun()}
                >
                  Export Bundle
                </button>
                <button
                  type="button"
                  className="btn btn-solid"
                  disabled={busyAction || Boolean(studioState?.sweep_running)}
                  onClick={() => void handleRerunCurrent()}
                >
                  Re-Run
                </button>
              </>
            )}

            <button
              type="button"
              className="btn btn-danger"
              onClick={() => void triggerEmergencyAbort()}
              title="Emergency Abort (Global shortcut: F12)"
            >
              ABORT [F12]
            </button>
          </div>
        </header>

        {/* Auth / Unreachable Inline Fallback Banner (never blank white screen) */}
        {(authRequired || serverUnreachable) && (
          <div className={`banner ${serverUnreachable ? 'banner-warn' : 'banner-fail'}`}>
            <div style={{ display: 'flex', flexDirection: 'column', gap: 2 }}>
              <strong>
                {serverUnreachable
                  ? 'RF Lab C++ Server Unreachable'
                  : 'Session Bearer Token Required'}
              </strong>
              <span>
                {serverUnreachable
                  ? 'Start rflab-server.exe on 127.0.0.1:8765 and click Retry, or verify your local server port.'
                  : 'Paste the 64-character CSPRNG session token printed by rflab-server.exe (or open the URL with ?token=<hex>).'}
              </span>
            </div>
            {serverUnreachable ? (
              <button type="button" className="btn btn-sm" onClick={() => void refreshState()}>
                Retry Connection
              </button>
            ) : (
              <form className="row-inline" onSubmit={handleApplyToken}>
                <input
                  type="password"
                  className="input mono"
                  style={{ width: 260 }}
                  placeholder="Paste session token..."
                  value={tokenInput}
                  onChange={(e) => setTokenInput(e.target.value)}
                />
                <button type="submit" className="btn btn-solid btn-sm">
                  Connect
                </button>
              </form>
            )}
          </div>
        )}

        {/* Server HTTP Error Banner (distinct from unreachable/offline) */}
        {serverError && !authRequired && !serverUnreachable && (
          <div className="banner banner-fail">
            <div style={{ display: 'flex', flexDirection: 'column', gap: 2 }}>
              <strong>Server Request Error</strong>
              <span className="mono">{serverError}</span>
            </div>
            <button
              type="button"
              className="btn btn-sm"
              onClick={() => {
                setServerError(null);
                void refreshState();
              }}
            >
              Retry
            </button>
          </div>
        )}

        {/* Active Emergency Abort Banner */}
        {studioState?.aborted && (
          <div className="banner banner-fail">
            <span className="mono">
              EMERGENCY ABORT LATCHED: {studioState.abort_reason || 'RF Disabled & Bias Safely Powered Down'}
            </span>
            <button type="button" className="btn btn-sm" onClick={() => void handleResetAbort()}>
              Reset Abort Latch
            </button>
          </div>
        )}

        {/* Live Sweep Progress Bar Banner */}
        {studioState?.sweep_running && (
          <div className="progress-strip">
            <div className="progress-row">
              <span style={{ fontWeight: 600 }}>
                Executing: {studioState.active_plan_name || 'Sweep Plan'}{' '}
                {progress ? `— ${progress.step_name}` : ''}
              </span>
              <span className="mono muted">
                {progress ? `${progress.percent.toFixed(0)}% · ${progress.detail}` : 'Initializing...'}
              </span>
            </div>
            <div className="progress-track">
              <div
                className="progress-fill"
                style={{ width: `${Math.max(4, Math.min(100, progress?.percent ?? 10))}%` }}
              />
            </div>
          </div>
        )}

        {/* Transient Inline Status Notice */}
        {notice && (
          <div className={`banner banner-${notice.tone}`}>
            <span className="mono">{notice.text}</span>
            <button
              type="button"
              className="btn btn-sm"
              onClick={() => setNotice(null)}
            >
              Dismiss
            </button>
          </div>
        )}

        {/* Active View Body */}
        {activeTab === 'runs' && (
          <RunsView
            state={studioState}
            run={selectedRun}
            loadingRun={loadingRun}
            busyAction={busyAction}
            theme={theme}
            onLaunchSandboxAndSuite={() => void handleLaunchSandboxAndSuite()}
            onGoSmartConnect={() => {
              setFocusSmartConnect(true);
              setActiveTab('bench');
            }}
          />
        )}

        {activeTab === 'plans' && (
          <SweepBuilderView
            state={studioState}
            presets={presets}
            progress={progress}
            telemetry={telemetry}
            logs={liveLogs}
            onRunPlan={handleRunCustomPlan}
            onRefreshPresets={refreshPresets}
            onInspectLatestRun={() => setActiveTab('runs')}
          />
        )}

        {activeTab === 'bench' && (
          <BenchView
            state={studioState}
            focusSmartConnect={focusSmartConnect}
            onRefreshState={refreshState}
            onNotify={notify}
          />
        )}

        {activeTab === 'chronograph' && (
          <ChronographView theme={theme} onNotify={notify} />
        )}

        {activeTab === 'calibration' && (
          <CalibrationView
            state={studioState}
            onRefreshState={refreshState}
            onNotify={notify}
          />
        )}

        {activeTab === 'bias' && (
          <BiasSafetyView
            state={studioState}
            onRefreshState={refreshState}
            onNotify={notify}
          />
        )}

        {activeTab === 'catalog' && <DriverCatalogView onNotify={notify} />}

        {activeTab === 'security' && (
          <SecurityAndLogsView
            state={studioState}
            onRefreshState={refreshState}
            onNotify={notify}
          />
        )}
      </div>
    </div>
  );
};

export default App;
