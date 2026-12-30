#ifndef EDM_LIFECYCLE_MANAGER_H
#define EDM_LIFECYCLE_MANAGER_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file lifecycle_manager.h
 * @brief Finite-state machine governing validated device lifecycle transitions.
 */

typedef struct edm_device_registry edm_device_registry_t;
typedef struct edm_event_engine edm_event_engine_t;

/**
 * @brief Check whether transitioning from `from` to `to` is valid in the FSM.
 */
bool edm_lifecycle_is_valid_transition(edm_lifecycle_state_t from,
                                       edm_lifecycle_state_t to);

/**
 * @brief Perform an atomic, validated state transition for a registered device
 *        and emit a lifecycle event.
 */
edm_err_t edm_lifecycle_transition(edm_device_registry_t *registry,
                                   edm_event_engine_t *events,
                                   const char *device_id,
                                   edm_lifecycle_state_t target_state,
                                   const char *reason);

/**
 * @brief Run DISCOVERED/ERROR -> INITIALIZING -> READY -> ACTIVE for a device
 *        using its bound adapter's initialize() and open() operations.
 *        Transitions to ERROR on failure.
 */
edm_err_t edm_lifecycle_activate_device(edm_device_registry_t *registry,
                                        edm_event_engine_t *events,
                                        const char *device_id);

/**
 * @brief Gracefully close all active/ready devices in the registry on shutdown.
 */
void edm_lifecycle_shutdown_all(edm_device_registry_t *registry);

#ifdef __cplusplus
}
#endif

#endif /* EDM_LIFECYCLE_MANAGER_H */
