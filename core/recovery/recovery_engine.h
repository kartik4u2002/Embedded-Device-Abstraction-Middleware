#ifndef EDM_RECOVERY_ENGINE_H
#define EDM_RECOVERY_ENGINE_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../config/config_manager.h"
#include "../events/event_engine.h"
#include "../registry/device_registry.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file recovery_engine.h
 * @brief Policy-driven, bounded retry/backoff device recovery engine.
 */

typedef enum {
    EDM_RECOVERY_NONE = 0,
    EDM_RECOVERY_REOPEN_FD,
    EDM_RECOVERY_REINIT_ADAPTER,
    EDM_RECOVERY_DEVICE_RESET,
    EDM_RECOVERY_MANUAL_RESET
} edm_recovery_strategy_t;

typedef enum {
    EDM_REC_STATUS_PENDING = 0,
    EDM_REC_STATUS_IN_PROGRESS,
    EDM_REC_STATUS_SUCCEEDED,
    EDM_REC_STATUS_FAILED,
    EDM_REC_STATUS_SKIPPED
} edm_recovery_status_t;

typedef struct {
    uint64_t attempt_id;
    char device_id[EDM_MAX_ID_LEN];
    edm_fault_type_t trigger_fault;
    edm_recovery_strategy_t strategy;
    edm_recovery_status_t status;
    uint32_t attempt_number;
    uint32_t backoff_ms;
    edm_timestamp_t started_at;
    edm_timestamp_t finished_at;
    edm_err_t result_code;
    char notes[EDM_MAX_REASON_LEN];
} edm_recovery_record_t;

typedef struct edm_recovery_engine edm_recovery_engine_t;
typedef struct edm_db_manager edm_db_manager_t;

edm_err_t edm_recovery_create(edm_device_registry_t *registry,
                              edm_event_engine_t *events,
                              edm_recovery_engine_t **out_rec);

void edm_recovery_set_db(edm_recovery_engine_t *rec, edm_db_manager_t *db);

void edm_recovery_destroy(edm_recovery_engine_t *rec);

edm_err_t edm_recovery_start(edm_recovery_engine_t *rec);
void edm_recovery_stop(edm_recovery_engine_t *rec);

edm_err_t edm_recovery_schedule(edm_recovery_engine_t *rec,
                                const char *device_id,
                                edm_fault_type_t fault_type);

edm_err_t edm_recovery_manual_reset(edm_recovery_engine_t *rec,
                                    const char *device_id,
                                    edm_recovery_record_t *out_record);

edm_err_t edm_recovery_get_history(edm_recovery_engine_t *rec,
                                   const char *device_id,
                                   edm_recovery_record_t *out_records,
                                   size_t max_records,
                                   size_t *out_count);

/**
 * @brief Compute bounded exponential backoff with optional jitter.
 */
uint32_t edm_recovery_compute_backoff_ms(uint32_t base_ms,
                                         uint32_t max_ms,
                                         uint32_t attempt_number,
                                         uint8_t jitter_pct,
                                         unsigned int *rng_seed);

const char *edm_recovery_strategy_str(edm_recovery_strategy_t strategy);
const char *edm_recovery_status_str(edm_recovery_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* EDM_RECOVERY_ENGINE_H */
