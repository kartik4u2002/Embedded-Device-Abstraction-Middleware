import asyncio
import logging

from fastapi import APIRouter, WebSocket, WebSocketDisconnect

from api.app.config import get_settings
from api.ipc_client.uds_client import IpcTransportError, UdsIpcClient

logger = logging.getLogger("edm.ws")

router = APIRouter(tags=["websocket"])


@router.websocket("/ws/events")
async def stream_events(websocket: WebSocket):
    await websocket.accept()
    settings = get_settings()
    client = UdsIpcClient(socket_path=settings.socket_path, timeout_sec=settings.ipc_timeout_sec)

    last_event_id = 0
    try:
        # Send initial snapshot so dashboard renders immediately
        try:
            sys_health = await client.send_command("GET_SYSTEM_HEALTH")
            devices = await client.send_command("LIST_DEVICES")
            ev_data = await client.send_command("GET_DEVICE_EVENTS", extra={"limit": 50})
            events = ev_data.get("events", [])
            if events:
                last_event_id = max(int(e.get("event_id", 0)) for e in events)
            await websocket.send_json(
                {
                    "kind": "snapshot",
                    "system": sys_health,
                    "devices": devices.get("devices", []),
                    "events": events,
                }
            )
        except IpcTransportError as exc:
            await websocket.send_json({"kind": "daemon_offline", "message": str(exc)})

        while True:
            await asyncio.sleep(settings.ws_poll_interval_sec)
            try:
                ev_data = await client.send_command("GET_DEVICE_EVENTS", extra={"limit": 50})
                events = ev_data.get("events", [])
                fresh = [e for e in events if int(e.get("event_id", 0)) > last_event_id]
                fresh.sort(key=lambda e: int(e.get("event_id", 0)))
                for evt in fresh:
                    last_event_id = max(last_event_id, int(evt.get("event_id", 0)))
                    await websocket.send_json({"kind": "event", "event": evt})

                sys_health = await client.send_command("GET_SYSTEM_HEALTH")
                devices = await client.send_command("LIST_DEVICES")
                await websocket.send_json(
                    {
                        "kind": "telemetry",
                        "system": sys_health,
                        "devices": devices.get("devices", []),
                    }
                )
            except IpcTransportError as exc:
                await websocket.send_json({"kind": "daemon_offline", "message": str(exc)})
    except WebSocketDisconnect:
        logger.debug("WebSocket client disconnected")
    except Exception as exc:
        logger.warning("WebSocket stream terminated: %s", exc)
