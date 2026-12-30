#ifndef EDM_EVENT_ENGINE_H
#define EDM_EVENT_ENGINE_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file event_engine.h
 * @brief Bounded, thread-safe producer-consumer event management engine.
 */

typedef enum {
    EDM_EVT_NONE = 0,
    EDM_EVT_DEVICE_DISCOVERED,
    EDM_EVT_DEVICE_REGISTERED,
    EDM_EVT_DEVICE_INITIALIZED,
    EDM_EVT_DEVICE_ACTIVATED,
    EDM_EVT_DEVICE_DISCONNECTED,
    EDM_EVT_DEVICE_RECONNECTED,
    EDM_EVT_DEVICE_FAILURE,
    EDM_EVT_RECOVERY_INITIATED,
    EDM_EVT_RECOVERY_SUCCEEDED,
    EDM_EVT_RECOVERY_FAILED,
    EDM_EVT_CONFIG_CHANGED,
    EDM_EVT_STATE_CHANGED
} edm_event_type_t;

typedef enum {
    EDM_SEV_INFO = 0,
    EDM_SEV_WARNING,
    EDM_SEV_ERROR,
    EDM_SEV_CRITICAL
} edm_event_severity_t;

typedef struct {
    uint64_t event_id;
    edm_event_type_t type;
    edm_event_severity_t severity;
    edm_timestamp_t timestamp;
    char device_id[EDM_MAX_ID_LEN];
    edm_fault_type_t fault_type;
    edm_err_t error_code;
    char message[EDM_MAX_REASON_LEN];
} edm_event_t;

typedef void (*edm_event_handler_fn)(const edm_event_t *event, void *user_ctx);

typedef struct edm_event_engine edm_event_engine_t;

edm_err_t edm_event_engine_create(size_t capacity, edm_event_engine_t **out_engine);
void edm_event_engine_destroy(edm_event_engine_t *engine);

edm_err_t edm_event_engine_start(edm_event_engine_t *engine);
void edm_event_engine_stop(edm_event_engine_t *engine);

edm_err_t edm_event_engine_subscribe(edm_event_engine_t *engine,
                                     edm_event_handler_fn handler,
                                     void *user_ctx);

/**
 * @brief Enqueue an event; drops or returns EDM_ERR_QUEUE_FULL under backpressure.
 */
edm_err_t edm_event_engine_publish(edm_event_engine_t *engine, const edm_event_t *event);

size_t edm_event_engine_queue_size(const edm_event_engine_t *engine);
uint64_t edm_event_engine_dropped_count(const edm_event_engine_t *engine);
uint64_t edm_event_engine_processed_count(const edm_event_engine_t *engine);

/**
 * @brief Copy recent events from the bounded in-memory history ring buffer.
 *        If device_id is non-NULL and non-empty, filters to that device.
 */
edm_err_t edm_event_engine_get_history(const edm_event_engine_t *engine,
                                       const char *device_id,
                                       edm_event_t *out_events,
                                       size_t max_events,
                                       size_t *out_count);

/**
 * @brief Block until currently queued events have been dispatched to subscribers.
 */
edm_err_t edm_event_engine_flush(edm_event_engine_t *engine, uint32_t timeout_ms);

const char *edm_event_type_str(edm_event_type_t type);
const char *edm_event_severity_str(edm_event_severity_t sev);

#ifdef __cplusplus
}
#endif

#endif /* EDM_EVENT_ENGINE_H */
