import React, { useMemo, useRef, useState } from 'react';
import { api } from '../api/client';
import {
  ALL_ROLES,
  fmtFreq,
  fmtNum,
  type DiscoverResponse,
  type ReadinessStatus,
  type RoleAssignment,
  type RoleName,
  type ScanReport,
  type SmartConnectResponse,
  type StudioState,
} from '../types/rflab';

interface BenchViewProps {
  state: StudioState | null;
  focusSmartConnect?: boolean;
  onRefreshState: () => Promise<void>;
  onNotify: (msg: string, tone?: 'pass' | 'warn' | 'fail') => void;
}

function readinessTagClass(status: ReadinessStatus): string {
  if (status === 'Available') return 'tag tag-pass';
  if (status === 'NeedsCalibration') return 'tag tag-warn';
  return 'tag tag-fail';
}

export const BenchView: React.FC<BenchViewProps> = ({
  state,
  focusSmartConnect,
  onRefreshState,
  onNotify,
}) => {
  const inputRef = useRef<HTMLInputElement | null>(null);
  const [address, setAddress] = useState('');
  const [role, setRole] = useState<string>('auto');
  const [profileOverride, setProfileOverride] = useState('');
  const [busy, setBusy] = useState<string | null>(null);
  const [lastConnect, setLastConnect] = useState<SmartConnectResponse | null>(null);
  const [discovered, setDiscovered] = useState<DiscoverResponse | null>(null);
  const [scanReport, setScanReport] = useState<ScanReport | null>(null);

  React.useEffect(() => {
    if (focusSmartConnect) {
      inputRef.current?.focus();
    }
  }, [focusSmartConnect]);

  const assignmentMap = useMemo(() => {
    const map = new Map<RoleName, RoleAssignment>();
    for (const a of state?.assignments ?? []) {
      map.set(a.role, a);
    }
    return map;
  }, [state?.assignments]);

  const activeScan = scanReport ?? state?.latest_scan ?? null;

  const handleSandboxToggle = async () => {
    setBusy('sandbox');
    try {
      if (state?.sandbox_running) {
        await api.stopSandbox();
        onNotify('Virtual 14-instrument sandbox stopped.', 'warn');
      } else {
        const res = await api.startSandbox(false);
        setScanReport(res.scan);
        onNotify(
          `Sandbox ready: assigned ${res.assigned_count}/14 roles with ground-truth Scalar + 12-Term SOLT calibration.`,
          'pass'
        );
      }
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Sandbox command failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleDiscover = async () => {
    setBusy('discover');
    try {
      const res = await api.discoverBench([], 450);
      setDiscovered(res);
      onNotify(
        `Discovered ${res.count} reachable instrument(s). VISA: ${res.visa_available ? res.visa_dll : 'TCP-only'}.`,
        'pass'
      );
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Discovery failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleSmartConnect = async (overrideAddr?: string) => {
    const target = (overrideAddr ?? address).trim();
    if (!target) {
      onNotify('Enter an IP address, host:port, or VISA resource string.', 'warn');
      return;
    }
    setBusy('connect');
    try {
      const res = await api.smartConnect({
        address: target,
        role,
        profile_id: profileOverride.trim(),
      });
      setLastConnect(res);
      onNotify(
        `Attached ${res.role} ← ${res.profile_id} @ ${res.resolved_address}`,
        'pass'
      );
      await onRefreshState();
      const sc = await api.runScan();
      setScanReport(sc);
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Smart connect failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleClearRole = async (r: RoleName) => {
    setBusy(`clear:${r}`);
    try {
      await api.clearRole(r);
      onNotify(`Disconnected role ${r}.`, 'warn');
      await onRefreshState();
      const sc = await api.runScan();
      setScanReport(sc);
    } catch (err) {
      onNotify(err instanceof Error ? err.message : `Failed to clear ${r}`, 'fail');
    } finally {
      setBusy(null);
    }
  };

  const handleScan = async () => {
    setBusy('scan');
    try {
      const res = await api.runScan();
      setScanReport(res);
      const avail = res.measurements.filter((m) => m.status === 'Available').length;
      onNotify(
        `Capability scan complete: ${avail}/${res.measurements.length} workflows ready.`,
        'pass'
      );
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Scan failed', 'fail');
    } finally {
      setBusy(null);
    }
  };

  return (
    <div className="page-scroll">
      {/* Top Action & Smart Connect Bar */}
      <div className="panel">
        <div className="panel-hdr">
          <span>Zero-Friction Hardware Attach &amp; Virtual Bench Control</span>
          <div className="row-inline">
            <button
              type="button"
              className={`btn btn-sm ${state?.sandbox_running ? 'btn-danger' : 'btn-solid'}`}
              disabled={busy !== null}
              onClick={() => void handleSandboxToggle()}
            >
              {busy === 'sandbox'
                ? 'Working...'
                : state?.sandbox_running
                ? 'Stop Sandbox'
                : 'Start 14-Instrument Sandbox'}
            </button>
            <button
              type="button"
              className="btn btn-sm"
              disabled={busy !== null}
              onClick={() => void handleDiscover()}
            >
              {busy === 'discover' ? 'Scanning...' : 'Auto-Discover VISA & TCP'}
            </button>
            <button
              type="button"
              className="btn btn-sm"
              disabled={busy !== null}
              onClick={() => void handleScan()}
            >
              {busy === 'scan' ? 'Checking...' : 'Run Capability Scan'}
            </button>
          </div>
        </div>
        <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
          <form
            className="row-inline"
            onSubmit={(e) => {
              e.preventDefault();
              void handleSmartConnect();
            }}
          >
            <input
              ref={inputRef}
              className="input mono"
              style={{ flex: '1 1 280px' }}
              placeholder="192.168.1.50  or  127.0.0.1:5025  or  TCPIP0::192.168.1.50::hislip0::INSTR"
              value={address}
              onChange={(e) => setAddress(e.target.value)}
            />
            <select
              className="select mono"
              value={role}
              onChange={(e) => setRole(e.target.value)}
              aria-label="Target instrument role"
            >
              <option value="auto">Auto Role (from *IDN?)</option>
              {ALL_ROLES.map((r) => (
                <option key={r} value={r}>
                  {r}
                </option>
              ))}
            </select>
            <input
              className="input mono"
              style={{ width: 190 }}
              placeholder="Profile ID (optional)"
              value={profileOverride}
              onChange={(e) => setProfileOverride(e.target.value)}
            />
            <button
              type="submit"
              className="btn btn-solid"
              disabled={busy !== null}
            >
              {busy === 'connect' ? 'Probing...' : 'Smart Connect'}
            </button>
          </form>

          <div className="mono muted" style={{ fontSize: 11.5 }}>
            Bare IP auto-probe sequence: HiSLIP (hislip0) → Raw SCPI Socket (5025) → VXI-11 VISA INSTR → *IDN? profile match.
          </div>

          {lastConnect && (
            <div className="kv-list">
              <div className="kv-row">
                <span className="sec">Last Smart Connect</span>
                <span className="mono">
                  {lastConnect.role} ← {lastConnect.profile_id} ({lastConnect.match_source})
                </span>
              </div>
              <div className="kv-row">
                <span className="sec">Resolved Address / *IDN?</span>
                <span className="mono">
                  {lastConnect.resolved_address} · {lastConnect.idn}
                </span>
              </div>
            </div>
          )}
        </div>
      </div>

      {/* Auto-Discovered Resources (when scanned) */}
      {discovered && (
        <div className="panel">
          <div className="panel-hdr">
            <span>
              Discovered Resources ({discovered.count}) · VISA:{' '}
              {discovered.visa_available ? discovered.visa_dll : 'Not loaded (TCP/HiSLIP ready)'}
            </span>
          </div>
          <div style={{ overflowX: 'auto' }}>
            <table className="spec-table">
              <thead>
                <tr>
                  <th>Address</th>
                  <th>Transport</th>
                  <th>*IDN?</th>
                  <th>Reachable</th>
                  <th>Action</th>
                </tr>
              </thead>
              <tbody>
                {discovered.resources.map((r) => (
                  <tr key={r.address}>
                    <td className="mono">{r.address}</td>
                    <td className="mono muted">{r.kind}</td>
                    <td className="mono">{r.idn || '—'}</td>
                    <td>
                      <span className={`tag ${r.reachable ? 'tag-pass' : 'tag-fail'}`}>
                        {r.reachable ? 'ONLINE' : 'OFFLINE'}
                      </span>
                    </td>
                    <td>
                      <button
                        type="button"
                        className="btn btn-sm"
                        disabled={!r.reachable || busy !== null}
                        onClick={() => void handleSmartConnect(r.address)}
                      >
                        Smart Attach
                      </button>
                    </td>
                  </tr>
                ))}
                {discovered.resources.length === 0 && (
                  <tr>
                    <td colSpan={5} className="muted" style={{ textAlign: 'center', padding: 14 }}>
                      No instruments responded. Start the Virtual Sandbox or type an IP above.
                    </td>
                  </tr>
                )}
              </tbody>
            </table>
          </div>
        </div>
      )}

      {/* 14-Role Bench Table */}
      <div className="panel">
        <div className="panel-hdr">
          <span>
            14-Role RF Bench Topology ({state?.roles_connected ?? 0} / {state?.roles_total ?? 14}{' '}
            Assigned)
          </span>
          <span className="mono muted">
            {state?.sandbox_running ? 'Virtual Sandbox Active (127.0.0.1)' : 'Hardware / Manual Bench'}
          </span>
        </div>
        <div style={{ overflowX: 'auto' }}>
          <table className="spec-table">
            <thead>
              <tr>
                <th>Role</th>
                <th>Status</th>
                <th>Profile</th>
                <th>*IDN?</th>
                <th>Address</th>
                <th>Capabilities (Freq / Power)</th>
                <th>Action</th>
              </tr>
            </thead>
            <tbody>
              {ALL_ROLES.map((r) => {
                const asgn = assignmentMap.get(r);
                const caps = asgn?.capabilities;
                const capText = caps
                  ? [
                      caps.freq_range.max_hz > 0
                        ? `${fmtFreq(caps.freq_range.min_hz, 1)}..${fmtFreq(caps.freq_range.max_hz, 1)}`
                        : null,
                      caps.power_range.max_dbm > -100 && caps.freq_range.max_hz > 0
                        ? `${fmtNum(caps.power_range.min_dbm, 0)}..${fmtNum(caps.power_range.max_dbm, 0)} dBm`
                        : null,
                      caps.max_voltage_v > 0
                        ? `${fmtNum(caps.max_voltage_v, 0)}V / ${fmtNum(caps.max_current_a, 1)}A`
                        : null,
                      caps.supports_pulse ? 'Pulse' : null,
                    ]
                      .filter(Boolean)
                      .join(' · ') || 'Configured'
                  : '—';
                return (
                  <tr key={r}>
                    <td className="mono" style={{ fontWeight: 600 }}>
                      {r}
                    </td>
                    <td>
                      <span
                        className={`tag ${
                          asgn?.connected ? 'tag-pass' : asgn ? 'tag-warn' : 'tag-neutral'
                        }`}
                      >
                        {asgn?.connected ? 'CONNECTED' : asgn ? 'ASSIGNED' : 'EMPTY'}
                      </span>
                    </td>
                    <td className="mono">{asgn?.profile_id || '—'}</td>
                    <td className="mono muted" style={{ maxWidth: 260, overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }} title={asgn?.idn || ''}>
                      {asgn?.idn || '—'}
                    </td>
                    <td className="mono muted">{asgn?.resource_address || '—'}</td>
                    <td className="mono muted">{capText}</td>
                    <td>
                      {asgn ? (
                        <button
                          type="button"
                          className="btn btn-sm"
                          disabled={busy !== null}
                          onClick={() => void handleClearRole(r)}
                        >
                          Disconnect
                        </button>
                      ) : (
                        <span className="muted">—</span>
                      )}
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      </div>

      {/* Scan Readiness Table (All 14 Measurement Workflows) */}
      <div className="panel">
        <div className="panel-hdr">
          <span>Workflow Scan Readiness (All 14 RF Measurements)</span>
          <span className="mono muted">
            {activeScan
              ? `${activeScan.measurements.filter((m) => m.status === 'Available').length} Available · ${
                  activeScan.measurements.filter((m) => m.status === 'NeedsCalibration').length
                } NeedsCal · ${
                  activeScan.measurements.filter((m) => m.status === 'Blocked').length
                } Blocked`
              : 'Click Run Capability Scan'}
          </span>
        </div>
        <div style={{ overflowX: 'auto' }}>
          <table className="spec-table">
            <thead>
              <tr>
                <th>Workflow</th>
                <th>Status</th>
                <th>Required Roles</th>
                <th>Missing Roles</th>
                <th>Diagnostics / Reasons</th>
              </tr>
            </thead>
            <tbody>
              {(activeScan?.measurements ?? []).map((entry) => (
                <tr key={entry.kind}>
                  <td>
                    <div style={{ fontWeight: 500 }}>{entry.name}</div>
                    <div className="mono muted" style={{ fontSize: 10.5 }}>
                      {entry.kind}
                    </div>
                  </td>
                  <td>
                    <span className={readinessTagClass(entry.status)}>{entry.status}</span>
                  </td>
                  <td className="mono muted">{entry.required_roles.join(', ') || '—'}</td>
                  <td className="mono" style={{ color: entry.missing_roles.length > 0 ? 'var(--fail-fg)' : 'var(--text-3)' }}>
                    {entry.missing_roles.join(', ') || 'None'}
                  </td>
                  <td className="sec">{entry.reasons.join(' · ') || 'Ready for execution'}</td>
                </tr>
              ))}
              {(!activeScan || activeScan.measurements.length === 0) && (
                <tr>
                  <td colSpan={5} className="muted" style={{ textAlign: 'center', padding: 14 }}>
                    No scan report yet. Start Sandbox or click Run Capability Scan.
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
