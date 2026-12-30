#ifndef EDM_IPC_SERVER_H
#define EDM_IPC_SERVER_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../config/config_manager.h"
#include "../events/event_engine.h"
#include "../fault_detection/fault_detector.h"
#include "../monitoring/health_monitor.h"
#include "../persistence/db_manager.h"
#include "../recovery/recovery_engine.h"
#include "../registry/device_registry.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file ipc_server.h
 * @brief Framed Unix Domain Socket IPC server exposing middleware commands.
 *
 * Wire framing: 4-byte network-order uint32_t payload length followed by UTF-8 JSON.
 * Supported operations:
 *   LIST_DEVICES, GET_DEVICE, GET_DEVICE_HEALTH, GET_DEVICE_EVENTS,
 *   GET_SYSTEM_HEALTH, GET_RECOVERY_HISTORY, RESET_DEVICE, UPDATE_DEVICE_CONFIG
 */

typedef struct {
    char socket_path[EDM_MAX_PATH_LEN];
    uint32_t socket_mode; /**< e.g. 0660 */
    uint32_t max_clients;
    uint32_t max_frame_bytes;
} edm_ipc_config_t;

typedef struct edm_ipc_server edm_ipc_server_t;

edm_err_t edm_ipc_server_create(const edm_ipc_config_t *cfg,
                                edm_device_registry_t *registry,
                                edm_event_engine_t *events,
                                edm_health_monitor_t *health,
                                edm_recovery_engine_t *recovery,
                                edm_ipc_server_t **out_srv);

void edm_ipc_server_destroy(edm_ipc_server_t *srv);
edm_err_t edm_ipc_server_start(edm_ipc_server_t *srv);
void edm_ipc_server_stop(edm_ipc_server_t *srv);

void edm_ipc_server_set_db(edm_ipc_server_t *srv, edm_db_manager_t *db);
void edm_ipc_server_set_faults(edm_ipc_server_t *srv, edm_fault_detector_t *faults);

/**
 * @brief Client-side framed JSON send/receive helpers (handles partial reads/writes).
 */
edm_err_t edm_ipc_send_frame(int fd, const char *json, size_t len);
edm_err_t edm_ipc_recv_frame(int fd, uint32_t max_bytes, char **out_json, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* EDM_IPC_SERVER_H */
