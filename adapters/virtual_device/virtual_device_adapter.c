#include "virtual_device_adapter.h"
#include "../../core/communication/comm_engine.h"
#include "../../core/logging/logger.h"
#include "../../core/registry/device_registry.h"
#include "../../kernel/virtual_device/virtual_device_ioctl.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    edm_comm_channel_t channel;
    uint32_t sample_rate_hz;
} vdev_ctx_t;

static edm_err_t vdev_initialize(edm_device_record_t *dev)
{
    if (!dev || dev->dev_path[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    vdev_ctx_t *ctx = dev->adapter_ctx;
    if (!ctx) {
        ctx = calloc(1, sizeof(*ctx));
        if (!ctx) {
            return EDM_ERR_NO_MEM;
        }
        dev->adapter_ctx = ctx;
    }

    ctx->sample_rate_hz = 10;
    edm_comm_channel_init(&ctx->channel, dev->dev_path, true, dev->policy.comm_timeout_ms);
    return EDM_OK;
}

static edm_err_t vdev_open(edm_device_record_t *dev)
{
    vdev_ctx_t *ctx = dev ? (vdev_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx) {
        return EDM_ERR_INVALID_STATE;
    }
    if (ctx->channel.is_open) {
        return EDM_OK;
    }
    return edm_comm_open(&ctx->channel, O_RDWR | O_NONBLOCK);
}

static edm_err_t vdev_read_data(edm_device_record_t *dev, edm_device_data_t *out_data)
{
    vdev_ctx_t *ctx = dev ? (vdev_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_data) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        return EDM_ERR_DISCONNECTED;
    }

    char buf[128] = {0};
    size_t nread = 0;
    edm_err_t err = edm_comm_read(&ctx->channel, buf, sizeof(buf) - 1,
                                  &nread, dev->policy.comm_timeout_ms);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err != EDM_OK) {
        return err;
    }

    out_data->timestamp = edm_timestamp_now();
    char *endp = NULL;
    double parsed = strtod(buf, &endp);
    if (endp != buf) {
        out_data->has_numeric_value = true;
        out_data->numeric_value = parsed;
    } else {
        out_data->has_numeric_value = false;
    }

    if (out_data->data && out_data->data_cap > 0) {
        size_t copy_len = (nread < out_data->data_cap) ? nread : out_data->data_cap;
        memcpy(out_data->data, buf, copy_len);
        out_data->data_len = copy_len;
    } else {
        out_data->data_len = 0;
    }
    snprintf(out_data->unit, sizeof(out_data->unit), "units");
    return EDM_OK;
}

static edm_err_t vdev_write_data(edm_device_record_t *dev,
                                 const void *buf,
                                 size_t len,
                                 size_t *out_written)
{
    vdev_ctx_t *ctx = dev ? (vdev_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !buf || len == 0) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        return EDM_ERR_DISCONNECTED;
    }

    edm_err_t err = edm_comm_write(&ctx->channel, buf, len, out_written,
                                   dev->policy.comm_timeout_ms);
    dev->last_latency_us = ctx->channel.last_latency_us;
    return err;
}

static edm_err_t vdev_get_status(edm_device_record_t *dev, edm_health_status_t *out_status)
{
    vdev_ctx_t *ctx = dev ? (vdev_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_status) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        *out_status = EDM_HEALTH_OFFLINE;
        return EDM_ERR_DISCONNECTED;
    }

    struct edm_vdev_status st;
    memset(&st, 0, sizeof(st));
    edm_err_t err = edm_comm_ioctl(&ctx->channel, EDM_VDEV_IOC_GET_STATUS, &st);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err != EDM_OK) {
        *out_status = EDM_HEALTH_CRITICAL;
        return err;
    }

    if (!st.online) {
        *out_status = EDM_HEALTH_OFFLINE;
    } else if (st.fault_mode != EDM_VDEV_FAULT_NONE) {
        *out_status = EDM_HEALTH_DEGRADED;
    } else {
        *out_status = EDM_HEALTH_HEALTHY;
    }
    return EDM_OK;
}

static edm_err_t vdev_configure(edm_device_record_t *dev, const edm_adapter_config_t *cfg)
{
    vdev_ctx_t *ctx = dev ? (vdev_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !cfg) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        return EDM_ERR_DISCONNECTED;
    }

    struct edm_vdev_config kcfg;
    memset(&kcfg, 0, sizeof(kcfg));
    kcfg.sample_rate_hz = (cfg->sample_rate_hz > 0) ? cfg->sample_rate_hz : ctx->sample_rate_hz;
    if (strcmp(cfg->key, "base_value") == 0) {
        kcfg.base_value = (int32_t)strtol(cfg->value, NULL, 10);
    }

    edm_err_t err = edm_comm_ioctl(&ctx->channel, EDM_VDEV_IOC_SET_CONFIG, &kcfg);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err == EDM_OK) {
        ctx->sample_rate_hz = kcfg.sample_rate_hz;
    }
    return err;
}

static edm_err_t vdev_reset(edm_device_record_t *dev)
{
    vdev_ctx_t *ctx = dev ? (vdev_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !ctx->channel.is_open) {
        return EDM_ERR_DISCONNECTED;
    }
    edm_err_t err = edm_comm_ioctl(&ctx->channel, EDM_VDEV_IOC_RESET, NULL);
    dev->last_latency_us = ctx->channel.last_latency_us;
    return err;
}

static edm_err_t vdev_close(edm_device_record_t *dev)
{
    vdev_ctx_t *ctx = dev ? (vdev_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx) {
        return EDM_OK;
    }
    return edm_comm_close(&ctx->channel);
}

static void vdev_destroy(edm_device_record_t *dev)
{
    if (!dev || !dev->adapter_ctx) {
        return;
    }
    vdev_ctx_t *ctx = (vdev_ctx_t *)dev->adapter_ctx;
    edm_comm_close(&ctx->channel);
    free(ctx);
    dev->adapter_ctx = NULL;
}

static const edm_device_ops_t g_vdev_ops = {
    .initialize = vdev_initialize,
    .open       = vdev_open,
    .read_data  = vdev_read_data,
    .write_data = vdev_write_data,
    .get_status = vdev_get_status,
    .configure  = vdev_configure,
    .reset      = vdev_reset,
    .close      = vdev_close,
    .destroy    = vdev_destroy
};

static const edm_device_adapter_t g_vdev_adapter = {
    .type = EDM_DEV_TYPE_VIRTUAL_CHAR,
    .iface = EDM_IFACE_CHARDEV,
    .name = "virtual-chardev-adapter",
    .supported_caps = EDM_CAP_READ | EDM_CAP_WRITE | EDM_CAP_CONFIGURE |
                      EDM_CAP_RESET | EDM_CAP_POLL_EPOLL | EDM_CAP_IOCTL,
    .ops = &g_vdev_ops
};

const edm_device_adapter_t *edm_virtual_device_adapter_descriptor(void)
{
    return &g_vdev_adapter;
}
