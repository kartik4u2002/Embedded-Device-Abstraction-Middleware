#include "device_abstraction.h"
#include "../logging/logger.h"
#include "../registry/device_registry.h"

#include <pthread.h>
#include <stddef.h>
#include <string.h>

#define EDM_MAX_ADAPTERS 16

static pthread_mutex_t g_adapter_lock = PTHREAD_MUTEX_INITIALIZER;
static const edm_device_adapter_t *g_adapters[EDM_MAX_ADAPTERS];
static size_t g_adapter_count = 0;

edm_err_t edm_abstraction_register_adapter(const edm_device_adapter_t *adapter)
{
    if (!adapter || !adapter->ops || !adapter->name ||
        adapter->type == EDM_DEV_TYPE_UNKNOWN) {
        return EDM_ERR_INVALID_ARG;
    }

    /* Enforce consistency between advertised capability bits and vtable pointers. */
    if ((adapter->supported_caps & EDM_CAP_READ) && !adapter->ops->read_data) {
        return EDM_ERR_INVALID_ARG;
    }
    if ((adapter->supported_caps & EDM_CAP_WRITE) && !adapter->ops->write_data) {
        return EDM_ERR_INVALID_ARG;
    }
    if ((adapter->supported_caps & EDM_CAP_CONFIGURE) && !adapter->ops->configure) {
        return EDM_ERR_INVALID_ARG;
    }
    if ((adapter->supported_caps & EDM_CAP_RESET) && !adapter->ops->reset) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&g_adapter_lock);
    for (size_t i = 0; i < g_adapter_count; ++i) {
        if (g_adapters[i]->type == adapter->type) {
            pthread_mutex_unlock(&g_adapter_lock);
            return EDM_ERR_ALREADY_EXISTS;
        }
    }
    if (g_adapter_count >= EDM_MAX_ADAPTERS) {
        pthread_mutex_unlock(&g_adapter_lock);
        return EDM_ERR_NO_MEM;
    }
    g_adapters[g_adapter_count++] = adapter;
    pthread_mutex_unlock(&g_adapter_lock);

    EDM_LOG_INFO("abstraction", NULL, "Registered adapter name=%s type=%s caps=0x%x",
                 adapter->name, edm_device_type_str(adapter->type),
                 adapter->supported_caps);
    return EDM_OK;
}

const edm_device_adapter_t *edm_abstraction_find_adapter(edm_device_type_t type)
{
    const edm_device_adapter_t *found = NULL;

    pthread_mutex_lock(&g_adapter_lock);
    for (size_t i = 0; i < g_adapter_count; ++i) {
        if (g_adapters[i]->type == type) {
            found = g_adapters[i];
            break;
        }
    }
    pthread_mutex_unlock(&g_adapter_lock);

    return found;
}

void edm_abstraction_clear_adapters(void)
{
    pthread_mutex_lock(&g_adapter_lock);
    memset((void *)g_adapters, 0, sizeof(g_adapters));
    g_adapter_count = 0;
    pthread_mutex_unlock(&g_adapter_lock);
}

edm_err_t edm_abstraction_bind_device(edm_device_record_t *dev)
{
    if (!dev) {
        return EDM_ERR_INVALID_ARG;
    }

    const edm_device_adapter_t *adapter = edm_abstraction_find_adapter(dev->type);
    if (!adapter) {
        return EDM_ERR_NOT_FOUND;
    }

    pthread_mutex_lock(&dev->lock);
    dev->adapter = adapter;
    dev->iface = adapter->iface;
    dev->capabilities = adapter->supported_caps;
    pthread_mutex_unlock(&dev->lock);

    return EDM_OK;
}

bool edm_abstraction_has_capability(const edm_device_record_t *dev,
                                    edm_capability_flags_t cap)
{
    if (!dev) {
        return false;
    }
    return (dev->capabilities & (uint32_t)cap) == (uint32_t)cap;
}

static edm_err_t validate_ops(const edm_device_record_t *dev)
{
    if (!dev) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!dev->adapter || !dev->adapter->ops) {
        return EDM_ERR_UNSUPPORTED;
    }
    return EDM_OK;
}

static void record_comm_outcome_locked(edm_device_record_t *dev, edm_err_t err)
{
    if (err == EDM_OK) {
        dev->comm_success_count++;
        dev->consecutive_failures = 0;
        dev->last_comm_at = edm_timestamp_now();
    } else if (err != EDM_ERR_UNSUPPORTED && err != EDM_ERR_INVALID_ARG) {
        dev->comm_failure_count++;
        dev->consecutive_failures++;
    }
}

edm_err_t edm_device_op_initialize(edm_device_record_t *dev)
{
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!dev->adapter->ops->initialize) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->initialize(dev);
    pthread_mutex_unlock(&dev->lock);
    return err;
}

edm_err_t edm_device_op_open(edm_device_record_t *dev)
{
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!dev->adapter->ops->open) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->open(dev);
    pthread_mutex_unlock(&dev->lock);
    return err;
}

edm_err_t edm_device_op_read(edm_device_record_t *dev, edm_device_data_t *out_data)
{
    if (!out_data) {
        return EDM_ERR_INVALID_ARG;
    }
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!edm_abstraction_has_capability(dev, EDM_CAP_READ) ||
        !dev->adapter->ops->read_data) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->read_data(dev, out_data);
    record_comm_outcome_locked(dev, err);
    pthread_mutex_unlock(&dev->lock);
    return err;
}

edm_err_t edm_device_op_write(edm_device_record_t *dev,
                              const void *buf,
                              size_t len,
                              size_t *out_written)
{
    if (!buf || len == 0) {
        return EDM_ERR_INVALID_ARG;
    }
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!edm_abstraction_has_capability(dev, EDM_CAP_WRITE) ||
        !dev->adapter->ops->write_data) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->write_data(dev, buf, len, out_written);
    record_comm_outcome_locked(dev, err);
    pthread_mutex_unlock(&dev->lock);
    return err;
}

edm_err_t edm_device_op_get_status(edm_device_record_t *dev, edm_health_status_t *out_status)
{
    if (!out_status) {
        return EDM_ERR_INVALID_ARG;
    }
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!dev->adapter->ops->get_status) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->get_status(dev, out_status);
    pthread_mutex_unlock(&dev->lock);
    return err;
}

edm_err_t edm_device_op_configure(edm_device_record_t *dev, const edm_adapter_config_t *cfg)
{
    if (!cfg) {
        return EDM_ERR_INVALID_ARG;
    }
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!edm_abstraction_has_capability(dev, EDM_CAP_CONFIGURE) ||
        !dev->adapter->ops->configure) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->configure(dev, cfg);
    pthread_mutex_unlock(&dev->lock);
    return err;
}

edm_err_t edm_device_op_reset(edm_device_record_t *dev)
{
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!edm_abstraction_has_capability(dev, EDM_CAP_RESET) ||
        !dev->adapter->ops->reset) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->reset(dev);
    pthread_mutex_unlock(&dev->lock);
    return err;
}

edm_err_t edm_device_op_close(edm_device_record_t *dev)
{
    edm_err_t err = validate_ops(dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    if (!dev->adapter->ops->close) {
        pthread_mutex_unlock(&dev->lock);
        return EDM_ERR_UNSUPPORTED;
    }
    err = dev->adapter->ops->close(dev);
    pthread_mutex_unlock(&dev->lock);
    return err;
}
