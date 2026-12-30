#ifndef EDM_CONFIG_MANAGER_H
#define EDM_CONFIG_MANAGER_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include "../logging/logger.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file config_manager.h
 * @brief Daemon and per-device configuration management with strict validation.
 */

typedef struct {
    uint32_t monitor_interval_ms;
    uint32_t comm_timeout_ms;
    bool recovery_enabled;
    uint32_t max_retry_attempts;
    uint32_t recovery_base_backoff_ms;
    uint32_t recovery_max_backoff_ms;
    uint8_t recovery_jitter_pct; /**< 0..50 */
    uint32_t fault_threshold;    /**< Consecutive errors before ERROR state */
} edm_device_policy_config_t;

typedef struct {
    bool enable_iio;
    bool enable_v4l2;
    bool enable_tty;
    bool enable_virtual_char;
    uint32_t event_queue_capacity;
    char ipc_socket_path[EDM_MAX_PATH_LEN];
    uint32_t ipc_socket_mode;
    char db_path[EDM_MAX_PATH_LEN];
    edm_log_level_t log_level;
    edm_device_policy_config_t default_policy;
} edm_daemon_config_t;

void edm_config_set_defaults(edm_daemon_config_t *cfg);
edm_err_t edm_config_validate_daemon(const edm_daemon_config_t *cfg);
edm_err_t edm_config_validate_device_policy(const edm_device_policy_config_t *policy);
edm_err_t edm_config_load_file(const char *path, edm_daemon_config_t *out_cfg);

#ifdef __cplusplus
}
#endif

#endif /* EDM_CONFIG_MANAGER_H */
