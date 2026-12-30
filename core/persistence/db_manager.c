#include "db_manager.h"
#include "../logging/logger.h"

#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct edm_db_manager {
    sqlite3 *conn;
    pthread_mutex_t lock;
};

static const char *g_migration_001_sql =
    "CREATE TABLE IF NOT EXISTS schema_migrations ("
    "  version INTEGER PRIMARY KEY,"
    "  name TEXT NOT NULL,"
    "  applied_at_ms INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS devices ("
    "  device_id TEXT PRIMARY KEY,"
    "  name TEXT NOT NULL,"
    "  device_type TEXT NOT NULL,"
    "  iface TEXT NOT NULL,"
    "  dev_path TEXT NOT NULL,"
    "  sysfs_path TEXT NOT NULL,"
    "  vendor TEXT NOT NULL,"
    "  model TEXT NOT NULL,"
    "  capabilities INTEGER NOT NULL DEFAULT 0,"
    "  last_state TEXT NOT NULL,"
    "  available INTEGER NOT NULL DEFAULT 0,"
    "  first_seen_ms INTEGER NOT NULL,"
    "  last_seen_ms INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS device_events ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  event_id INTEGER NOT NULL,"
    "  device_id TEXT,"
    "  event_type TEXT NOT NULL,"
    "  severity TEXT NOT NULL,"
    "  fault_type TEXT NOT NULL,"
    "  error_code INTEGER NOT NULL,"
    "  message TEXT NOT NULL,"
    "  created_at_ms INTEGER NOT NULL,"
    "  FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_device_events_dev_ts ON device_events(device_id, created_at_ms DESC);"
    "CREATE INDEX IF NOT EXISTS idx_device_events_sev_ts ON device_events(severity, created_at_ms DESC);"
    "CREATE TABLE IF NOT EXISTS health_metrics ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  device_id TEXT NOT NULL,"
    "  health_status TEXT NOT NULL,"
    "  lifecycle_state TEXT NOT NULL,"
    "  avg_latency_us INTEGER NOT NULL,"
    "  last_latency_us INTEGER NOT NULL,"
    "  success_count INTEGER NOT NULL,"
    "  failure_count INTEGER NOT NULL,"
    "  consecutive_failures INTEGER NOT NULL,"
    "  recorded_at_ms INTEGER NOT NULL,"
    "  FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_health_metrics_dev_ts ON health_metrics(device_id, recorded_at_ms DESC);"
    "CREATE TABLE IF NOT EXISTS recovery_logs ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  attempt_id INTEGER NOT NULL,"
    "  device_id TEXT NOT NULL,"
    "  trigger_fault TEXT NOT NULL,"
    "  strategy TEXT NOT NULL,"
    "  status TEXT NOT NULL,"
    "  attempt_number INTEGER NOT NULL,"
    "  backoff_ms INTEGER NOT NULL,"
    "  result_code INTEGER NOT NULL,"
    "  notes TEXT NOT NULL,"
    "  started_at_ms INTEGER NOT NULL,"
    "  finished_at_ms INTEGER NOT NULL,"
    "  FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_recovery_logs_dev_ts ON recovery_logs(device_id, started_at_ms DESC);"
    "CREATE TABLE IF NOT EXISTS device_configurations ("
    "  device_id TEXT PRIMARY KEY,"
    "  monitor_interval_ms INTEGER NOT NULL,"
    "  comm_timeout_ms INTEGER NOT NULL,"
    "  recovery_enabled INTEGER NOT NULL,"
    "  max_retry_attempts INTEGER NOT NULL,"
    "  recovery_base_backoff_ms INTEGER NOT NULL,"
    "  recovery_max_backoff_ms INTEGER NOT NULL,"
    "  recovery_jitter_pct INTEGER NOT NULL,"
    "  fault_threshold INTEGER NOT NULL,"
    "  updated_at_ms INTEGER NOT NULL,"
    "  FOREIGN KEY (device_id) REFERENCES devices(device_id) ON DELETE CASCADE"
    ");"
    "CREATE TABLE IF NOT EXISTS middleware_logs ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  level TEXT NOT NULL,"
    "  module TEXT NOT NULL,"
    "  device_id TEXT,"
    "  error_code INTEGER NOT NULL,"
    "  message TEXT NOT NULL,"
    "  created_at_ms INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_middleware_logs_ts ON middleware_logs(created_at_ms DESC);";

