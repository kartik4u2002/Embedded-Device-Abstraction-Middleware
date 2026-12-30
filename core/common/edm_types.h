#ifndef EDM_TYPES_H
#define EDM_TYPES_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file edm_types.h
 * @brief Shared constants, enumerations, and fundamental domain types.
 */

#define EDM_MAX_ID_LEN         64
#define EDM_MAX_NAME_LEN       128
#define EDM_MAX_PATH_LEN       256
#define EDM_MAX_STR_LEN        128
#define EDM_MAX_REASON_LEN     256
#define EDM_MAX_DEVICES        256
#define EDM_DEFAULT_EVENT_CAP  1024

/**
 * @brief Supported Linux device categories.
 */
typedef enum {
    EDM_DEV_TYPE_UNKNOWN = 0,
    EDM_DEV_TYPE_IIO,
    EDM_DEV_TYPE_V4L2,
    EDM_DEV_TYPE_TTY,
    EDM_DEV_TYPE_VIRTUAL_CHAR
} edm_device_type_t;

/**
 * @brief Linux kernel-to-userspace interface mechanism used by the adapter.
 */
typedef enum {
    EDM_IFACE_UNKNOWN = 0,
    EDM_IFACE_IIO_SYSFS,
    EDM_IFACE_V4L2_IOCTL,
    EDM_IFACE_TTY_TERMIOS,
    EDM_IFACE_CHARDEV
} edm_iface_type_t;

/**
 * @brief Finite-state machine states for device lifecycle management.
 */
typedef enum {
    EDM_STATE_NOT_DISCOVERED = 0,
    EDM_STATE_DISCOVERED,
    EDM_STATE_INITIALIZING,
    EDM_STATE_READY,
    EDM_STATE_ACTIVE,
    EDM_STATE_ERROR,
    EDM_STATE_DISCONNECTED
} edm_lifecycle_state_t;

/**
 * @brief Device capability bitmask flags.
 */
typedef enum {
    EDM_CAP_NONE      = 0u,
    EDM_CAP_READ      = (1u << 0),
    EDM_CAP_WRITE     = (1u << 1),
    EDM_CAP_CONFIGURE = (1u << 2),
    EDM_CAP_RESET     = (1u << 3),
    EDM_CAP_POLL_EPOLL = (1u << 4),
    EDM_CAP_IOCTL     = (1u << 5),
    EDM_CAP_STREAM    = (1u << 6)
} edm_capability_flags_t;

/**
 * @brief Device operational health classifications.
 */
typedef enum {
    EDM_HEALTH_UNKNOWN = 0,
    EDM_HEALTH_HEALTHY,
    EDM_HEALTH_DEGRADED,
    EDM_HEALTH_CRITICAL,
    EDM_HEALTH_OFFLINE
} edm_health_status_t;

/**
 * @brief Fault categories detected by the Fault Detection Engine.
 */
typedef enum {
    EDM_FAULT_NONE = 0,
    EDM_FAULT_DISCONNECTED,
    EDM_FAULT_TIMEOUT,
    EDM_FAULT_READ_FAILURE,
    EDM_FAULT_WRITE_FAILURE,
    EDM_FAULT_PERMISSION_DENIED,
    EDM_FAULT_INVALID_DATA,
    EDM_FAULT_DRIVER_ERROR,
    EDM_FAULT_INIT_FAILURE,
    EDM_FAULT_MIDDLEWARE_COMM
} edm_fault_type_t;

/**
 * @brief Monotonic / wall-clock timestamp pair in milliseconds.
 */
typedef struct {
    int64_t wall_ms;      /**< Unix epoch milliseconds (CLOCK_REALTIME) */
    int64_t monotonic_ms; /**< Monotonic milliseconds (CLOCK_MONOTONIC) */
} edm_timestamp_t;

/**
 * @brief Capture current CLOCK_REALTIME and CLOCK_MONOTONIC timestamps in ms.
 */
edm_timestamp_t edm_timestamp_now(void);

/**
 * @brief Monotonic clock reading in microseconds for latency measurement.
 */
uint64_t edm_monotonic_us(void);

const char *edm_device_type_str(edm_device_type_t type);
const char *edm_iface_type_str(edm_iface_type_t iface);
const char *edm_lifecycle_state_str(edm_lifecycle_state_t state);
const char *edm_health_status_str(edm_health_status_t status);
const char *edm_fault_type_str(edm_fault_type_t fault);

#ifdef __cplusplus
}
#endif

#endif /* EDM_TYPES_H */
