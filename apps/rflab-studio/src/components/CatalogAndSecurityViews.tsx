import React, { useEffect, useMemo, useState } from 'react';
import { api } from '../api/client';
import {
  ALL_ROLES,
  fmtFreq,
  fmtNum,
  fmtTimestamp,
  type AuditEntry,
  type DriverProfileItem,
  type SecurityStatus,
  type StudioState,
  type WireTraceEntry,
} from '../types/rflab';

// ---------------------------------------------------------------------------
// View 7: Driver Catalog (202+ Profiles)
// ---------------------------------------------------------------------------

interface DriverCatalogViewProps {
  onNotify: (msg: string, tone?: 'pass' | 'warn' | 'fail') => void;
}

export const DriverCatalogView: React.FC<DriverCatalogViewProps> = ({ onNotify }) => {
  const [profiles, setProfiles] = useState<DriverProfileItem[]>([]);
  const [total, setTotal] = useState(0);
  const [loading, setLoading] = useState(false);
  const [search, setSearch] = useState('');
  const [roleFilter, setRoleFilter] = useState<string>('all');

  const fetchProfiles = async () => {
    setLoading(true);
    try {
      const res = await api.getProfiles();
      setProfiles(res.profiles);
      setTotal(res.total);
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Failed to load driver profiles', 'fail');
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void fetchProfiles();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const filtered = useMemo(() => {
    const q = search.trim().toLowerCase();
    return profiles.filter((p) => {
      if (roleFilter !== 'all' && !p.supported_roles.includes(roleFilter as never)) {
        return false;
      }
      if (!q) return true;
      return (
        p.profile_id.toLowerCase().includes(q) ||
        p.manufacturer.toLowerCase().includes(q) ||
        p.model.toLowerCase().includes(q) ||
        p.dialect.toLowerCase().includes(q) ||
        p.idn_match.toLowerCase().includes(q)
      );
    });
  }, [profiles, search, roleFilter]);

  return (
    <div className="page-scroll">
      <div className="panel">
        <div className="panel-hdr">
          <span>
            Instrument Driver Catalog ({filtered.length} shown / {total} loaded)
          </span>
          <button
            type="button"
            className="btn btn-sm"
            disabled={loading}
            onClick={() => void fetchProfiles()}
          >
            {loading ? 'Loading...' : 'Refresh Catalog'}
          </button>
        </div>
        <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
          <input
            className="input"
            placeholder="Search manufacturer, model, profile_id, dialect, or *IDN? match..."
            value={search}
            onChange={(e) => setSearch(e.target.value)}
          />
          <div className="pill-bar">
            <button
              type="button"
              className={`pill-btn ${roleFilter === 'all' ? 'active' : ''}`}
              onClick={() => setRoleFilter('all')}
            >
              All Roles ({total})
            </button>
            {ALL_ROLES.map((r) => (
              <button
                key={r}
                type="button"
                className={`pill-btn ${roleFilter === r ? 'active' : ''}`}
                onClick={() => setRoleFilter(r)}
              >
                {r}
              </button>
            ))}
          </div>
        </div>
      </div>

      <div className="table-wrap">
        <table className="spec-table">
          <thead>
            <tr>
              <th>Manufacturer</th>
              <th>Model</th>
              <th>Profile ID</th>
              <th>Dialect</th>
              <th>Supported Roles</th>
              <th>Freq Range</th>
              <th>Power / DC Range</th>
              <th>Pulse</th>
            </tr>
          </thead>
          <tbody>
            {filtered.map((p) => {
              const c = p.capabilities;
              const freqStr =
                c.freq_range.max_hz > 0
                  ? `${fmtFreq(c.freq_range.min_hz, 1)} .. ${fmtFreq(c.freq_range.max_hz, 1)}`
                  : '—';
              const pwrStr =
                c.max_voltage_v > 0
                  ? `${fmtNum(c.max_voltage_v, 0)} V / ${fmtNum(c.max_current_a, 1)} A`
                  : c.freq_range.max_hz > 0
                  ? `${fmtNum(c.power_range.min_dbm, 0)} .. ${fmtNum(c.power_range.max_dbm, 0)} dBm`
                  : '—';
              return (
                <tr key={p.profile_id}>
                  <td style={{ fontWeight: 500 }}>{p.manufacturer}</td>
                  <td>{p.model}</td>
                  <td className="mono">{p.profile_id}</td>
                  <td className="mono muted">{p.dialect || 'scpi'}</td>
                  <td className="mono muted">{p.supported_roles.join(', ')}</td>
                  <td className="mono">{freqStr}</td>
                  <td className="mono muted">{pwrStr}</td>
                  <td>
                    <span className={`tag ${c.supports_pulse ? 'tag-pass' : 'tag-neutral'}`}>
                      {c.supports_pulse ? 'YES' : 'NO'}
                    </span>
                  </td>
                </tr>
              );
            })}
            {!loading && filtered.length === 0 && (
              <tr>
                <td colSpan={8} className="muted" style={{ textAlign: 'center', padding: 18 }}>
                  No driver profiles match the current filter.
                </td>
              </tr>
            )}
          </tbody>
        </table>
      </div>
    </div>
  );
};

// ---------------------------------------------------------------------------
// View 8: AI / MCP, Security & Logs
// ---------------------------------------------------------------------------

interface SecurityAndLogsViewProps {
  state: StudioState | null;
  onRefreshState: () => Promise<void>;
  onNotify: (msg: string, tone?: 'pass' | 'warn' | 'fail') => void;
}

export const SecurityAndLogsView: React.FC<SecurityAndLogsViewProps> = ({
  state,
  onRefreshState,
  onNotify,
}) => {
  const [secStatus, setSecStatus] = useState<SecurityStatus | null>(null);
  const [armBusy, setArmBusy] = useState(false);
  const [configTab, setConfigTab] = useState<'stdio' | 'http'>('stdio');
  const [mcpOutput, setMcpOutput] = useState<string>('');
  const [mcpBusy, setMcpBusy] = useState(false);
  const [logTab, setLogTab] = useState<'wire' | 'audit'>('wire');
  const [wireEntries, setWireEntries] = useState<WireTraceEntry[]>([]);
  const [auditEntries, setAuditEntries] = useState<AuditEntry[]>([]);
  const [wireQuery, setWireQuery] = useState('');
  const [wireDir, setWireDir] = useState<'all' | 'TX' | 'RX'>('all');
  const [auditActor, setAuditActor] = useState<string>('all');

  const sec = secStatus ?? state?.security ?? null;

  const refreshAll = async () => {
    try {
      const [s, w, a] = await Promise.all([
        api.getSecurityStatus(),
        api.getWireTrace(400),
        api.getAudit(300),
      ]);
      setSecStatus(s);
      setWireEntries(w.entries);
      setAuditEntries(a.entries);
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Failed to refresh security & logs', 'fail');
    }
  };

  useEffect(() => {
    void refreshAll();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const handleToggleMcpArm = async () => {
    if (!sec) return;
    setArmBusy(true);
    try {
      const next = await api.setMcpArm(!sec.mcp_armed_for_rf);
      setSecStatus(next);
      onNotify(
        next.mcp_armed_for_rf
          ? 'MCP ARMED for RF & hardware execution (hard safety ceilings remain active).'
          : 'MCP set to Read-Only Safe mode.',
        next.mcp_armed_for_rf ? 'warn' : 'pass'
      );
      await onRefreshState();
    } catch (err) {
      onNotify(err instanceof Error ? err.message : 'Failed to toggle MCP arm switch', 'fail');
    } finally {
      setArmBusy(false);
    }
  };

  const runMcpTest = async (label: string, method: string, params?: Record<string, unknown>) => {
    setMcpBusy(true);
    try {
      const resp = await api.callMcpRpc(method, params, Date.now() % 100000);
      setMcpOutput(`// ${label} -> POST /mcp (${method})\n` + JSON.stringify(resp, null, 2));
      // Refresh audit log so caller sees the live MCP entry
      const a = await api.getAudit(300);
      setAuditEntries(a.entries);
    } catch (err) {
      setMcpOutput(`// Error calling ${method}\n${err instanceof Error ? err.message : String(err)}`);
    } finally {
      setMcpBusy(false);
    }
  };

  const origin = typeof window !== 'undefined' ? window.location.origin : 'http://127.0.0.1:8765';

  const stdioConfigJson = JSON.stringify(
    {
      mcpServers: {
        'rf-lab': {
          command: 'C:\\Users\\Administrator\\rf-lab\\rflab-server.exe',
          args: [
            '--mcp',
            '--profiles',
            'C:\\Users\\Administrator\\rf-lab\\profiles',
          ],
        },
      },
    },
    null,
    2
  );

  const httpConfigJson = JSON.stringify(
    {
      mcpServers: {
        'rf-lab-http': {
          url: `${origin}/mcp`,
          headers: {
            Authorization: 'Bearer <SESSION_TOKEN_FROM_SERVER_STDOUT>',
          },
        },
      },
    },
    null,
    2
  );

  const activeSnippet = configTab === 'stdio' ? stdioConfigJson : httpConfigJson;

  const copySnippet = async () => {
    try {
      await navigator.clipboard.writeText(activeSnippet);
      onNotify('Copied MCP configuration JSON to clipboard.', 'pass');
    } catch {
      onNotify('Clipboard copy blocked by browser; select text manually.', 'warn');
    }
  };

  const filteredWire = useMemo(() => {
    const q = wireQuery.trim().toLowerCase();
    return wireEntries.filter((e) => {
      if (wireDir !== 'all' && e.direction !== wireDir) return false;
      if (!q) return true;
      return (
        e.resource.toLowerCase().includes(q) ||
        e.payload.toLowerCase().includes(q)
      );
    });
  }, [wireEntries, wireQuery, wireDir]);

  const filteredAudit = useMemo(() => {
    return auditEntries
      .filter((e) => auditActor === 'all' || e.actor === auditActor)
      .slice()
      .reverse();
  }, [auditEntries, auditActor]);

  return (
    <div className="page-scroll">
      <div className="grid-2" style={{ alignItems: 'start' }}>
        {/* Security Posture Panel + MCP Hardware-Arm Switch */}
        <div className="panel">
          <div className="panel-hdr">
            <span>Security Posture &amp; MCP Hardware-Arm Lock</span>
            <span className={`tag ${sec?.mcp_armed_for_rf ? 'tag-warn' : 'tag-pass'}`}>
              {sec?.mcp_armed_for_rf ? 'MCP ARMED FOR RF' : 'MCP READ-ONLY SAFE'}
            </span>
          </div>
          <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
            <div
              style={{
                padding: 12,
                border: '1px solid var(--border)',
                borderRadius: 6,
                background: 'var(--bg-subtle)',
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'space-between',
                gap: 12,
              }}
            >
              <div>
                <div style={{ fontWeight: 600 }}>MCP Hardware-Actuation Arm Switch</div>
                <div className="muted" style={{ fontSize: 11.5 }}>
                  Gates `rflab_start_sandbox`, `rflab_smart_connect`, `rflab_run_vna_solt_cal`, and
                  `rflab_run_sweep_plan`. Emergency abort is always permitted.
                </div>
              </div>
              <button
                type="button"
                className={`btn ${sec?.mcp_armed_for_rf ? 'btn-warn' : 'btn-solid'}`}
                disabled={!sec || armBusy}
                onClick={() => void handleToggleMcpArm()}
              >
                {armBusy
                  ? 'Updating...'
                  : sec?.mcp_armed_for_rf
                  ? 'Disarm (Set Read-Only)'
                  : 'Arm MCP for RF Execution'}
              </button>
            </div>

            <div className="kv-list">
              <div className="kv-row">
                <span className="sec">Bind Interface</span>
                <span className="tag tag-pass">LOOPBACK ONLY (127.0.0.1)</span>
              </div>
              <div className="kv-row">
                <span className="sec">256-bit CSPRNG Bearer Token Auth</span>
                <span className={`tag ${sec?.auth_enabled ? 'tag-pass' : 'tag-warn'}`}>
                  {sec?.auth_enabled ? 'ENFORCED' : 'DISABLED (--no-auth)'}
                </span>
              </div>
              <div className="kv-row">
                <span className="sec">Anti-CSRF Host / Origin Enforcement</span>
                <span className="tag tag-pass">STRICT LOOPBACK</span>
              </div>
              <div className="kv-row">
                <span className="sec">Static Asset Path Jail &amp; CSP</span>
                <span className="tag tag-pass">ACTIVE (script-src &apos;self&apos;, no unsafe-inline)</span>
              </div>
              <div className="kv-row">
                <span className="sec">Raw SCPI Tool Exposed in MCP</span>
                <span className={`tag ${sec?.raw_scpi_mcp_tool_exposed ? 'tag-fail' : 'tag-pass'}`}>
                  {sec?.raw_scpi_mcp_tool_exposed ? 'EXPOSED' : 'ZERO (DISABLED)'}
                </span>
              </div>
              <div className="kv-row">
                <span className="sec">Immutable C++20 Hard Safety Ceilings</span>
                <span className="mono">
                  {sec
                    ? `≤ ${sec.hard_ceilings.max_source_dbm} dBm · ≤ ${sec.hard_ceilings.max_drain_voltage_v} V · ≤ ${sec.hard_ceilings.max_drain_current_a} A · ≤ ${sec.hard_ceilings.max_gate_current_a} A`
                    : '—'}
                </span>
              </div>
              <div className="kv-row">
                <span className="sec">Max HTTP / MCP Payload Cap</span>
                <span className="mono">
                  {sec ? `${(sec.max_body_bytes / (1024 * 1024)).toFixed(1)} MiB` : '4.0 MiB'}
                </span>
              </div>
            </div>
          </div>
        </div>

        {/* MCP Config JSON + Live Tool Tester */}
        <div className="panel">
          <div className="panel-hdr">
            <span>AI Agent MCP Integration (Antigravity / Claude / Cursor)</span>
            <div className="row-inline">
              <div className="seg-group">
                <button
                  type="button"
                  className={`seg-btn ${configTab === 'stdio' ? 'active' : ''}`}
                  onClick={() => setConfigTab('stdio')}
                >
                  Stdio (--mcp)
                </button>
                <button
                  type="button"
                  className={`seg-btn ${configTab === 'http' ? 'active' : ''}`}
                  onClick={() => setConfigTab('http')}
                >
                  HTTP (/mcp)
                </button>
              </div>
              <button type="button" className="btn btn-sm" onClick={() => void copySnippet()}>
                Copy JSON
              </button>
            </div>
          </div>
          <div className="panel-body" style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
            <pre className="code-pre">{activeSnippet}</pre>

            <div className="row-between">
              <span style={{ fontWeight: 600, fontSize: 12 }}>Live MCP JSON-RPC 2.0 Tester</span>
              <div className="row-inline">
                <button
                  type="button"
                  className="btn btn-sm"
                  disabled={mcpBusy}
                  onClick={() => void runMcpTest('List Tools', 'tools/list')}
                >
                  tools/list
                </button>
                <button
                  type="button"
                  className="btn btn-sm"
                  disabled={mcpBusy}
                  onClick={() =>
                    void runMcpTest('Scan Capabilities', 'tools/call', {
                      name: 'rflab_scan_capabilities',
                      arguments: {},
                    })
                  }
                >
                  rflab_scan_capabilities
                </button>
                <button
                  type="button"
                  className="btn btn-sm"
                  disabled={mcpBusy}
                  onClick={() =>
                    void runMcpTest('Bench State', 'tools/call', {
                      name: 'rflab_get_bench_state',
                      arguments: {},
                    })
                  }
                >
                  rflab_get_bench_state
                </button>
              </div>
            </div>

            {mcpOutput && <pre className="code-pre">{mcpOutput}</pre>}
          </div>
        </div>
      </div>

      {/* Live SCPI Wire Trace & Security Audit Log Tabs */}
      <div className="panel">
        <div className="panel-hdr">
          <div className="seg-group">
            <button
              type="button"
              className={`seg-btn ${logTab === 'wire' ? 'active' : ''}`}
              onClick={() => setLogTab('wire')}
            >
              Live SCPI Wire Trace ({wireEntries.length})
            </button>
            <button
              type="button"
              className={`seg-btn ${logTab === 'audit' ? 'active' : ''}`}
              onClick={() => setLogTab('audit')}
            >
              Security Audit Log ({auditEntries.length})
            </button>
          </div>

          <div className="row-inline">
            {logTab === 'wire' ? (
              <>
                <input
                  className="input mono"
                  style={{ width: 220, padding: '3px 8px', fontSize: 11.5 }}
                  placeholder="Filter resource or SCPI..."
                  value={wireQuery}
                  onChange={(e) => setWireQuery(e.target.value)}
                />
                <div className="seg-group">
                  {(['all', 'TX', 'RX'] as const).map((d) => (
                    <button
                      key={d}
                      type="button"
                      className={`seg-btn ${wireDir === d ? 'active' : ''}`}
                      onClick={() => setWireDir(d)}
                    >
                      {d.toUpperCase()}
                    </button>
                  ))}
                </div>
              </>
            ) : (
              <div className="seg-group">
                {(['all', 'http', 'mcp', 'system'] as const).map((a) => (
                  <button
                    key={a}
                    type="button"
                    className={`seg-btn ${auditActor === a ? 'active' : ''}`}
                    onClick={() => setAuditActor(a)}
                  >
                    {a.toUpperCase()}
                  </button>
                ))}
              </div>
            )}
            <button type="button" className="btn btn-sm" onClick={() => void refreshAll()}>
              Refresh
            </button>
          </div>
        </div>

        <div style={{ maxHeight: 360, overflowY: 'auto' }}>
          {logTab === 'wire' ? (
            <table className="spec-table">
              <thead>
                <tr>
                  <th style={{ width: 100 }}>Time</th>
                  <th style={{ width: 64 }}>Dir</th>
                  <th style={{ width: 240 }}>Resource</th>
                  <th>SCPI Payload</th>
                </tr>
              </thead>
              <tbody>
                {filteredWire.slice().reverse().map((e, i) => (
                  <tr key={`${e.timestamp_ms}-${i}`}>
                    <td className="mono muted">{fmtTimestamp(e.timestamp_ms)}</td>
                    <td>
                      <span className={`tag ${e.is_tx ? 'tag-warn' : 'tag-pass'}`}>
                        {e.direction}
                      </span>
                    </td>
                    <td className="mono muted">{e.resource}</td>
                    <td className="mono">{e.payload}</td>
                  </tr>
                ))}
                {filteredWire.length === 0 && (
                  <tr>
                    <td colSpan={4} className="muted" style={{ textAlign: 'center', padding: 16 }}>
                      No SCPI wire trace entries captured yet.
                    </td>
                  </tr>
                )}
              </tbody>
            </table>
          ) : (
            <table className="spec-table">
              <thead>
                <tr>
                  <th style={{ width: 100 }}>Time</th>
                  <th style={{ width: 84 }}>Actor</th>
                  <th style={{ width: 180 }}>Action</th>
                  <th style={{ width: 96 }}>Decision</th>
                  <th>Detail</th>
                </tr>
              </thead>
              <tbody>
                {filteredAudit.map((e, i) => (
                  <tr key={`${e.timestamp_ms}-${i}`}>
                    <td className="mono muted">{fmtTimestamp(e.timestamp_ms)}</td>
                    <td className="mono">{e.actor}</td>
                    <td className="mono" style={{ fontWeight: 500 }}>
                      {e.action}
                    </td>
                    <td>
                      <span className={`tag ${e.allowed ? 'tag-pass' : 'tag-fail'}`}>
                        {e.allowed ? 'ALLOWED' : 'DENIED'}
                      </span>
                    </td>
                    <td className="mono muted">{e.detail}</td>
                  </tr>
                ))}
                {filteredAudit.length === 0 && (
                  <tr>
                    <td colSpan={5} className="muted" style={{ textAlign: 'center', padding: 16 }}>
                      No security audit entries recorded yet.
                    </td>
                  </tr>
                )}
              </tbody>
            </table>
          )}
        </div>
      </div>
    </div>
  );
};