static edm_err_t exec_sql(sqlite3 *conn, const char *sql)
{
    char *errmsg = NULL;
    int rc = sqlite3_exec(conn, sql, NULL, NULL, &errmsg);
    if (rc != SQLITE_OK) {
        EDM_LOG_ERR("db", NULL, EDM_ERR_IO, "SQLite error: %s",
                    errmsg ? errmsg : sqlite3_errmsg(conn));
        sqlite3_free(errmsg);
        return EDM_ERR_IO;
    }
    return EDM_OK;
}

static edm_err_t apply_migrations_locked(edm_db_manager_t *db)
{
    edm_err_t err = exec_sql(db->conn,
        "CREATE TABLE IF NOT EXISTS schema_migrations ("
        "  version INTEGER PRIMARY KEY,"
        "  name TEXT NOT NULL,"
        "  applied_at_ms INTEGER NOT NULL"
        ");");
    if (err != EDM_OK) {
        return err;
    }

    int cur_ver = 0;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, "SELECT COALESCE(MAX(version), 0) FROM schema_migrations;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            cur_ver = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }

    if (cur_ver < 1) {
        if (exec_sql(db->conn, "BEGIN IMMEDIATE;") != EDM_OK) {
            return EDM_ERR_IO;
        }
        if (exec_sql(db->conn, g_migration_001_sql) != EDM_OK) {
            (void)exec_sql(db->conn, "ROLLBACK;");
            return EDM_ERR_IO;
        }

        const char *ins_mig =
            "INSERT INTO schema_migrations (version, name, applied_at_ms) VALUES (1, '001_init', ?);";
        if (sqlite3_prepare_v2(db->conn, ins_mig, -1, &stmt, NULL) != SQLITE_OK) {
            (void)exec_sql(db->conn, "ROLLBACK;");
            return EDM_ERR_IO;
        }
        sqlite3_bind_int64(stmt, 1, edm_timestamp_now().wall_ms);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            (void)exec_sql(db->conn, "ROLLBACK;");
            return EDM_ERR_IO;
        }
        if (exec_sql(db->conn, "COMMIT;") != EDM_OK) {
            (void)exec_sql(db->conn, "ROLLBACK;");
            return EDM_ERR_IO;
        }
    }

    return EDM_OK;
}

edm_err_t edm_db_open(const char *db_path, edm_db_manager_t **out_db)
{
    if (!db_path || db_path[0] == '\0' || !out_db) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_db_manager_t *db = calloc(1, sizeof(*db));
    if (!db) {
        return EDM_ERR_NO_MEM;
    }
    if (pthread_mutex_init(&db->lock, NULL) != 0) {
        free(db);
        return EDM_ERR_INTERNAL;
    }

    int rc = sqlite3_open_v2(db_path, &db->conn,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                             NULL);
    if (rc != SQLITE_OK) {
        EDM_LOG_ERR("db", NULL, EDM_ERR_IO, "sqlite3_open_v2(%s) failed: %s",
                    db_path, db->conn ? sqlite3_errmsg(db->conn) : "oom");
        if (db->conn) {
            sqlite3_close(db->conn);
        }
        pthread_mutex_destroy(&db->lock);
        free(db);
        return EDM_ERR_IO;
    }

    sqlite3_busy_timeout(db->conn, 3000);
    (void)exec_sql(db->conn, "PRAGMA journal_mode = WAL;");
    (void)exec_sql(db->conn, "PRAGMA synchronous = NORMAL;");
    if (exec_sql(db->conn, "PRAGMA foreign_keys = ON;") != EDM_OK ||
        apply_migrations_locked(db) != EDM_OK) {
        sqlite3_close(db->conn);
        pthread_mutex_destroy(&db->lock);
        free(db);
        return EDM_ERR_IO;
    }

    EDM_LOG_INFO("db", NULL, "Opened SQLite database path=%s (WAL, FK enabled)", db_path);
    *out_db = db;
    return EDM_OK;
}

