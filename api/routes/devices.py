from fastapi import APIRouter, Depends, Query

from api.app.schemas import (
    DeviceDetailResponse,
    DeviceHealthMetrics,
    DeviceListResponse,
    DevicePolicyConfig,
    DevicePolicyPatch,
    EventListResponse,
    RecoveryHistoryResponse,
    ResetResponse,
)
from api.app.security import require_management_role
from api.services.middleware_service import MiddlewareService, get_middleware_service

router = APIRouter(prefix="/api/devices", tags=["devices"])


@router.get("", response_model=DeviceListResponse)
async def list_devices(svc: MiddlewareService = Depends(get_middleware_service)):
    return await svc.list_devices()


@router.get("/{device_id}", response_model=DeviceDetailResponse)
async def get_device(device_id: str, svc: MiddlewareService = Depends(get_middleware_service)):
    return await svc.get_device(device_id)


@router.get("/{device_id}/health", response_model=DeviceHealthMetrics)
async def get_device_health(
    device_id: str, svc: MiddlewareService = Depends(get_middleware_service)
):
    return await svc.get_device_health(device_id)


@router.get("/{device_id}/events", response_model=EventListResponse)
async def get_device_events(
    device_id: str,
    limit: int = Query(default=50, ge=1, le=200),
    svc: MiddlewareService = Depends(get_middleware_service),
):
    return await svc.get_events(device_id=device_id, limit=limit)


@router.get("/{device_id}/recovery", response_model=RecoveryHistoryResponse)
async def get_device_recovery(
    device_id: str,
    limit: int = Query(default=50, ge=1, le=200),
    svc: MiddlewareService = Depends(get_middleware_service),
):
    return await svc.get_recovery_history(device_id=device_id, limit=limit)


@router.post("/{device_id}/reset", response_model=ResetResponse)
async def reset_device(
    device_id: str,
    _role: str = Depends(require_management_role),
    svc: MiddlewareService = Depends(get_middleware_service),
):
    return await svc.reset_device(device_id)


@router.post("/{device_id}/configure", response_model=DevicePolicyConfig)
async def configure_device(
    device_id: str,
    patch: DevicePolicyPatch,
    _role: str = Depends(require_management_role),
    svc: MiddlewareService = Depends(get_middleware_service),
):
    return await svc.configure_device(device_id, patch)
