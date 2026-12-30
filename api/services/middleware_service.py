from collections import Counter
from typing import Optional

from fastapi import HTTPException, status

from api.app.config import get_settings
from api.app.schemas import (
    DeviceDetailResponse,
    DeviceHealthMetrics,
    DeviceListResponse,
    DevicePolicyConfig,
    DevicePolicyPatch,
    DeviceSnapshot,
    EventListResponse,
    EventRecord,
    GatewayHealthResponse,
    RecoveryHistoryResponse,
    ResetResponse,
    SystemHealthMetrics,
    SystemMetricsResponse,
)
from api.ipc_client.uds_client import (
    DaemonCommandError,
    IpcTransportError,
    UdsIpcClient,
)


def map_daemon_error_to_http(exc: DaemonCommandError) -> HTTPException:
    code = exc.error_code
    if code == -3:
        http_status = status.HTTP_404_NOT_FOUND
    elif code in (-1, -9, -14):
        http_status = status.HTTP_400_BAD_REQUEST
    elif code in (-5, -10, -13):
        http_status = status.HTTP_409_CONFLICT
    elif code == -6:
        http_status = status.HTTP_504_GATEWAY_TIMEOUT
    elif code == -8:
        http_status = status.HTTP_403_FORBIDDEN
    else:
        http_status = status.HTTP_502_BAD_GATEWAY

    return HTTPException(
        status_code=http_status,
        detail={"error_code": code, "message": exc.message},
    )


class MiddlewareService:
    """Thin gateway service translating FastAPI calls to C daemon IPC requests."""

    def __init__(self, client: Optional[UdsIpcClient] = None):
        if client is None:
            settings = get_settings()
            client = UdsIpcClient(
                socket_path=settings.socket_path,
                timeout_sec=settings.ipc_timeout_sec,
            )
        self.client = client

    async def _call(self, command: str, device_id: Optional[str] = None, extra=None):
        try:
            return await self.client.send_command(command, device_id=device_id, extra=extra)
        except IpcTransportError as exc:
            raise HTTPException(
                status_code=status.HTTP_503_SERVICE_UNAVAILABLE,
                detail={"error_code": -12, "message": str(exc)},
            ) from exc
        except DaemonCommandError as exc:
            raise map_daemon_error_to_http(exc) from exc

    async def list_devices(self) -> DeviceListResponse:
        data = await self._call("LIST_DEVICES")
        return DeviceListResponse(
            count=data.get("count", 0),
            devices=[DeviceSnapshot(**d) for d in data.get("devices", [])],
        )

    async def get_device(self, device_id: str) -> DeviceDetailResponse:
        data = await self._call("GET_DEVICE", device_id=device_id)
        return DeviceDetailResponse(
            device=DeviceSnapshot(**data["device"]),
            config=DevicePolicyConfig(**data["config"]),
        )

    async def get_device_health(self, device_id: str) -> DeviceHealthMetrics:
        data = await self._call("GET_DEVICE_HEALTH", device_id=device_id)
        return DeviceHealthMetrics(**data)

    async def get_events(self, device_id: Optional[str] = None, limit: int = 50) -> EventListResponse:
        data = await self._call("GET_DEVICE_EVENTS", device_id=device_id, extra={"limit": limit})
        return EventListResponse(events=[EventRecord(**e) for e in data.get("events", [])])

    async def get_recovery_history(
        self, device_id: Optional[str] = None, limit: int = 50
    ) -> RecoveryHistoryResponse:
        data = await self._call("GET_RECOVERY_HISTORY", device_id=device_id, extra={"limit": limit})
        return RecoveryHistoryResponse(**data)

    async def reset_device(self, device_id: str) -> ResetResponse:
        data = await self._call("RESET_DEVICE", device_id=device_id)
        return ResetResponse(**data)

    async def configure_device(
        self, device_id: str, patch: DevicePolicyPatch
    ) -> DevicePolicyConfig:
        payload = patch.model_dump(exclude_none=True)
        if not payload:
            raise HTTPException(
                status_code=status.HTTP_400_BAD_REQUEST,
                detail={"error_code": -1, "message": "No configuration fields provided"},
            )
        data = await self._call(
            "UPDATE_DEVICE_CONFIG",
            device_id=device_id,
            extra={"config": payload},
        )
        return DevicePolicyConfig(**data)

    async def get_system_health(self) -> SystemHealthMetrics:
        data = await self._call("GET_SYSTEM_HEALTH")
        return SystemHealthMetrics(**data)

    async def get_system_metrics(self) -> SystemMetricsResponse:
        sys_health = await self.get_system_health()
        dev_list = await self.list_devices()

        total_ok = sum(d.success_count for d in dev_list.devices)
        total_err = sum(d.failure_count for d in dev_list.devices)
        latencies = [d.last_latency_us for d in dev_list.devices if d.last_latency_us > 0]
        avg_lat = (sum(latencies) / len(latencies)) if latencies else 0.0

        by_type = dict(Counter(d.type for d in dev_list.devices))
        by_health = dict(Counter(d.health for d in dev_list.devices))

        return SystemMetricsResponse(
            system=sys_health,
            total_comm_success=total_ok,
            total_comm_failure=total_err,
            avg_device_latency_us=round(avg_lat, 2),
            devices_by_type=by_type,
            devices_by_health=by_health,
        )

    async def gateway_health(self) -> GatewayHealthResponse:
        try:
            data = await self.client.send_command("GET_SYSTEM_HEALTH")
            return GatewayHealthResponse(
                gateway_status="OK",
                daemon_connected=True,
                socket_path=self.client.socket_path,
                daemon_uptime_ms=data.get("uptime_ms"),
            )
        except Exception as exc:
            return GatewayHealthResponse(
                gateway_status="DEGRADED",
                daemon_connected=False,
                socket_path=self.client.socket_path,
                error=str(exc),
            )


def get_middleware_service() -> MiddlewareService:
    return MiddlewareService()
