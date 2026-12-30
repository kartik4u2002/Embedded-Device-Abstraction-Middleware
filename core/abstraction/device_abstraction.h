#ifndef EDM_DEVICE_ABSTRACTION_H
#define EDM_DEVICE_ABSTRACTION_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file device_abstraction.h
 * @brief Hardware abstraction vtable (Adapter + Strategy + Factory interfaces).
 */

typedef struct edm_device_record edm_device_record_t;

/**
 * @brief Generic device configuration payload passed to adapter->configure().
 */
typedef struct {
    uint32_t sample_rate_hz;
    uint32_t baud_rate;
    uint32_t timeout_ms;
    uint32_t flags;
    char key[EDM_MAX_STR_LEN];
    char value[EDM_MAX_STR_LEN];
} edm_adapter_config_t;

/**
 * @brief Generic device reading / payload buffer returned by read_data().
 */
typedef struct {
    edm_timestamp_t timestamp;
    size_t data_cap;       /**< Capacity of caller-supplied data buffer (bytes) */
    size_t data_len;       /**< Actual bytes written into data buffer by read_data */
    uint8_t *data;         /**< Caller-owned buffer (may be NULL for numeric-only reads) */
    double numeric_value;
    bool has_numeric_value;
    char unit[32];
} edm_device_data_t;

/**
 * @brief Operations table implemented by each device interface adapter.
 *        Unsupported operations MUST be set to NULL and omitted from capability flags.
 */
typedef struct {
    edm_err_t (*initialize)(edm_device_record_t *dev);
    edm_err_t (*open)(edm_device_record_t *dev);
    edm_err_t (*read_data)(edm_device_record_t *dev, edm_device_data_t *out_data);
    edm_err_t (*write_data)(edm_device_record_t *dev, const void *buf, size_t len, size_t *out_written);
    edm_err_t (*get_status)(edm_device_record_t *dev, edm_health_status_t *out_status);
    edm_err_t (*configure)(edm_device_record_t *dev, const edm_adapter_config_t *cfg);
    edm_err_t (*reset)(edm_device_record_t *dev);
    edm_err_t (*close)(edm_device_record_t *dev);
    void      (*destroy)(edm_device_record_t *dev);
} edm_device_ops_t;

/**
 * @brief Registered adapter descriptor binding a device type to its ops vtable.
 */
typedef struct {
    edm_device_type_t type;
    edm_iface_type_t iface;
    const char *name;
    uint32_t supported_caps;
    const edm_device_ops_t *ops;
} edm_device_adapter_t;

edm_err_t edm_abstraction_register_adapter(const edm_device_adapter_t *adapter);
const edm_device_adapter_t *edm_abstraction_find_adapter(edm_device_type_t type);
void edm_abstraction_clear_adapters(void);

/**
 * @brief Bind a matching registered adapter and its supported capability flags
 *        to a device record (Factory pattern).
 */
edm_err_t edm_abstraction_bind_device(edm_device_record_t *dev);

bool edm_abstraction_has_capability(const edm_device_record_t *dev,
                                    edm_capability_flags_t cap);

edm_err_t edm_device_op_initialize(edm_device_record_t *dev);
edm_err_t edm_device_op_open(edm_device_record_t *dev);
edm_err_t edm_device_op_read(edm_device_record_t *dev, edm_device_data_t *out_data);
edm_err_t edm_device_op_write(edm_device_record_t *dev, const void *buf, size_t len, size_t *out_written);
edm_err_t edm_device_op_get_status(edm_device_record_t *dev, edm_health_status_t *out_status);
edm_err_t edm_device_op_configure(edm_device_record_t *dev, const edm_adapter_config_t *cfg);
edm_err_t edm_device_op_reset(edm_device_record_t *dev);
edm_err_t edm_device_op_close(edm_device_record_t *dev);

#ifdef __cplusplus
}
#endif

#endif /* EDM_DEVICE_ABSTRACTION_H */
