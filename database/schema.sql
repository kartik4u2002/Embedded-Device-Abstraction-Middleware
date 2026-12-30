-- Embedded Device Abstraction and Management Middleware
-- Normalized SQLite Schema (Version 1)
-- Note: SQLite stores historical records & persisted configurations only.
--       The live active device registry remains in C daemon memory.

PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS schema_migrations (
    version     INTEGER PRIMARY KEY,
    name        TEXT NOT NULL,
    applied_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS devices (
    device_id       TEXT PRIMARY KEY,
    name            TEXT NOT NULL,
    device_type     TEXT NOT NULL,
    iface           TEXT NOT NULL,
    dev_path        TEXT NOT NULL,
    sysfs_path      TEXT NOT NULL,
    vendor          TEXT NOT NULL,
    model           TEXT NOT NULL,
    capabilities    INTEGER NOT NULL DEFAULT 0,
    last_state      TEXT NOT NULL,
    available       INTEGER NOT NULL DEFAULT 0,
    first_seen_ms   INTEGER NOT NULL,
    last_seen_ms    INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS device_events (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    event_id        INTEGER NOT NULL,
    device_id       TEXT,
    event_type      TEXT NOT NULL,
    severity        TEXT NOT NULL,
    fault_type      TEXT NOT NULL,
    error_code      INTEGER NOT NULL,
    message         TEXT NOT NULL,
    created_at_ms   INTEGER NOT NULL,
    FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_device_events_dev_ts
    ON device_events(device_id, created_at_ms DESC);
CREATE INDEX IF NOT EXISTS idx_device_events_sev_ts
    ON device_events(severity, created_at_ms DESC);

CREATE TABLE IF NOT EXISTS health_metrics (
    id                   INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id            TEXT NOT NULL,
    health_status        TEXT NOT NULL,
    lifecycle_state      TEXT NOT NULL,
    avg_latency_us       INTEGER NOT NULL,
    last_latency_us      INTEGER NOT NULL,
    success_count        INTEGER NOT NULL,
    failure_count        INTEGER NOT NULL,
    consecutive_failures INTEGER NOT NULL,
    recorded_at_ms       INTEGER NOT NULL,
    FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_health_metrics_dev_ts
    ON health_metrics(device_id, recorded_at_ms DESC);

CREATE TABLE IF NOT EXISTS recovery_logs (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    attempt_id      INTEGER NOT NULL,
    device_id       TEXT NOT NULL,
    trigger_fault   TEXT NOT NULL,
    strategy        TEXT NOT NULL,
    status          TEXT NOT NULL,
    attempt_number  INTEGER NOT NULL,
    backoff_ms      INTEGER NOT NULL,
    result_code     INTEGER NOT NULL,
    notes           TEXT NOT NULL,
    started_at_ms   INTEGER NOT NULL,
    finished_at_ms  INTEGER NOT NULL,
    FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_recovery_logs_dev_ts
    ON recovery_logs(device_id, started_at_ms DESC);

CREATE TABLE IF NOT EXISTS device_configurations (
    device_id                TEXT PRIMARY KEY,
    monitor_interval_ms      INTEGER NOT NULL,
    comm_timeout_ms          INTEGER NOT NULL,
    recovery_enabled         INTEGER NOT NULL,
    max_retry_attempts       INTEGER NOT NULL,
    recovery_base_backoff_ms INTEGER NOT NULL,
    recovery_max_backoff_ms  INTEGER NOT NULL,
    recovery_jitter_pct      INTEGER NOT NULL,
    fault_threshold          INTEGER NOT NULL,
    updated_at_ms            INTEGER NOT NULL,
    FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS middleware_logs (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    level           TEXT NOT NULL,
    module          TEXT NOT NULL,
    device_id       TEXT,
    error_code      INTEGER NOT NULL,
    message         TEXT NOT NULL,
    created_at_ms   INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_middleware_logs_ts
    ON middleware_logs(created_at_ms DESC);
