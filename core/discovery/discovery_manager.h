#ifndef EDM_DISCOVERY_MANAGER_H
#define EDM_DISCOVERY_MANAGER_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../events/event_engine.h"
#include "../registry/device_registry.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file discovery_manager.h
 * @brief Dynamic Linux device discovery and hotplug monitoring via libudev.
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
    char subsystem[32];
} edm_discovery_info_t;

typedef void (*edm_discovery_callback_fn)(const edm_discovery_info_t *info,
                                          bool added,
                                          void *user_ctx);

typedef struct edm_discovery_manager edm_discovery_manager_t;

edm_err_t edm_discovery_create(edm_device_registry_t *registry,
                               edm_event_engine_t *events,
                               const edm_daemon_config_t *config,
                               edm_discovery_manager_t **out_mgr);

void edm_discovery_destroy(edm_discovery_manager_t *mgr);

/**
 * @brief Register an optional callback invoked for each discovered/removed device.
 */
void edm_discovery_set_callback(edm_discovery_manager_t *mgr,
                                edm_discovery_callback_fn cb,
                                void *user_ctx);

/**
 * @brief Enumerate already-attached supported devices at startup via udev_enumerate.
 *        Stores total matched devices in *out_count when non-NULL.
 */
edm_err_t edm_discovery_enumerate_initial(edm_discovery_manager_t *mgr,
                                          size_t *out_count);

/**
 * @brief Start background udev_monitor loop (epoll-driven) for add/remove events.
 */
edm_err_t edm_discovery_start_monitor(edm_discovery_manager_t *mgr);
void edm_discovery_stop_monitor(edm_discovery_manager_t *mgr);

/**
 * @brief Process a normalized discovery add/remove event against the registry.
 *        Used internally by startup enumeration and udev_monitor, and exposed
 *        for deterministic unit/concurrency testing.
 */
edm_err_t edm_discovery_handle_event(edm_discovery_manager_t *mgr,
                                     const edm_discovery_info_t *info,
                                     bool added);

#ifdef __cplusplus
}
#endif

#endif /* EDM_DISCOVERY_MANAGER_H */
