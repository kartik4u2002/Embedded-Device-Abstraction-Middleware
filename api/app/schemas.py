from typing import Any, Dict, List, Optional
from pydantic import BaseModel, Field, model_validator


class DevicePolicyConfig(BaseModel):
    monitor_interval_ms: int = Field(default=2000, ge=100, le=3600000)
    comm_timeout_ms: int = Field(default=1000, ge=10, le=60000)
    recovery_enabled: bool = True
    max_retry_attempts: int = Field(default=3, ge=0, le=20)
    recovery_base_backoff_ms: int = Field(default=500, ge=50, le=300000)
    recovery_max_backoff_ms: int = Field(default=10000, ge=50, le=300000)
    recovery_jitter_pct: int = Field(default=20, ge=0, le=50)
    fault_threshold: int = Field(default=3, ge=1, le=100)

    @model_validator(mode="after")
    def validate_backoff_order(self) -> "DevicePolicyConfig":
        if self.recovery_max_backoff_ms < self.recovery_base_backoff_ms:
            raise ValueError("recovery_max_backoff_ms must be >= recovery_base_backoff_ms")
        return self


class DevicePolicyPatch(BaseModel):
    monitor_interval_ms: Optional[int] = Field(default=None, ge=100, le=3600000)
    comm_timeout_ms: Optional[int] = Field(default=None, ge=10, le=60000)
    recovery_enabled: Optional[bool] = None
    max_retry_attempts: Optional[int] = Field(default=None, ge=0, le=20)
    recovery_base_backoff_ms: Optional[int] = Field(default=None, ge=50, le=300000)
    recovery_max_backoff_ms: Optional[int] = Field(default=None, ge=50, le=300000)
    recovery_jitter_pct: Optional[int] = Field(default=None, ge=0, le=50)
    fault_threshold: Optional[int] = Field(default=None, ge=1, le=100)


class DeviceSnapshot(BaseModel):
    device_id: str
    name: str
    type: str
    iface: str
    dev_path: str
    sysfs_path: str
    vendor: str
    model: str
    capabilities: int
    state: str
    available: bool
    health: str
    last_comm_ms: int
    last_event_ms: int
    success_count: int
    failure_count: int
    consecutive_failures: int
    last_latency_us: int


class DeviceListResponse(BaseModel):
    count: int
    devices: List[DeviceSnapshot]


class DeviceDetailResponse(BaseModel):
    device: DeviceSnapshot
    config: DevicePolicyConfig


class DeviceHealthMetrics(BaseModel):
    device_id: str
    status: str
    state: str
    avg_latency_us: int
    last_latency_us: int
    success_count: int
    failure_count: int
    consecutive_failures: int
    last_success_wall_ms: int
    data_freshness_ms: int


class EventRecord(BaseModel):
    event_id: int
    device_id: str
    event_type: str
    severity: str
    fault_type: str
    error_code: int
    message: str
    timestamp_ms: int


class EventListResponse(BaseModel):
    events: List[EventRecord]


class RecoveryRecord(BaseModel):
    attempt_id: int
    device_id: str
    trigger_fault: str
    strategy: str
    status: str
    attempt_number: int
    backoff_ms: int
    result_code: int
    notes: str
    started_at_ms: int
    finished_at_ms: int


class FaultRecord(BaseModel):
    device_id: str
    fault_type: str
    error_code: int
    consecutive_count: int
    detail: str
    detected_at_ms: int


class RecoveryHistoryResponse(BaseModel):
    records: List[RecoveryRecord]
    faults: List[FaultRecord]


class ResetResponse(BaseModel):
    device_id: str
    status: str
    result_code: int
    notes: str


class SystemHealthMetrics(BaseModel):
    daemon_status: str
    daemon_start_wall_ms: int
    uptime_ms: int
    total_devices: int
    active_devices: int
    error_devices: int
    disconnected_devices: int
    event_queue_size: int
    events_dropped: int
    events_processed: int
    active_threads: int
    cpu_usage_pct: float
    rss_memory_kb: int


class SystemMetricsResponse(BaseModel):
    system: SystemHealthMetrics
    total_comm_success: int
    total_comm_failure: int
    avg_device_latency_us: float
    devices_by_type: Dict[str, int]
    devices_by_health: Dict[str, int]


class GatewayHealthResponse(BaseModel):
    gateway_status: str
    daemon_connected: bool
    socket_path: str
    daemon_uptime_ms: Optional[int] = None
    error: Optional[str] = None
