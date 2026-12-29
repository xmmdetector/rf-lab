import type {
  AuditResponse,
  BiasChannelConfig,
  BiasReading,
  ChronographValidationResponse,
  DiscoverResponse,
  ExportRunResponse,
  FaultInjectionState,
  HealthResponse,
  LogEventData,
  PresetsResponse,
  ProfilesResponse,
  ProgressEventData,
  PulseTimingPlan,
  RunRecord,
  RunsListResponse,
  SafetyLimits,
  SandboxStartResponse,
  ScalarCalState,
  ScanReport,
  SecurityStatus,
  SmartConnectResponse,
  StudioState,
  SweepPlan,
  TelemetryEventData,
  WireTraceResponse,
} from '../types/rflab';

const TOKEN_STORAGE_KEY = 'rflab_token';

// In-memory cache protects against React.StrictMode double-invocation and blocked sessionStorage.
let cachedSessionToken = '';

export class ApiError extends Error {
  status: number;
  constructor(status: number, message: string) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
  }
}

/**
 * Extract `?token=<hex>` from the current URL on startup, cache in memory & sessionStorage,
 * and strip ONLY the `token` query parameter while preserving unrelated query params and hash.
 */
export function initTokenFromUrl(): string {
  try {
    const params = new URLSearchParams(window.location.search);
    const urlTok = params.get('token')?.trim();
    if (urlTok) {
      cachedSessionToken = urlTok;
      try {
        sessionStorage.setItem(TOKEN_STORAGE_KEY, urlTok);
      } catch {
        // Keep cachedSessionToken even if sessionStorage throws.
      }
      params.delete('token');
      const nextQs = params.toString();
      const nextUrl =
        window.location.pathname + (nextQs ? `?${nextQs}` : '') + window.location.hash;
      window.history.replaceState({}, '', nextUrl);
      return urlTok;
    }
    if (cachedSessionToken) {
      return cachedSessionToken;
    }
    const stored = sessionStorage.getItem(TOKEN_STORAGE_KEY)?.trim() ?? '';
    if (stored) {
      cachedSessionToken = stored;
    }
    return stored;
  } catch {
    return cachedSessionToken;
  }
}

export function getStoredToken(): string {
  try {
    const stored = sessionStorage.getItem(TOKEN_STORAGE_KEY)?.trim() ?? '';
    if (stored) {
      cachedSessionToken = stored;
      return stored;
    }
  } catch {
    // fallback to in-memory cache
  }
  return cachedSessionToken;
}

export function setStoredToken(token: string): void {
  const clean = token.trim();
  cachedSessionToken = clean;
  try {
    if (clean) {
      sessionStorage.setItem(TOKEN_STORAGE_KEY, clean);
    } else {
      sessionStorage.removeItem(TOKEN_STORAGE_KEY);
    }
  } catch {
    // ignore storage failures in restricted contexts
  }
}

async function requestJson<T>(
  path: string,
  options: { method?: 'GET' | 'POST'; body?: unknown; skipAuth?: boolean } = {}
): Promise<T> {
  const headers: Record<string, string> = {};
  const token = getStoredToken();
  if (!options.skipAuth && token) {
    headers['Authorization'] = `Bearer ${token}`;
  }
  if (options.body !== undefined) {
    headers['Content-Type'] = 'application/json';
  }

  let resp: Response;
  try {
    resp = await fetch(path, {
      method: options.method ?? 'GET',
      headers,
      body: options.body !== undefined ? JSON.stringify(options.body) : undefined,
      cache: 'no-store',
    });
  } catch (err) {
    const msg = err instanceof Error ? err.message : 'Network error';
    throw new ApiError(0, `Unable to reach RF Lab server (${msg})`);
  }

  const text = await resp.text();
  let parsed: unknown = null;
  if (text) {
    try {
      parsed = JSON.parse(text);
    } catch {
      parsed = null;
    }
  }

  if (!resp.ok) {
    let errMsg = `HTTP ${resp.status}`;
    if (parsed && typeof parsed === 'object' && 'error' in parsed) {
      const e = (parsed as { error: unknown }).error;
      if (typeof e === 'string') errMsg = e;
      else if (e && typeof e === 'object' && 'message' in e) {
        errMsg = String((e as { message: unknown }).message);
      }
    } else if (text && text.length < 240) {
      errMsg = text;
    }
    throw new ApiError(resp.status, errMsg);
  }

  return parsed as T;
}

