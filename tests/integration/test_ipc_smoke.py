import json
import socket
import sqlite3
import struct
import sys


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("Socket closed prematurely")
        buf.extend(chunk)
    return bytes(buf)


def request(sock_path: str, payload: dict) -> dict:
    raw = json.dumps(payload).encode("utf-8")
    frame = struct.pack(">I", len(raw)) + raw
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(3.0)
        s.connect(sock_path)
        s.sendall(frame)
        hdr = recv_exact(s, 4)
        (resp_len,) = struct.unpack(">I", hdr)
        body = recv_exact(s, resp_len)
        return json.loads(body.decode("utf-8"))


if __name__ == "__main__":
    sock_path = sys.argv[1] if len(sys.argv) > 1 else "/tmp/edm_p7_live.sock"
    db_path = sys.argv[2] if len(sys.argv) > 2 else ""
    r1 = request(sock_path, {"request_id": "smoke-1", "command": "LIST_DEVICES"})
    assert r1["ok"] is True
    r2 = request(sock_path, {"request_id": "smoke-2", "command": "GET_SYSTEM_HEALTH"})
    assert r2["ok"] is True
    r3 = request(sock_path, {"request_id": "smoke-3", "command": "GET_DEVICE_EVENTS"})
    assert r3["ok"] is True
    if db_path:
        con = sqlite3.connect(db_path)
        devs = con.execute("SELECT COUNT(*) FROM devices").fetchone()[0]
        evts = con.execute("SELECT COUNT(*) FROM device_events").fetchone()[0]
        ver = con.execute("SELECT MAX(version) FROM schema_migrations").fetchone()[0]
        con.close()
        print(f"IPC+SQLite smoke OK: live_devices={r1['data']['count']} active={r2['data']['active_devices']} rss_kb={r2['data']['rss_memory_kb']} db_ver={ver} db_devices={devs} db_events={evts}")
    else:
        print(f"IPC smoke OK: devices={r1['data']['count']} active={r2['data']['active_devices']} rss_kb={r2['data']['rss_memory_kb']}")
