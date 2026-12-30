import asyncio
import json
import logging
import struct
import uuid
from typing import Any, Dict, Optional

logger = logging.getLogger("edm.ipc")

MAX_FRAME_BYTES = 262144


class IpcTransportError(Exception):
    """Raised when the C daemon UDS socket is unreachable or framing fails."""


class DaemonCommandError(Exception):
    """Raised when the C daemon returns ok=false for a valid IPC exchange."""

    def __init__(self, error_code: int, message: str):
        super().__init__(message)
        self.error_code = error_code
        self.message = message


class UdsIpcClient:
    """Async framed-JSON Unix Domain Socket client for edm-daemon."""

    def __init__(self, socket_path: str, timeout_sec: float = 3.0):
        self.socket_path = socket_path
        self.timeout_sec = timeout_sec

    async def send_command(
        self,
        command: str,
        device_id: Optional[str] = None,
        extra: Optional[Dict[str, Any]] = None,
    ) -> Dict[str, Any]:
        req: Dict[str, Any] = {
            "request_id": f"api-{uuid.uuid4().hex[:12]}",
            "command": command,
        }
        if device_id is not None:
            req["device_id"] = device_id
        if extra:
            req.update(extra)

        raw = json.dumps(req, separators=(",", ":")).encode("utf-8")
        if len(raw) > MAX_FRAME_BYTES:
            raise ValueError("IPC payload exceeds maximum frame size")

        frame = struct.pack(">I", len(raw)) + raw

        try:
            reader, writer = await asyncio.wait_for(
                asyncio.open_unix_connection(self.socket_path),
                timeout=self.timeout_sec,
            )
        except (OSError, asyncio.TimeoutError) as exc:
            logger.warning("Failed connecting to UDS %s: %s", self.socket_path, exc)
            raise IpcTransportError(f"Middleware daemon unavailable at {self.socket_path}") from exc

        try:
            writer.write(frame)
            await asyncio.wait_for(writer.drain(), timeout=self.timeout_sec)

            hdr = await asyncio.wait_for(reader.readexactly(4), timeout=self.timeout_sec)
            (resp_len,) = struct.unpack(">I", hdr)
            if resp_len == 0 or resp_len > MAX_FRAME_BYTES:
                raise IpcTransportError(f"Invalid IPC response length: {resp_len}")

            body = await asyncio.wait_for(reader.readexactly(resp_len), timeout=self.timeout_sec)
        except (asyncio.IncompleteReadError, asyncio.TimeoutError, OSError) as exc:
            logger.warning("IPC read/write failure on %s: %s", self.socket_path, exc)
            raise IpcTransportError("Middleware IPC communication failure") from exc
        finally:
            writer.close()
            try:
                await writer.wait_closed()
            except OSError:
                pass

        try:
            resp = json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise IpcTransportError("Malformed JSON response from middleware daemon") from exc

        if not resp.get("ok", False):
            raise DaemonCommandError(
                int(resp.get("error_code", -15)),
                str(resp.get("error", "Unknown middleware error")),
            )

        return resp.get("data", {})