void edm_db_close(edm_db_manager_t *db)
{
    if (!db) {
        return;
    }
    pthread_mutex_lock(&db->lock);
    if (db->conn) {
        sqlite3_close(db->conn);
        db->conn = NULL;
    }
    pthread_mutex_unlock(&db->lock);
    pthread_mutex_destroy(&db->lock);
    free(db);
}

edm_err_t edm_db_upsert_device(edm_db_manager_t *db, const edm_device_snapshot_t *snap)
{
    if (!db || !snap || snap->device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    const char *sql =
        "INSERT INTO devices (device_id, name, device_type, iface, dev_path, sysfs_path,"
        "  vendor, model, capabilities, last_state, available, first_seen_ms, last_seen_ms) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(device_id) DO UPDATE SET "
        "  name=excluded.name, device_type=excluded.device_type, iface=excluded.iface,"
        "  dev_path=excluded.dev_path, sysfs_path=excluded.sysfs_path,"
        "  vendor=excluded.vendor, model=excluded.model, capabilities=excluded.capabilities,"
        "  last_state=excluded.last_state, available=excluded.available,"
        "  last_seen_ms=excluded.last_seen_ms;";

    int64_t now_ms = edm_timestamp_now().wall_ms;

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    sqlite3_bind_text(stmt, 1, snap->device_id, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, snap->name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, edm_device_type_str(snap->type), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 4, edm_iface_type_str(snap->iface), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, snap->dev_path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, snap->sysfs_path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, snap->vendor, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, snap->model, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 9, (sqlite3_int64)snap->capabilities);
    sqlite3_bind_text(stmt, 10, edm_lifecycle_state_str(snap->state), -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 11, snap->available ? 1 : 0);
    sqlite3_bind_int64(stmt, 12, now_ms);
    sqlite3_bind_int64(stmt, 13, now_ms);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);

    return (rc == SQLITE_DONE) ? EDM_OK : EDM_ERR_IO;
}

edm_err_t edm_db_insert_event(edm_db_manager_t *db, const edm_event_t *evt)
{
    if (!db || !evt) {
        return EDM_ERR_INVALID_ARG;
    }

    const char *sql =
        "INSERT INTO device_events (event_id, device_id, event_type, severity, fault_type,"
        "  error_code, message, created_at_ms) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?);";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)evt->event_id);
    if (evt->device_id[0] != '\0') {
        sqlite3_bind_text(stmt, 2, evt->device_id, -1, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 2);
    }
    sqlite3_bind_text(stmt, 3, edm_event_type_str(evt->type), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 4, edm_event_severity_str(evt->severity), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, edm_fault_type_str(evt->fault_type), -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 6, (int)evt->error_code);
    sqlite3_bind_text(stmt, 7, evt->message, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 8, evt->timestamp.wall_ms > 0 ? evt->timestamp.wall_ms : edm_timestamp_now().wall_ms);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);

    return (rc == SQLITE_DONE) ? EDM_OK : EDM_ERR_IO;
}

edm_err_t edm_db_insert_health_metric(edm_db_manager_t *db, const edm_health_metrics_t *m)
{
    if (!db || !m || m->device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    const char *sql =
        "INSERT INTO health_metrics (device_id, health_status, lifecycle_state, avg_latency_us,"
        "  last_latency_us, success_count, failure_count, consecutive_failures, recorded_at_ms) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?);";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    sqlite3_bind_text(stmt, 1, m->device_id, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, edm_health_status_str(m->status), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, edm_lifecycle_state_str(m->state), -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)m->avg_latency_us);
    sqlite3_bind_int64(stmt, 5, (sqlite3_int64)m->last_latency_us);
    sqlite3_bind_int64(stmt, 6, (sqlite3_int64)m->success_count);
    sqlite3_bind_int64(stmt, 7, (sqlite3_int64)m->failure_count);
    sqlite3_bind_int(stmt, 8, (int)m->consecutive_failures);
    sqlite3_bind_int64(stmt, 9, edm_timestamp_now().wall_ms);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);

    return (rc == SQLITE_DONE) ? EDM_OK : EDM_ERR_IO;
}