export const api = {
  getHealth(): Promise<HealthResponse> {
    return requestJson<HealthResponse>('/api/health', { skipAuth: true });
  },

  getState(): Promise<StudioState> {
    return requestJson<StudioState>('/api/state');
  },

  getProfiles(query = '', role = ''): Promise<ProfilesResponse> {
    const params = new URLSearchParams();
    if (query.trim()) params.set('q', query.trim());
    if (role.trim() && role !== 'all') params.set('role', role.trim());
    const qs = params.toString();
    return requestJson<ProfilesResponse>(`/api/profiles${qs ? `?${qs}` : ''}`);
  },

  getPresets(): Promise<PresetsResponse> {
    return requestJson<PresetsResponse>('/api/presets');
  },

  getRuns(): Promise<RunsListResponse> {
    return requestJson<RunsListResponse>('/api/runs');
  },

  getRun(runId: number): Promise<RunRecord> {
    return requestJson<RunRecord>(`/api/runs/${encodeURIComponent(String(runId))}`);
  },

  exportRun(runId: number, outputDir = ''): Promise<ExportRunResponse> {
    return requestJson<ExportRunResponse>(
      `/api/runs/${encodeURIComponent(String(runId))}/export`,
      {
        method: 'POST',
        body: outputDir.trim() ? { output_dir: outputDir.trim() } : {},
      }
    );
  },

  startSandbox(runInitialSweep = false): Promise<SandboxStartResponse> {
    return requestJson<SandboxStartResponse>('/api/bench/sandbox/start', {
      method: 'POST',
      body: { run_initial_sweep: runInitialSweep },
    });
  },

  stopSandbox(): Promise<{ ok: boolean }> {
    return requestJson<{ ok: boolean }>('/api/bench/sandbox/stop', {
      method: 'POST',
      body: {},
    });
  },

  discoverBench(endpoints: string[] = [], timeoutMs = 400): Promise<DiscoverResponse> {
    return requestJson<DiscoverResponse>('/api/bench/discover', {
      method: 'POST',
      body: { endpoints, timeout_ms: timeoutMs },
    });
  },

  smartConnect(payload: {
    address: string;
    role?: string;
    profile_id?: string;
    timeout_ms?: number;
  }): Promise<SmartConnectResponse> {
    return requestJson<SmartConnectResponse>('/api/bench/smart-connect', {
      method: 'POST',
      body: {
        address: payload.address,
        role: payload.role || 'auto',
        profile_id: payload.profile_id || '',
        timeout_ms: payload.timeout_ms ?? 3000,
      },
    });
  },

  clearRole(role: string): Promise<{ ok: boolean }> {
    return requestJson<{ ok: boolean }>('/api/bench/role/clear', {
      method: 'POST',
      body: { role },
    });
  },

  runScan(payload?: {
    min_freq_hz?: number;
    max_freq_hz?: number;
    max_pin_dbm?: number;
    require_pulsed?: boolean;
    pulse_plan?: PulseTimingPlan;
  }): Promise<ScanReport> {
    return requestJson<ScanReport>('/api/scan', {
      method: 'POST',
      body: payload ?? {},
    });
  },

  validateChronograph(
    plan: PulseTimingPlan,
    maxDutyCyclePct = 50.0
  ): Promise<ChronographValidationResponse> {
    return requestJson<ChronographValidationResponse>('/api/chronograph/validate', {
      method: 'POST',
      body: { plan, max_duty_cycle_pct: maxDutyCyclePct },
    });
  },

  loadScalarS2p(payload: {
    target: 'pin' | 'pout';
    path?: string;
    content?: string;
  }): Promise<{ ok: boolean }> {
    return requestJson<{ ok: boolean }>('/api/cal/load-s2p', {
      method: 'POST',
      body: payload,
    });
  },

  applySandboxScalarCal(): Promise<ScalarCalState> {
    return requestJson<ScalarCalState>('/api/cal/sandbox-defaults', {
      method: 'POST',
      body: {},
    });
  },

  runVnaSoltAuto(payload: {
    start_hz: number;
    stop_hz: number;
    num_points: number;
    if_bw_hz: number;
    power_dbm: number;
  }): Promise<{
    ok: boolean;
    calibrated: boolean;
    points: number;
    start_hz: number;
    stop_hz: number;
    if_bw_hz: number;
    power_dbm: number;
  }> {
    return requestJson('/api/cal/vna-solt-auto', {
      method: 'POST',
      body: payload,
    });
  },

  readLiveBias(): Promise<{ ok: boolean; timestamp_ms: number; readings: BiasReading[] }> {
    return requestJson('/api/bias/live');
  },

  powerUpBias(channels: BiasChannelConfig[]): Promise<{
    ok: boolean;
    channels: BiasChannelConfig[];
    readings: BiasReading[];
  }> {
    return requestJson('/api/bias/power-up', {
      method: 'POST',
      body: { channels },
    });
  },

  powerDownBias(): Promise<{ ok: boolean }> {
    return requestJson('/api/bias/power-down', {
      method: 'POST',
      body: {},
    });
  },

  setSafetyLimits(limits: SafetyLimits): Promise<{
    ok: boolean;
    safety_limits: SafetyLimits;
    hard_ceilings: SafetyLimits;
  }> {
    return requestJson('/api/safety/limits', {
      method: 'POST',
      body: limits,
    });
  },

  setFaults(patch: Partial<Omit<FaultInjectionState, 'available'>>): Promise<{
    ok: boolean;
    faults: FaultInjectionState;
  }> {
    return requestJson('/api/safety/faults', {
      method: 'POST',
      body: patch,
    });
  },

  triggerAbort(reason = 'Operator emergency abort [F12]'): Promise<{
    ok: boolean;
    aborted: boolean;
    reason: string;
  }> {
    return requestJson('/api/abort', {
      method: 'POST',
      body: { reason },
    });
  },

  resetAbort(): Promise<{ ok: boolean; aborted: boolean }> {
    return requestJson('/api/abort/reset', {
      method: 'POST',
      body: {},
    });
  },

  runSweepPreset(
    presetId: string,
    dutSerial?: string,
    sync = false
  ): Promise<{ ok: boolean; sync: boolean; started?: boolean; run?: RunRecord }> {
    return requestJson('/api/sweep/run', {
      method: 'POST',
      body: {
        preset_id: presetId,
        dut_serial: dutSerial || undefined,
        sync,
      },
    });
  },

  runSweepPlan(
    plan: SweepPlan,
    sync = false
  ): Promise<{ ok: boolean; sync: boolean; started?: boolean; run?: RunRecord }> {
    return requestJson('/api/sweep/run', {
      method: 'POST',
      body: {
        plan,
        dut_serial: plan.dut_serial,
        sync,
      },
    });
  },

  getWireTrace(limit = 300): Promise<WireTraceResponse> {
    return requestJson<WireTraceResponse>(`/api/wire-trace?limit=${limit}`);
  },

  getAudit(limit = 300): Promise<AuditResponse> {
    return requestJson<AuditResponse>(`/api/audit?limit=${limit}`);
  },

  getSecurityStatus(): Promise<SecurityStatus> {
    return requestJson<SecurityStatus>('/api/security/status');
  },

  setMcpArm(armed: boolean): Promise<SecurityStatus> {
    return requestJson<SecurityStatus>('/api/security/mcp-arm', {
      method: 'POST',
      body: { armed },
    });
  },

  callMcpRpc(method: string, params?: Record<string, unknown>, id = 1): Promise<unknown> {
    return requestJson<unknown>('/mcp', {
      method: 'POST',
      body: {
        jsonrpc: '2.0',
        id,
        method,
        ...(params ? { params } : {}),
      },
    });
  },
};

