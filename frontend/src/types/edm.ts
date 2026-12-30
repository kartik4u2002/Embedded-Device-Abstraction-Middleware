export interface DeviceSnapshot {
  device_id: string;
  name: string;
  type: string;
  iface: string;
  dev_path: string;
  sysfs_path: string;
  vendor: string;
  model: string;
  capabilities: number;
  state: string;
  available: boolean;
  health: string;
  last_comm_ms: number;
  last_event_ms: number;
  success_count: number;
  failure_count: number;
  consecutive_failures: number;
  last_latency_us: number;
}

export interface DevicePolicyConfig {
  monitor_interval_ms: number;
  comm_timeout_ms: number;
  recovery_enabled: boolean;
  max_retry_attempts: number;
  recovery_base_backoff_ms: number;
  recovery_max_backoff_ms: number;
  recovery_jitter_pct: number;
  fault_threshold: number;
}

export interface DeviceListResponse {
  count: number;
  devices: DeviceSnapshot[];
}

export interface DeviceDetailResponse {
  device: DeviceSnapshot;
  config: DevicePolicyConfig;
}

export interface EventListResponse {
  events: EventRecord[];
}

export interface DeviceHealthMetrics {
  device_id: string;
  status: string;
  state: string;
  avg_latency_us: number;
  last_latency_us: number;
  success_count: number;
  failure_count: number;
  consecutive_failures: number;
  last_success_wall_ms: number;
  data_freshness_ms: number;
}

export interface EventRecord {
  event_id: number;
  device_id: string;
  event_type: string;
  severity: string;
  fault_type: string;
  error_code: number;
  message: string;
  timestamp_ms: number;
}

export interface RecoveryRecord {
  attempt_id: number;
  device_id: string;
  trigger_fault: string;
  strategy: string;
  status: string;
  attempt_number: number;
  backoff_ms: number;
  result_code: number;
  notes: string;
  started_at_ms: number;
  finished_at_ms: number;
}

export interface FaultRecord {
  device_id: string;
  fault_type: string;
  error_code: number;
  consecutive_count: number;
  detail: string;
  detected_at_ms: number;
}

export interface RecoveryHistoryResponse {
  records: RecoveryRecord[];
  faults: FaultRecord[];
}

export interface ResetResponse {
  device_id: string;
  status: string;
  result_code: number;
  notes: string;
}

export interface SystemHealthMetrics {
  daemon_status: string;
  daemon_start_wall_ms: number;
  uptime_ms: number;
  total_devices: number;
  active_devices: number;
  error_devices: number;
  disconnected_devices: number;
  event_queue_size: number;
  events_dropped: number;
  events_processed: number;
  active_threads: number;
  cpu_usage_pct: number;
  rss_memory_kb: number;
}

export interface SystemMetricsResponse {
  system: SystemHealthMetrics;
  total_comm_success: number;
  total_comm_failure: number;
  avg_device_latency_us: number;
  devices_by_type: Record<string, number>;
  devices_by_health: Record<string, number>;
}

export interface GatewayHealthResponse {
  gateway_status: string;
  daemon_connected: boolean;
  socket_path: string;
  daemon_uptime_ms?: number | null;
  error?: string | null;
}

export interface TelemetryPoint {
  time: string;
  cpu: number;
  rssMb: number;
  queueSize: number;
}

export interface DeviceLatencyPoint {
  time: string;
  latencyUs: number;
  successRate: number;
}

export function decodeCapabilities(mask: number): string[] {
  const flags: Array<[number, string]> = [
    [1 << 0, "READ"],
    [1 << 1, "WRITE"],
    [1 << 2, "CONFIGURE"],
    [1 << 3, "RESET"],
    [1 << 4, "EPOLL"],
    [1 << 5, "IOCTL"],
    [1 << 6, "STREAM"],
  ];
  return flags.filter(([bit]) => (mask & bit) === bit).map(([, label]) => label);
}

export function formatTimestamp(ms: number): string {
  if (!ms || ms <= 0) return "—";
  return new Date(ms).toLocaleTimeString([], {
    hour12: false,
    hour: "2-digit",
    minute: "2-digit",
    second: "2-digit",
  });
}

export function formatDateTime(ms: number): string {
  if (!ms || ms <= 0) return "—";
  return new Date(ms).toLocaleString();
}

export function formatUptime(ms: number): string {
  if (!ms || ms < 0) return "0s";
  const totalSec = Math.floor(ms / 1000);
  const h = Math.floor(totalSec / 3600);
  const m = Math.floor((totalSec % 3600) / 60);
  const s = totalSec % 60;
  if (h > 0) return `${h}h ${m}m ${s}s`;
  if (m > 0) return `${m}m ${s}s`;
  return `${s}s`;
}