edm_err_t edm_db_insert_recovery(edm_db_manager_t *db, const edm_recovery_record_t *rec)
{
    if (!db || !rec || rec->device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    const char *sql =
        "INSERT INTO recovery_logs (attempt_id, device_id, trigger_fault, strategy, status,"
        "  attempt_number, backoff_ms, result_code, notes, started_at_ms, finished_at_ms) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)rec->attempt_id);
    sqlite3_bind_text(stmt, 2, rec->device_id, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, edm_fault_type_str(rec->trigger_fault), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 4, edm_recovery_strategy_str(rec->strategy), -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, edm_recovery_status_str(rec->status), -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 6, (int)rec->attempt_number);
    sqlite3_bind_int(stmt, 7, (int)rec->backoff_ms);
    sqlite3_bind_int(stmt, 8, (int)rec->result_code);
    sqlite3_bind_text(stmt, 9, rec->notes, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 10, rec->started_at.wall_ms);
    sqlite3_bind_int64(stmt, 11, rec->finished_at.wall_ms);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);

    return (rc == SQLITE_DONE) ? EDM_OK : EDM_ERR_IO;
}

edm_err_t edm_db_save_device_config(edm_db_manager_t *db,
                                    const char *device_id,
                                    const edm_device_policy_config_t *p)
{
    if (!db || !device_id || device_id[0] == '\0' || !p) {
        return EDM_ERR_INVALID_ARG;
    }

    const char *sql =
        "INSERT INTO device_configurations (device_id, monitor_interval_ms, comm_timeout_ms,"
        "  recovery_enabled, max_retry_attempts, recovery_base_backoff_ms, recovery_max_backoff_ms,"
        "  recovery_jitter_pct, fault_threshold, updated_at_ms) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(device_id) DO UPDATE SET "
        "  monitor_interval_ms=excluded.monitor_interval_ms,"
        "  comm_timeout_ms=excluded.comm_timeout_ms,"
        "  recovery_enabled=excluded.recovery_enabled,"
        "  max_retry_attempts=excluded.max_retry_attempts,"
        "  recovery_base_backoff_ms=excluded.recovery_base_backoff_ms,"
        "  recovery_max_backoff_ms=excluded.recovery_max_backoff_ms,"
        "  recovery_jitter_pct=excluded.recovery_jitter_pct,"
        "  fault_threshold=excluded.fault_threshold,"
        "  updated_at_ms=excluded.updated_at_ms;";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    sqlite3_bind_text(stmt, 1, device_id, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, p->monitor_interval_ms);
    sqlite3_bind_int64(stmt, 3, p->comm_timeout_ms);
    sqlite3_bind_int(stmt, 4, p->recovery_enabled ? 1 : 0);
    sqlite3_bind_int64(stmt, 5, p->max_retry_attempts);
    sqlite3_bind_int64(stmt, 6, p->recovery_base_backoff_ms);
    sqlite3_bind_int64(stmt, 7, p->recovery_max_backoff_ms);
    sqlite3_bind_int(stmt, 8, p->recovery_jitter_pct);
    sqlite3_bind_int64(stmt, 9, p->fault_threshold);
    sqlite3_bind_int64(stmt, 10, edm_timestamp_now().wall_ms);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);

    return (rc == SQLITE_DONE) ? EDM_OK : EDM_ERR_IO;
}

edm_err_t edm_db_load_device_config(edm_db_manager_t *db,
                                    const char *device_id,
                                    edm_device_policy_config_t *out_policy)
{
    if (!db || !device_id || device_id[0] == '\0' || !out_policy) {
        return EDM_ERR_INVALID_ARG;
    }

    const char *sql =
        "SELECT monitor_interval_ms, comm_timeout_ms, recovery_enabled, max_retry_attempts,"
        "  recovery_base_backoff_ms, recovery_max_backoff_ms, recovery_jitter_pct, fault_threshold "
        "FROM device_configurations WHERE device_id = ?;";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }
    sqlite3_bind_text(stmt, 1, device_id, -1, SQLITE_TRANSIENT);

    edm_err_t err = EDM_ERR_NOT_FOUND;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out_policy->monitor_interval_ms = (uint32_t)sqlite3_column_int64(stmt, 0);
        out_policy->comm_timeout_ms = (uint32_t)sqlite3_column_int64(stmt, 1);
        out_policy->recovery_enabled = (sqlite3_column_int(stmt, 2) != 0);
        out_policy->max_retry_attempts = (uint32_t)sqlite3_column_int64(stmt, 3);
        out_policy->recovery_base_backoff_ms = (uint32_t)sqlite3_column_int64(stmt, 4);
        out_policy->recovery_max_backoff_ms = (uint32_t)sqlite3_column_int64(stmt, 5);
        out_policy->recovery_jitter_pct = (uint8_t)sqlite3_column_int(stmt, 6);
        out_policy->fault_threshold = (uint32_t)sqlite3_column_int64(stmt, 7);
        err = EDM_OK;
    }

    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);
    return err;
}

