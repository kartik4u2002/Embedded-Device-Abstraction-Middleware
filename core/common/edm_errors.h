#ifndef EDM_ERRORS_H
#define EDM_ERRORS_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file edm_errors.h
 * @brief Standardized error codes used across all Embedded Device Manager modules.
 */

typedef enum {
    EDM_OK = 0,                  /**< Operation succeeded */
    EDM_ERR_INVALID_ARG = -1,    /**< Null pointer or out-of-range argument */
    EDM_ERR_NO_MEM = -2,         /**< Heap allocation failed */
    EDM_ERR_NOT_FOUND = -3,      /**< Device, adapter, or record not found */
    EDM_ERR_ALREADY_EXISTS = -4, /**< Duplicate registration */
    EDM_ERR_BUSY = -5,           /**< Resource or device is currently busy */
    EDM_ERR_TIMEOUT = -6,        /**< Operation or IPC timed out */
    EDM_ERR_IO = -7,             /**< Low-level read/write/ioctl failure */
    EDM_ERR_PERM = -8,           /**< Permission denied on device or socket */
    EDM_ERR_UNSUPPORTED = -9,    /**< Operation/capability not supported by adapter */
    EDM_ERR_INVALID_STATE = -10, /**< Invalid lifecycle state transition */
    EDM_ERR_QUEUE_FULL = -11,    /**< Bounded queue reached capacity */
    EDM_ERR_COMM = -12,          /**< Communication channel or framing error */
    EDM_ERR_DISCONNECTED = -13,  /**< Device was disconnected or removed */
    EDM_ERR_CONFIG = -14,        /**< Invalid configuration value */
    EDM_ERR_INTERNAL = -15,      /**< Unexpected internal middleware error */
    EDM_ERR_INVALID_DATA = -16   /**< Malformed or out-of-range device payload */
} edm_err_t;

/**
 * @brief Return a human-readable static string describing an error code.
 */
const char *edm_strerror(edm_err_t err);

#ifdef __cplusplus
}
#endif

#endif /* EDM_ERRORS_H */
