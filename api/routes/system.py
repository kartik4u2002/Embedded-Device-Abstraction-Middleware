from typing import Optional

from fastapi import APIRouter, Depends, Query

from api.app.schemas import (
    EventListResponse,
    GatewayHealthResponse,
    RecoveryHistoryResponse,
    SystemHealthMetrics,
    SystemMetricsResponse,
)
from api.services.middleware_service import MiddlewareService, get_middleware_service

router = APIRouter(prefix="/api", tags=["system"])


@router.get("/healthz", response_model=GatewayHealthResponse)
async def gateway_health(svc: MiddlewareService = Depends(get_middleware_service)):
    return await svc.gateway_health()


@router.get("/system/health", response_model=SystemHealthMetrics)
async def get_system_health(svc: MiddlewareService = Depends(get_middleware_service)):
    return await svc.get_system_health()


@router.get("/system/metrics", response_model=SystemMetricsResponse)
async def get_system_metrics(svc: MiddlewareService = Depends(get_middleware_service)):
    return await svc.get_system_metrics()


@router.get("/events", response_model=EventListResponse)
async def list_all_events(
    device_id: Optional[str] = Query(default=None),
    limit: int = Query(default=50, ge=1, le=200),
    svc: MiddlewareService = Depends(get_middleware_service),
):
    return await svc.get_events(device_id=device_id, limit=limit)


@router.get("/recovery", response_model=RecoveryHistoryResponse)
async def list_all_recovery(
    device_id: Optional[str] = Query(default=None),
    limit: int = Query(default=50, ge=1, le=200),
    svc: MiddlewareService = Depends(get_middleware_service),
):
    return await svc.get_recovery_history(device_id=device_id, limit=limit)
