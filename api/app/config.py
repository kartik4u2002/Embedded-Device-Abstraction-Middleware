import os
from dataclasses import dataclass, field
from typing import List


@dataclass(frozen=True)
class Settings:
    socket_path: str = os.getenv("EDM_SOCKET_PATH", "/tmp/edm-daemon.sock")
    ipc_timeout_sec: float = float(os.getenv("EDM_IPC_TIMEOUT_SEC", "3.0"))
    admin_token: str = os.getenv("EDM_ADMIN_TOKEN", "edm-admin-dev-token")
    viewer_token: str = os.getenv("EDM_VIEWER_TOKEN", "edm-viewer-dev-token")
    ws_poll_interval_sec: float = float(os.getenv("EDM_WS_POLL_INTERVAL_SEC", "0.5"))
    cors_origins: List[str] = field(
        default_factory=lambda: os.getenv(
            "EDM_CORS_ORIGINS",
            "http://localhost:5173,http://127.0.0.1:5173",
        ).split(",")
    )


def get_settings() -> Settings:
    return Settings(
        socket_path=os.getenv("EDM_SOCKET_PATH", "/tmp/edm-daemon.sock"),
        ipc_timeout_sec=float(os.getenv("EDM_IPC_TIMEOUT_SEC", "3.0")),
        admin_token=os.getenv("EDM_ADMIN_TOKEN", "edm-admin-dev-token"),
        viewer_token=os.getenv("EDM_VIEWER_TOKEN", "edm-viewer-dev-token"),
        ws_poll_interval_sec=float(os.getenv("EDM_WS_POLL_INTERVAL_SEC", "0.5")),
        cors_origins=os.getenv(
            "EDM_CORS_ORIGINS",
            "http://localhost:5173,http://127.0.0.1:5173",
        ).split(","),
    )
