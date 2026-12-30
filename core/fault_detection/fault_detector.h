#ifndef EDM_FAULT_DETECTOR_H
#define EDM_FAULT_DETECTOR_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../events/event_engine.h"
#include "../registry/device_registry.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file fault_detector.h
 * @brief Fault classification, threshold evaluation, and recovery notification.
 */

typedef struct {
    char device_id[EDM_MAX_ID_LEN];
    edm_fault_type_t fault_type;
    edm_err_t error_code;
    int sys_errno;
    uint32_t consecutive_count;
    edm_timestamp_t detected_at;
    char detail[EDM_MAX_REASON_LEN];
} edm_fault_record_t;

typedef struct edm_recovery_engine edm_recovery_engine_t;
typedef struct edm_fault_detector edm_fault_detector_t;

edm_err_t edm_fault_detector_create(edm_device_registry_t *registry,
                                    edm_event_engine_t *events,
                                    edm_recovery_engine_t *recovery,
                                    edm_fault_detector_t **out_fd);

void edm_fault_detector_destroy(edm_fault_detector_t *fd);

edm_fault_type_t edm_fault_classify_error(edm_err_t err, int sys_errno, bool is_write);

edm_err_t edm_fault_report(edm_fault_detector_t *fd,
                           const char *device_id,
                           edm_err_t err,
                           int sys_errno,
                           bool is_write,
                           const char *detail);

edm_err_t edm_fault_clear(edm_fault_detector_t *fd, const char *device_id);

/**
 * @brief Retrieve recent fault records (optionally filtered by device_id).
 */
edm_err_t edm_fault_get_recent(const edm_fault_detector_t *fd,
                               const char *device_id,
                               edm_fault_record_t *out_records,
                               size_t max_records,
                               size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* EDM_FAULT_DETECTOR_H */
