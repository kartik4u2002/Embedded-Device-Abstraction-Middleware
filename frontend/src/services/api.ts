import {
  DeviceDetailResponse,
  DeviceHealthMetrics,
  DeviceListResponse,
  DevicePolicyConfig,
  EventListResponse,
  GatewayHealthResponse,
  RecoveryHistoryResponse,
  ResetResponse,
  SystemHealthMetrics,
  SystemMetricsResponse,
} from "../types/edm";

export class ApiError extends Error {
  status: number;
  constructor(status: number, message: string) {
    super(message);
    this.status = status;
  }
}

async function requestJson<T>(path: string, init?: RequestInit): Promise<T> {
  const res = await fetch(path, {
    ...init,
    headers: {
      "Content-Type": "application/json",
      ...(init?.headers ?? {}),
    },
  });

  if (!res.ok) {
    let msg = `HTTP ${res.status}`;
    try {
      const body = await res.json();
      if (typeof body?.detail === "string") {
        msg = body.detail;
      } else if (body?.detail?.message) {
        msg = body.detail.message;
      }
    } catch {
      /* ignore non-JSON body */
    }
    throw new ApiError(res.status, msg);
  }
  return (await res.json()) as T;
}

export const edmApi = {
  getGatewayHealth: () => requestJson<GatewayHealthResponse>("/api/healthz"),
  listDevices: () => requestJson<DeviceListResponse>("/api/devices"),
  getDevice: (id: string) =>
    requestJson<DeviceDetailResponse>(`/api/devices/${encodeURIComponent(id)}`),
  getDeviceHealth: (id: string) =>
    requestJson<DeviceHealthMetrics>(`/api/devices/${encodeURIComponent(id)}/health`),
  getDeviceEvents: (id: string, limit = 50) =>
    requestJson<EventListResponse>(
      `/api/devices/${encodeURIComponent(id)}/events?limit=${limit}`
    ),
  getDeviceRecovery: (id: string, limit = 50) =>
    requestJson<RecoveryHistoryResponse>(
      `/api/devices/${encodeURIComponent(id)}/recovery?limit=${limit}`
    ),
  getSystemHealth: () => requestJson<SystemHealthMetrics>("/api/system/health"),
  getSystemMetrics: () => requestJson<SystemMetricsResponse>("/api/system/metrics"),
  listAllEvents: (limit = 100, deviceId?: string) => {
    const q = new URLSearchParams({ limit: String(limit) });
    if (deviceId) q.set("device_id", deviceId);
    return requestJson<EventListResponse>(`/api/events?${q.toString()}`);
  },
  listAllRecovery: (limit = 100, deviceId?: string) => {
    const q = new URLSearchParams({ limit: String(limit) });
    if (deviceId) q.set("device_id", deviceId);
    return requestJson<RecoveryHistoryResponse>(`/api/recovery?${q.toString()}`);
  },
  resetDevice: (id: string, token: string) =>
    requestJson<ResetResponse>(`/api/devices/${encodeURIComponent(id)}/reset`, {
      method: "POST",
      headers: token ? { Authorization: `Bearer ${token}` } : {},
    }),
  configureDevice: (id: string, cfg: Partial<DevicePolicyConfig>, token: string) =>
    requestJson<DevicePolicyConfig>(
      `/api/devices/${encodeURIComponent(id)}/configure`,
      {
        method: "POST",
        headers: token ? { Authorization: `Bearer ${token}` } : {},
        body: JSON.stringify(cfg),
      }
    ),
};
