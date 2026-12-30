#ifndef EDM_HEALTH_MONITOR_H
#define EDM_HEALTH_MONITOR_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../events/event_engine.h"
#include "../fault_detection/fault_detector.h"
#include "../registry/device_registry.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file health_monitor.h
 * @brief Periodic device health monitoring, latency tracking, and data freshness checks.
 */

typedef struct {
    char device_id[EDM_MAX_ID_LEN];
    edm_health_status_t status;
    edm_lifecycle_state_t state;
    uint64_t avg_latency_us;
    uint64_t last_latency_us;
    uint64_t success_count;
    uint64_t failure_count;
    uint32_t consecutive_failures;
    int64_t last_success_wall_ms;
    int64_t data_freshness_ms;
} edm_health_metrics_t;

typedef struct {
    int64_t daemon_start_wall_ms;
    int64_t uptime_ms;
    uint32_t total_devices;
    uint32_t active_devices;
    uint32_t error_devices;
    uint32_t disconnected_devices;
    uint32_t event_queue_size;
    uint64_t events_dropped;
    double cpu_usage_pct;
    uint64_t rss_memory_kb;
} edm_system_health_t;

typedef struct edm_health_monitor edm_health_monitor_t;

edm_err_t edm_health_monitor_create(edm_device_registry_t *registry,
                                    edm_event_engine_t *events,
                                    edm_fault_detector_t *faults,
                                    edm_health_monitor_t **out_mon);

void edm_health_monitor_destroy(edm_health_monitor_t *mon);

edm_err_t edm_health_monitor_start(edm_health_monitor_t *mon);
void edm_health_monitor_stop(edm_health_monitor_t *mon);

/**
 * @brief Run one immediate health-check pass across all registered devices.
 *        If force is true, bypasses monitor_interval_ms throttling (useful for tests).
 */
void edm_health_monitor_poll_once(edm_health_monitor_t *mon, bool force);

edm_err_t edm_health_get_device_metrics(edm_health_monitor_t *mon,
                                        const char *device_id,
                                        edm_health_metrics_t *out_metrics);

edm_err_t edm_health_get_system_status(edm_health_monitor_t *mon,
                                       edm_system_health_t *out_sys);

#ifdef __cplusplus
}
#endif

#endif /* EDM_HEALTH_MONITOR_H */
