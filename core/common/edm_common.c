#include "edm_errors.h"
#include "edm_types.h"

#include <time.h>

edm_timestamp_t edm_timestamp_now(void)
{
    struct timespec rt = {0, 0};
    struct timespec mt = {0, 0};
    edm_timestamp_t ts = {0, 0};

    if (clock_gettime(CLOCK_REALTIME, &rt) == 0) {
        ts.wall_ms = (int64_t)rt.tv_sec * 1000LL + (int64_t)(rt.tv_nsec / 1000000LL);
    }
    if (clock_gettime(CLOCK_MONOTONIC, &mt) == 0) {
        ts.monotonic_ms = (int64_t)mt.tv_sec * 1000LL + (int64_t)(mt.tv_nsec / 1000000LL);
    }
    return ts;
}

uint64_t edm_monotonic_us(void)
{
    struct timespec mt = {0, 0};
    if (clock_gettime(CLOCK_MONOTONIC, &mt) != 0) {
        return 0;
    }
    return (uint64_t)mt.tv_sec * 1000000ULL + (uint64_t)(mt.tv_nsec / 1000ULL);
}

const char *edm_strerror(edm_err_t err)
{
    switch (err) {
    case EDM_OK:               return "Success";
    case EDM_ERR_INVALID_ARG:  return "Invalid argument";
    case EDM_ERR_NO_MEM:       return "Out of memory";
    case EDM_ERR_NOT_FOUND:    return "Not found";
    case EDM_ERR_ALREADY_EXISTS: return "Already exists";
    case EDM_ERR_BUSY:         return "Resource busy";
    case EDM_ERR_TIMEOUT:      return "Operation timed out";
    case EDM_ERR_IO:           return "I/O error";
    case EDM_ERR_PERM:         return "Permission denied";
    case EDM_ERR_UNSUPPORTED:  return "Unsupported operation";
    case EDM_ERR_INVALID_STATE: return "Invalid lifecycle state transition";
    case EDM_ERR_QUEUE_FULL:   return "Queue full";
    case EDM_ERR_COMM:         return "Communication error";
    case EDM_ERR_DISCONNECTED: return "Device disconnected";
    case EDM_ERR_CONFIG:       return "Invalid configuration";
    case EDM_ERR_INTERNAL:     return "Internal middleware error";
    case EDM_ERR_INVALID_DATA: return "Invalid device data";
    default:                   return "Unknown error";
    }
}

const char *edm_device_type_str(edm_device_type_t type)
{
    switch (type) {
    case EDM_DEV_TYPE_IIO:          return "IIO";
    case EDM_DEV_TYPE_V4L2:         return "V4L2";
    case EDM_DEV_TYPE_TTY:          return "TTY";
    case EDM_DEV_TYPE_VIRTUAL_CHAR: return "VIRTUAL_CHAR";
    case EDM_DEV_TYPE_UNKNOWN:
    default:                        return "UNKNOWN";
    }
}

const char *edm_iface_type_str(edm_iface_type_t iface)
{
    switch (iface) {
    case EDM_IFACE_IIO_SYSFS:  return "IIO_SYSFS";
    case EDM_IFACE_V4L2_IOCTL: return "V4L2_IOCTL";
    case EDM_IFACE_TTY_TERMIOS: return "TTY_TERMIOS";
    case EDM_IFACE_CHARDEV:    return "CHARDEV";
    case EDM_IFACE_UNKNOWN:
    default:                   return "UNKNOWN";
    }
}

const char *edm_lifecycle_state_str(edm_lifecycle_state_t state)
{
    switch (state) {
    case EDM_STATE_NOT_DISCOVERED: return "NOT_DISCOVERED";
    case EDM_STATE_DISCOVERED:     return "DISCOVERED";
    case EDM_STATE_INITIALIZING:   return "INITIALIZING";
    case EDM_STATE_READY:          return "READY";
    case EDM_STATE_ACTIVE:         return "ACTIVE";
    case EDM_STATE_ERROR:          return "ERROR";
    case EDM_STATE_DISCONNECTED:   return "DISCONNECTED";
    default:                       return "UNKNOWN";
    }
}

const char *edm_health_status_str(edm_health_status_t status)
{
    switch (status) {
    case EDM_HEALTH_HEALTHY:  return "HEALTHY";
    case EDM_HEALTH_DEGRADED: return "DEGRADED";
    case EDM_HEALTH_CRITICAL: return "CRITICAL";
    case EDM_HEALTH_OFFLINE:  return "OFFLINE";
    case EDM_HEALTH_UNKNOWN:
    default:                  return "UNKNOWN";
    }
}

const char *edm_fault_type_str(edm_fault_type_t fault)
{
    switch (fault) {
    case EDM_FAULT_NONE:              return "NONE";
    case EDM_FAULT_DISCONNECTED:      return "DEVICE_DISCONNECTED";
    case EDM_FAULT_TIMEOUT:           return "COMMUNICATION_TIMEOUT";
    case EDM_FAULT_READ_FAILURE:      return "READ_FAILURE";
    case EDM_FAULT_WRITE_FAILURE:     return "WRITE_FAILURE";
    case EDM_FAULT_PERMISSION_DENIED: return "PERMISSION_DENIED";
    case EDM_FAULT_INVALID_DATA:      return "INVALID_DATA";
    case EDM_FAULT_DRIVER_ERROR:      return "DRIVER_INTERFACE_ERROR";
    case EDM_FAULT_INIT_FAILURE:      return "INITIALIZATION_FAILURE";
    case EDM_FAULT_MIDDLEWARE_COMM:   return "MIDDLEWARE_COMM_ERROR";
    default:                          return "UNKNOWN_FAULT";
    }
}
