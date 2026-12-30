#ifndef EDM_DB_MANAGER_H
#define EDM_DB_MANAGER_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../config/config_manager.h"
#include "../events/event_engine.h"
#include "../monitoring/health_monitor.h"
#include "../recovery/recovery_engine.h"
#include "../registry/device_registry.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file db_manager.h
 * @brief Thread-safe SQLite persistence manager (WAL mode, FKs, migrations).
 *        Persists historical metadata, events, health samples, recovery logs,
 *        and per-device configurations without replacing the live registry.
 */

typedef struct {
    uint64_t event_id;
    char device_id[EDM_MAX_ID_LEN];
    char event_type[48];
    char severity[16];
    char fault_type[48];
    int32_t error_code;
    char message[EDM_MAX_REASON_LEN];
    int64_t created_at_ms;
} edm_db_event_row_t;

typedef struct {
    uint64_t attempt_id;
    char device_id[EDM_MAX_ID_LEN];
    char trigger_fault[48];
    char strategy[32];
    char status[24];
    uint32_t attempt_number;
    uint32_t backoff_ms;
    int32_t result_code;
    char notes[EDM_MAX_REASON_LEN];
    int64_t started_at_ms;
    int64_t finished_at_ms;
} edm_db_recovery_row_t;

typedef struct edm_db_manager edm_db_manager_t;

edm_err_t edm_db_open(const char *db_path, edm_db_manager_t **out_db);
void edm_db_close(edm_db_manager_t *db);

edm_err_t edm_db_upsert_device(edm_db_manager_t *db, const edm_device_snapshot_t *snap);
edm_err_t edm_db_insert_event(edm_db_manager_t *db, const edm_event_t *evt);
edm_err_t edm_db_insert_health_metric(edm_db_manager_t *db, const edm_health_metrics_t *metrics);
edm_err_t edm_db_insert_recovery(edm_db_manager_t *db, const edm_recovery_record_t *rec);

edm_err_t edm_db_save_device_config(edm_db_manager_t *db,
                                    const char *device_id,
                                    const edm_device_policy_config_t *policy);

edm_err_t edm_db_load_device_config(edm_db_manager_t *db,
                                    const char *device_id,
                                    edm_device_policy_config_t *out_policy);

edm_err_t edm_db_insert_middleware_log(edm_db_manager_t *db,
                                       const char *level,
                                       const char *module,
                                       const char *device_id,
                                       int32_t error_code,
                                       const char *message);

edm_err_t edm_db_query_events(edm_db_manager_t *db,
                              const char *device_id,
                              edm_db_event_row_t *out_rows,
                              size_t max_rows,
                              size_t *out_count);

edm_err_t edm_db_query_recovery_history(edm_db_manager_t *db,
                                        const char *device_id,
                                        edm_db_recovery_row_t *out_rows,
                                        size_t max_rows,
                                        size_t *out_count);

edm_err_t edm_db_prune_older_than(edm_db_manager_t *db, int64_t cutoff_wall_ms);

int edm_db_schema_version(edm_db_manager_t *db);

#ifdef __cplusplus
}
#endif

#endif /* EDM_DB_MANAGER_H */
