#ifndef EDM_DEVICE_REGISTRY_H
#define EDM_DEVICE_REGISTRY_H

#include "../abstraction/device_abstraction.h"
#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../config/config_manager.h"
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file device_registry.h
 * @brief Thread-safe centralized in-memory registry for active Linux devices.
 */

/**
 * @brief Live device record owned by the centralized registry.
 *        SQLite stores historical snapshots; this struct is the single source of truth.
 */
struct edm_device_record {
    char device_id[EDM_MAX_ID_LEN];
    char name[EDM_MAX_NAME_LEN];
    edm_device_type_t type;
    edm_iface_type_t iface;
    char dev_path[EDM_MAX_PATH_LEN];
    char sysfs_path[EDM_MAX_PATH_LEN];
    char vendor[EDM_MAX_STR_LEN];
    char model[EDM_MAX_STR_LEN];

    uint32_t capabilities;
    edm_lifecycle_state_t state;
    bool available;
    edm_health_status_t health;

    edm_timestamp_t discovered_at;
    edm_timestamp_t last_comm_at;
    edm_timestamp_t last_event_at;

    uint64_t comm_success_count;
    uint64_t comm_failure_count;
    uint32_t consecutive_failures;
    uint64_t last_latency_us;

    edm_device_policy_config_t policy;
    const edm_device_adapter_t *adapter;
    void *adapter_ctx; /**< Opaque adapter-owned per-device state */

    pthread_mutex_t lock;
    uint32_t ref_count;
};

/**
 * @brief Immutable snapshot returned to callers outside registry locks.
 */
typedef struct {
    char device_id[EDM_MAX_ID_LEN];
    char name[EDM_MAX_NAME_LEN];
    edm_device_type_t type;
    edm_iface_type_t iface;
    char dev_path[EDM_MAX_PATH_LEN];
    char sysfs_path[EDM_MAX_PATH_LEN];
    char vendor[EDM_MAX_STR_LEN];
    char model[EDM_MAX_STR_LEN];
    uint32_t capabilities;
    edm_lifecycle_state_t state;
    bool available;
    edm_health_status_t health;
    edm_timestamp_t last_comm_at;
    edm_timestamp_t last_event_at;
    uint64_t comm_success_count;
    uint64_t comm_failure_count;
    uint32_t consecutive_failures;
    uint64_t last_latency_us;
} edm_device_snapshot_t;

typedef struct edm_device_registry edm_device_registry_t;

edm_err_t edm_registry_create(size_t max_devices, edm_device_registry_t **out_reg);
void edm_registry_destroy(edm_device_registry_t *reg);

edm_err_t register_device(edm_device_registry_t *reg, const edm_device_record_t *initial_info);
edm_err_t unregister_device(edm_device_registry_t *reg, const char *device_id);

/**
 * @brief Acquire a referenced pointer to a device record. Caller MUST release
 *        via edm_registry_release_device() when done.
 */
edm_err_t find_device(edm_device_registry_t *reg,
                      const char *device_id,
                      edm_device_record_t **out_dev);

void edm_registry_release_device(edm_device_registry_t *reg, edm_device_record_t *dev);

edm_err_t list_devices(edm_device_registry_t *reg,
                       edm_device_snapshot_t *out_list,
                       size_t max_items,
                       size_t *out_count);

edm_err_t update_device_status(edm_device_registry_t *reg,
                               const char *device_id,
                               edm_lifecycle_state_t state,
                               bool available,
                               edm_health_status_t health);

edm_err_t update_device_capabilities(edm_device_registry_t *reg,
                                     const char *device_id,
                                     uint32_t capabilities);

/**
 * @brief Atomically reconnect a previously DISCONNECTED device record back to
 *        DISCOVERED state, refreshing device paths. Returns EDM_ERR_ALREADY_EXISTS
 *        if the device is currently active/available (duplicate discovery).
 */
edm_err_t edm_registry_reconnect_if_disconnected(edm_device_registry_t *reg,
                                                 const edm_device_record_t *updated_info);

/**
 * @brief Return the current number of active records in the registry.
 */
size_t edm_registry_count(edm_device_registry_t *reg);

#ifdef __cplusplus
}
#endif

#endif /* EDM_DEVICE_REGISTRY_H */