edm_err_t edm_db_insert_middleware_log(edm_db_manager_t *db,
                                       const char *level,
                                       const char *module,
                                       const char *device_id,
                                       int32_t error_code,
                                       const char *message)
{
    if (!db || !level || !module || !message) {
        return EDM_ERR_INVALID_ARG;
    }

    const char *sql =
        "INSERT INTO middleware_logs (level, module, device_id, error_code, message, created_at_ms) "
        "VALUES (?, ?, ?, ?, ?, ?);";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    sqlite3_bind_text(stmt, 1, level, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, module, -1, SQLITE_TRANSIENT);
    if (device_id && device_id[0] != '\0') {
        sqlite3_bind_text(stmt, 3, device_id, -1, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 3);
    }
    sqlite3_bind_int(stmt, 4, (int)error_code);
    sqlite3_bind_text(stmt, 5, message, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 6, edm_timestamp_now().wall_ms);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);

    return (rc == SQLITE_DONE) ? EDM_OK : EDM_ERR_IO;
}

static void col_copy(char *dst, size_t dst_sz, sqlite3_stmt *stmt, int col)
{
    const unsigned char *txt = sqlite3_column_text(stmt, col);
    if (!txt) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, dst_sz, "%s", (const char *)txt);
}

edm_err_t edm_db_query_events(edm_db_manager_t *db,
                              const char *device_id,
                              edm_db_event_row_t *out_rows,
                              size_t max_rows,
                              size_t *out_count)
{
    if (!db || !out_count || (max_rows > 0 && !out_rows)) {
        return EDM_ERR_INVALID_ARG;
    }

    *out_count = 0;
    if (max_rows == 0) {
        return EDM_OK;
    }

    bool filter = (device_id && device_id[0] != '\0');
    const char *sql = filter
        ? "SELECT event_id, COALESCE(device_id,''), event_type, severity, fault_type,"
          "  error_code, message, created_at_ms "
          "FROM device_events WHERE device_id = ? ORDER BY id DESC LIMIT ?;"
        : "SELECT event_id, COALESCE(device_id,''), event_type, severity, fault_type,"
          "  error_code, message, created_at_ms "
          "FROM device_events ORDER BY id DESC LIMIT ?;";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    if (filter) {
        sqlite3_bind_text(stmt, 1, device_id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 2, (int)max_rows);
    } else {
        sqlite3_bind_int(stmt, 1, (int)max_rows);
    }

    size_t n = 0;
    while (n < max_rows && sqlite3_step(stmt) == SQLITE_ROW) {
        edm_db_event_row_t *r = &out_rows[n++];
        memset(r, 0, sizeof(*r));
        r->event_id = (uint64_t)sqlite3_column_int64(stmt, 0);
        col_copy(r->device_id, sizeof(r->device_id), stmt, 1);
        col_copy(r->event_type, sizeof(r->event_type), stmt, 2);
        col_copy(r->severity, sizeof(r->severity), stmt, 3);
        col_copy(r->fault_type, sizeof(r->fault_type), stmt, 4);
        r->error_code = (int32_t)sqlite3_column_int(stmt, 5);
        col_copy(r->message, sizeof(r->message), stmt, 6);
        r->created_at_ms = sqlite3_column_int64(stmt, 7);
    }

    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);
    *out_count = n;
    return EDM_OK;
}