export interface SseHandlers {
  onOpen?: () => void;
  onError?: (status?: number, message?: string) => void;
  onAuthError?: (status: number) => void;
  onState?: (state: StudioState) => void;
  onProgress?: (progress: ProgressEventData) => void;
  onTelemetry?: (telemetry: TelemetryEventData) => void;
  onLog?: (log: LogEventData) => void;
}

/**
 * Fetch-based ReadableStream SSE client so session bearer tokens are sent exclusively in the
 * `Authorization` header (never leaked into URL query strings) and HTTP 401/403 surface cleanly.
 */
export function subscribeStudioEvents(token: string, handlers: SseHandlers): () => void {
  const controller = new AbortController();
  let stopped = false;
  let retryTimer: number | null = null;
  let retryDelayMs = 1000;

  const dispatchFrame = (rawFrame: string) => {
    const lines = rawFrame.split('\n');
    let eventName = 'message';
    const dataLines: string[] = [];
    for (const line of lines) {
      if (!line || line.startsWith(':')) continue;
      if (line.startsWith('event:')) {
        eventName = line.slice(6).trim();
      } else if (line.startsWith('data:')) {
        dataLines.push(line.slice(5).trimStart());
      }
    }
    if (dataLines.length === 0) return;
    const payloadStr = dataLines.join('\n');
    try {
      const parsed = JSON.parse(payloadStr) as unknown;
      if (eventName === 'state') handlers.onState?.(parsed as StudioState);
      else if (eventName === 'progress') handlers.onProgress?.(parsed as ProgressEventData);
      else if (eventName === 'telemetry') handlers.onTelemetry?.(parsed as TelemetryEventData);
      else if (eventName === 'log') handlers.onLog?.(parsed as LogEventData);
    } catch {
      // ignore malformed SSE frame
    }
  };

  const scheduleReconnect = () => {
    if (stopped) return;
    const wait = retryDelayMs;
    retryDelayMs = Math.min(5000, retryDelayMs * 2);
    retryTimer = window.setTimeout(() => {
      retryTimer = null;
      if (!stopped) {
        void connect();
      }
    }, wait);
  };

  const connect = async () => {
    if (stopped) return;
    const headers: Record<string, string> = {
      Accept: 'text/event-stream',
    };
    const activeTok = token || getStoredToken();
    if (activeTok) {
      headers['Authorization'] = `Bearer ${activeTok}`;
    }

    try {
      const resp = await fetch('/api/events', {
        method: 'GET',
        headers,
        cache: 'no-store',
        signal: controller.signal,
      });

      if (resp.status === 401 || resp.status === 403) {
        handlers.onError?.(resp.status, `SSE HTTP ${resp.status}`);
        handlers.onAuthError?.(resp.status);
        stopped = true;
        return;
      }
      if (!resp.ok || !resp.body) {
        handlers.onError?.(resp.status, `SSE HTTP ${resp.status}`);
        scheduleReconnect();
        return;
      }

      retryDelayMs = 1000;
      handlers.onOpen?.();

      const reader = resp.body.getReader();
      const decoder = new TextDecoder('utf-8');
      let buffer = '';

      while (!stopped) {
        const { value, done } = await reader.read();
        if (done) {
          break;
        }
        buffer += decoder.decode(value, { stream: true }).replace(/\r\n/g, '\n');
        let sepIdx = buffer.indexOf('\n\n');
        while (sepIdx !== -1) {
          const frame = buffer.slice(0, sepIdx);
          buffer = buffer.slice(sepIdx + 2);
          dispatchFrame(frame);
          sepIdx = buffer.indexOf('\n\n');
        }
      }

      if (!stopped) {
        handlers.onError?.(0, 'SSE stream closed');
        scheduleReconnect();
      }
    } catch (err) {
      if (stopped || (err instanceof DOMException && err.name === 'AbortError')) {
        return;
      }
      handlers.onError?.(0, err instanceof Error ? err.message : 'SSE connection failed');
      scheduleReconnect();
    }
  };

  void connect();

  return () => {
    stopped = true;
    if (retryTimer !== null) {
      window.clearTimeout(retryTimer);
      retryTimer = null;
    }
    controller.abort();
  };
}
