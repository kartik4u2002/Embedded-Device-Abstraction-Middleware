import os
import subprocess
import tempfile
import time

import pytest
from fastapi.testclient import TestClient

from api.app.main import create_app


@pytest.fixture(scope="module")
def live_daemon_env():
    with tempfile.TemporaryDirectory(prefix="edm_api_test_") as tmpdir:
        sock_path = os.path.join(tmpdir, "edm.sock")
        db_path = os.path.join(tmpdir, "edm.db")
        daemon_bin = os.path.abspath("build/edm-daemon")

        proc = subprocess.Popen(
            [daemon_bin, "-f", "-S", sock_path, "-D", db_path],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

        # Wait up to 3 seconds for the UDS socket to appear
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            if os.path.exists(sock_path):
                break
            if proc.poll() is not None:
                out, err = proc.communicate()
                raise RuntimeError(f"edm-daemon exited early: {err.decode()}")
            time.sleep(0.05)

        assert os.path.exists(sock_path), "C daemon UDS socket did not appear"
        time.sleep(0.2)

        prev_sock = os.environ.get("EDM_SOCKET_PATH")
        prev_poll = os.environ.get("EDM_WS_POLL_INTERVAL_SEC")
        os.environ["EDM_SOCKET_PATH"] = sock_path
        os.environ["EDM_WS_POLL_INTERVAL_SEC"] = "0.1"

        try:
            yield sock_path, db_path
        finally:
            if prev_sock is None:
                os.environ.pop("EDM_SOCKET_PATH", None)
            else:
                os.environ["EDM_SOCKET_PATH"] = prev_sock
            if prev_poll is None:
                os.environ.pop("EDM_WS_POLL_INTERVAL_SEC", None)
            else:
                os.environ["EDM_WS_POLL_INTERVAL_SEC"] = prev_poll

            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()


def test_gateway_and_devices_crud_over_live_ipc(live_daemon_env):
    app = create_app()
    client = TestClient(app)

    hz = client.get("/api/healthz")
    assert hz.status_code == 200
    assert hz.json()["daemon_connected"] is True

    devs = client.get("/api/devices")
    assert devs.status_code == 200
    body = devs.json()
    assert body["count"] >= 1
    dev_id = body["devices"][0]["device_id"]

    detail = client.get(f"/api/devices/{dev_id}")
    assert detail.status_code == 200
    assert detail.json()["device"]["device_id"] == dev_id

    missing = client.get("/api/devices/does-not-exist")
    assert missing.status_code == 404

    health = client.get(f"/api/devices/{dev_id}/health")
    assert health.status_code == 200
    assert health.json()["device_id"] == dev_id

    evts = client.get(f"/api/devices/{dev_id}/events")
    assert evts.status_code == 200
    assert isinstance(evts.json()["events"], list)

    sys_h = client.get("/api/system/health")
    assert sys_h.status_code == 200
    assert sys_h.json()["daemon_status"] == "RUNNING"

    sys_m = client.get("/api/system/metrics")
    assert sys_m.status_code == 200
    assert sys_m.json()["system"]["total_devices"] >= 1


def test_auth_validation_and_management_actions(live_daemon_env):
    app = create_app()
    client = TestClient(app)
    dev_id = client.get("/api/devices").json()["devices"][0]["device_id"]

    # Missing token -> 401
    r_no_auth = client.post(f"/api/devices/{dev_id}/reset")
    assert r_no_auth.status_code == 401

    # Bad token -> 401
    r_bad_auth = client.post(
        f"/api/devices/{dev_id}/reset",
        headers={"Authorization": "Bearer wrong-token"},
    )
    assert r_bad_auth.status_code == 401

    # Viewer token -> 403 Forbidden
    r_viewer = client.post(
        f"/api/devices/{dev_id}/reset",
        headers={"Authorization": "Bearer edm-viewer-dev-token"},
    )
    assert r_viewer.status_code == 403

    # Pydantic validation rejects out-of-range interval -> 422
    r_bad_cfg = client.post(
        f"/api/devices/{dev_id}/configure",
        headers={"Authorization": "Bearer edm-admin-dev-token"},
        json={"monitor_interval_ms": 5},
    )
    assert r_bad_cfg.status_code == 422

    # Valid configure with admin token -> 200 and persisted in daemon
    r_cfg = client.post(
        f"/api/devices/{dev_id}/configure",
        headers={"Authorization": "Bearer edm-admin-dev-token"},
        json={"monitor_interval_ms": 1500, "max_retry_attempts": 5},
    )
    assert r_cfg.status_code == 200
    assert r_cfg.json()["monitor_interval_ms"] == 1500
    assert r_cfg.json()["max_retry_attempts"] == 5

    detail = client.get(f"/api/devices/{dev_id}").json()
    assert detail["config"]["monitor_interval_ms"] == 1500

    # Admin reset -> 200 and recorded in recovery history
    r_reset = client.post(
        f"/api/devices/{dev_id}/reset",
        headers={"Authorization": "Bearer edm-admin-dev-token"},
    )
    assert r_reset.status_code == 200
    assert r_reset.json()["device_id"] == dev_id

    rec_hist = client.get(f"/api/devices/{dev_id}/recovery")
    assert rec_hist.status_code == 200
    assert len(rec_hist.json()["records"]) >= 1


def test_websocket_real_time_event_stream(live_daemon_env):
    app = create_app()
    client = TestClient(app)
    dev_id = client.get("/api/devices").json()["devices"][0]["device_id"]

    with client.websocket_connect("/ws/events") as ws:
        snap = ws.receive_json()
        assert snap["kind"] == "snapshot"
        assert len(snap["devices"]) >= 1

        # Trigger a live configuration change while WS is open
        r_cfg = client.post(
            f"/api/devices/{dev_id}/configure",
            headers={"Authorization": "Bearer edm-admin-dev-token"},
            json={"monitor_interval_ms": 1800},
        )
        assert r_cfg.status_code == 200

        seen_config_event = False
        for _ in range(15):
            msg = ws.receive_json()
            if msg.get("kind") == "event" and msg["event"]["event_type"] == "CONFIG_CHANGED":
                seen_config_event = True
                break
        assert seen_config_event


def test_unavailable_daemon_returns_503():
    prev = os.environ.get("EDM_SOCKET_PATH")
    os.environ["EDM_SOCKET_PATH"] = "/tmp/edm_nonexistent_socket_999.sock"
    try:
        app = create_app()
        client = TestClient(app)
        resp = client.get("/api/devices")
        assert resp.status_code == 503
    finally:
        if prev is None:
            os.environ.pop("EDM_SOCKET_PATH", None)
        else:
            os.environ["EDM_SOCKET_PATH"] = prev