edm_err_t edm_db_query_recovery_history(edm_db_manager_t *db,
                                        const char *device_id,
                                        edm_db_recovery_row_t *out_rows,
                                        size_t max_rows,
                                        size_t *out_count)
{
    if (!db || !out_count || (max_rows > 0 && !out_rows)) {
        return EDM_ERR_INVALID_ARG;
    }

    *out_count = 0;
    if (max_rows == 0) {
        return EDM_OK;
    }

    bool filter = (device_id && device_id[0] != '\0');
    const char *sql = filter
        ? "SELECT attempt_id, device_id, trigger_fault, strategy, status, attempt_number,"
          "  backoff_ms, result_code, notes, started_at_ms, finished_at_ms "
          "FROM recovery_logs WHERE device_id = ? ORDER BY id DESC LIMIT ?;"
        : "SELECT attempt_id, device_id, trigger_fault, strategy, status, attempt_number,"
          "  backoff_ms, result_code, notes, started_at_ms, finished_at_ms "
          "FROM recovery_logs ORDER BY id DESC LIMIT ?;";

    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    if (filter) {
        sqlite3_bind_text(stmt, 1, device_id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 2, (int)max_rows);
    } else {
        sqlite3_bind_int(stmt, 1, (int)max_rows);
    }

    size_t n = 0;
    while (n < max_rows && sqlite3_step(stmt) == SQLITE_ROW) {
        edm_db_recovery_row_t *r = &out_rows[n++];
        memset(r, 0, sizeof(*r));
        r->attempt_id = (uint64_t)sqlite3_column_int64(stmt, 0);
        col_copy(r->device_id, sizeof(r->device_id), stmt, 1);
        col_copy(r->trigger_fault, sizeof(r->trigger_fault), stmt, 2);
        col_copy(r->strategy, sizeof(r->strategy), stmt, 3);
        col_copy(r->status, sizeof(r->status), stmt, 4);
        r->attempt_number = (uint32_t)sqlite3_column_int(stmt, 5);
        r->backoff_ms = (uint32_t)sqlite3_column_int(stmt, 6);
        r->result_code = (int32_t)sqlite3_column_int(stmt, 7);
        col_copy(r->notes, sizeof(r->notes), stmt, 8);
        r->started_at_ms = sqlite3_column_int64(stmt, 9);
        r->finished_at_ms = sqlite3_column_int64(stmt, 10);
    }

    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->lock);
    *out_count = n;
    return EDM_OK;
}

edm_err_t edm_db_prune_older_than(edm_db_manager_t *db, int64_t cutoff_wall_ms)
{
    if (!db) {
        return EDM_ERR_INVALID_ARG;
    }

    static const char *const queries[] = {
        "DELETE FROM device_events WHERE created_at_ms < ?;",
        "DELETE FROM health_metrics WHERE recorded_at_ms < ?;",
        "DELETE FROM recovery_logs WHERE finished_at_ms < ?;",
        "DELETE FROM middleware_logs WHERE created_at_ms < ?;"
    };

    pthread_mutex_lock(&db->lock);
    if (exec_sql(db->conn, "BEGIN IMMEDIATE;") != EDM_OK) {
        pthread_mutex_unlock(&db->lock);
        return EDM_ERR_IO;
    }

    for (size_t i = 0; i < sizeof(queries) / sizeof(queries[0]); ++i) {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db->conn, queries[i], -1, &stmt, NULL) != SQLITE_OK) {
            (void)exec_sql(db->conn, "ROLLBACK;");
            pthread_mutex_unlock(&db->lock);
            return EDM_ERR_IO;
        }
        sqlite3_bind_int64(stmt, 1, cutoff_wall_ms);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            (void)exec_sql(db->conn, "ROLLBACK;");
            pthread_mutex_unlock(&db->lock);
            return EDM_ERR_IO;
        }
    }

    edm_err_t err = exec_sql(db->conn, "COMMIT;");
    pthread_mutex_unlock(&db->lock);
    return err;
}

int edm_db_schema_version(edm_db_manager_t *db)
{
    if (!db) {
        return -1;
    }

    int ver = 0;
    pthread_mutex_lock(&db->lock);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db->conn, "SELECT COALESCE(MAX(version), 0) FROM schema_migrations;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            ver = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&db->lock);
    return ver;
}
