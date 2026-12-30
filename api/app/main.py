import logging
import time

from fastapi import FastAPI, Request
from fastapi.middleware.cors import CORSMiddleware

from api.app.config import get_settings
from api.routes.devices import router as devices_router
from api.routes.system import router as system_router
from api.routes.ws import router as ws_router

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
)
logger = logging.getLogger("edm.api")


def create_app() -> FastAPI:
    settings = get_settings()

    app = FastAPI(
        title="Embedded Device Manager API",
        version="0.1.0",
        description=(
            "Management gateway bridging the C-based Embedded Device Middleware Daemon "
            "(edm-daemon) over framed Unix Domain Sockets to REST and WebSocket clients."
        ),
    )

    app.add_middleware(
        CORSMiddleware,
        allow_origins=settings.cors_origins,
        allow_credentials=True,
        allow_methods=["*"],
        allow_headers=["*"],
    )

    @app.middleware("http")
    async def log_requests(request: Request, call_next):
        t0 = time.monotonic()
        response = await call_next(request)
        dt_ms = (time.monotonic() - t0) * 1000.0
        logger.info("%s %s -> %d (%.1fms)", request.method, request.url.path, response.status_code, dt_ms)
        return response

    app.include_router(system_router)
    app.include_router(devices_router)
    app.include_router(ws_router)
    return app


app = create_app()
