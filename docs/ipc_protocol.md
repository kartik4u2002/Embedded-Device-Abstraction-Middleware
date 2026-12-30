# Unix Domain Socket IPC Protocol

## 1. Transport & Framing

- **Socket type**: `AF_UNIX`, `SOCK_STREAM` (default path `/tmp/edm-daemon.sock`, configurable via `ipc_socket_path`).
- **Permissions**: Least-privilege POSIX mode (default `0660` via `chmod()`).
- **Wire Framing**:
  ```text
  +---------------------------+----------------------------------------+
  | 4-byte uint32 (big-endian)| N bytes UTF-8 JSON payload             |
  +---------------------------+----------------------------------------+
  ```
- **Limits**: `1 <= N <= max_frame_bytes` (default `262144` bytes / 256 KiB). Frames exceeding the limit are rejected and the connection is closed.
- **Partial Reads**: Both server and client use stateful/looped `read_exact` and `write_exact` handling `EINTR`, `EAGAIN`, and split TCP/UDS segments.

## 2. Request Envelope

```json
{
  "request_id": "req-1",
  "command": "GET_DEVICE",
  "device_id": "tty-ttyS0"
}
```

## 3. Response Envelope

Success:
```json
{
  "request_id": "req-1",
  "ok": true,
  "data": { ... }
}
```

Error:
```json
{
  "request_id": "req-1",
  "ok": false,
  "error_code": -3,
  "error": "Not found"
}
```

## 4. Supported Commands

| Command | Required Fields | Optional Fields | Description |
| :--- | :--- | :--- | :--- |
| `LIST_DEVICES` | — | — | Live in-memory device snapshots |
| `GET_DEVICE` | `device_id` | — | Single device snapshot + policy config |
| `GET_DEVICE_HEALTH` | `device_id` | — | Latency, counters, freshness, health status |
| `GET_DEVICE_EVENTS` | — | `device_id`, `limit` | Historical events (SQLite / ring buffer) |
| `GET_SYSTEM_HEALTH` | — | — | Daemon uptime, `/proc` CPU/RSS/threads, queue stats |
| `GET_RECOVERY_HISTORY` | — | `device_id`, `limit` | Recovery attempt history + recent faults |
| `RESET_DEVICE` | `device_id` | — | Trigger synchronous manual device reset |
| `UPDATE_DEVICE_CONFIG` | `device_id`, `config` | — | Validate, apply live, and persist device policy |
