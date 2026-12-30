#include "v4l2_adapter.h"
#include "../../core/communication/comm_engine.h"
#include "../../core/logging/logger.h"
#include "../../core/registry/device_registry.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    edm_comm_channel_t channel;
    struct v4l2_capability cap;
    bool cap_queried;
} v4l2_ctx_t;

static edm_err_t v4l2_initialize(edm_device_record_t *dev)
{
    if (!dev || dev->dev_path[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    v4l2_ctx_t *ctx = dev->adapter_ctx;
    if (!ctx) {
        ctx = calloc(1, sizeof(*ctx));
        if (!ctx) {
            return EDM_ERR_NO_MEM;
        }
        dev->adapter_ctx = ctx;
    }

    edm_comm_channel_init(&ctx->channel, dev->dev_path, true, dev->policy.comm_timeout_ms);
    ctx->cap_queried = false;
    return EDM_OK;
}

static edm_err_t v4l2_open(edm_device_record_t *dev)
{
    v4l2_ctx_t *ctx = dev ? (v4l2_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx) {
        return EDM_ERR_INVALID_STATE;
    }
    if (ctx->channel.is_open) {
        return EDM_OK;
    }

    edm_err_t err = edm_comm_open(&ctx->channel, O_RDWR | O_NONBLOCK);
    if (err != EDM_OK) {
        return err;
    }

    memset(&ctx->cap, 0, sizeof(ctx->cap));
    err = edm_comm_ioctl(&ctx->channel, VIDIOC_QUERYCAP, &ctx->cap);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err != EDM_OK) {
        edm_comm_close(&ctx->channel);
        return err;
    }

    ctx->cap_queried = true;
    EDM_LOG_INFO("v4l2", dev->device_id,
                 "Opened V4L2 device driver=%s card=%s caps=0x%x",
                 (const char *)ctx->cap.driver,
                 (const char *)ctx->cap.card,
                 ctx->cap.capabilities);
    return EDM_OK;
}

static edm_err_t v4l2_read_data(edm_device_record_t *dev, edm_device_data_t *out_data)
{
    v4l2_ctx_t *ctx = dev ? (v4l2_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_data) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        return EDM_ERR_DISCONNECTED;
    }
    if (ctx->cap_queried && !(ctx->cap.capabilities & V4L2_CAP_READWRITE)) {
        return EDM_ERR_UNSUPPORTED;
    }
    if (!out_data->data || out_data->data_cap == 0) {
        return EDM_ERR_INVALID_ARG;
    }

    size_t nread = 0;
    edm_err_t err = edm_comm_read(&ctx->channel, out_data->data, out_data->data_cap,
                                  &nread, dev->policy.comm_timeout_ms);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err != EDM_OK) {
        return err;
    }

    out_data->timestamp = edm_timestamp_now();
    out_data->data_len = nread;
    out_data->has_numeric_value = false;
    snprintf(out_data->unit, sizeof(out_data->unit), "bytes");
    return EDM_OK;
}

static edm_err_t v4l2_get_status(edm_device_record_t *dev, edm_health_status_t *out_status)
{
    v4l2_ctx_t *ctx = dev ? (v4l2_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_status) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        *out_status = EDM_HEALTH_OFFLINE;
        return EDM_ERR_DISCONNECTED;
    }

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    edm_err_t err = edm_comm_ioctl(&ctx->channel, VIDIOC_QUERYCAP, &cap);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err != EDM_OK) {
        *out_status = EDM_HEALTH_CRITICAL;
        return err;
    }

    *out_status = EDM_HEALTH_HEALTHY;
    return EDM_OK;
}

static edm_err_t v4l2_configure(edm_device_record_t *dev, const edm_adapter_config_t *cfg)
{
    v4l2_ctx_t *ctx = dev ? (v4l2_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !cfg) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        return EDM_ERR_DISCONNECTED;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

    edm_err_t err = edm_comm_ioctl(&ctx->channel, VIDIOC_G_FMT, &fmt);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err != EDM_OK) {
        return err;
    }

    if (strcmp(cfg->key, "width") == 0) {
        unsigned long w = strtoul(cfg->value, NULL, 10);
        if (w == 0 || w > 16384) {
            return EDM_ERR_CONFIG;
        }
        fmt.fmt.pix.width = (uint32_t)w;
        err = edm_comm_ioctl(&ctx->channel, VIDIOC_S_FMT, &fmt);
        dev->last_latency_us = ctx->channel.last_latency_us;
    } else if (strcmp(cfg->key, "height") == 0) {
        unsigned long h = strtoul(cfg->value, NULL, 10);
        if (h == 0 || h > 16384) {
            return EDM_ERR_CONFIG;
        }
        fmt.fmt.pix.height = (uint32_t)h;
        err = edm_comm_ioctl(&ctx->channel, VIDIOC_S_FMT, &fmt);
        dev->last_latency_us = ctx->channel.last_latency_us;
    }

    return err;
}

static edm_err_t v4l2_close(edm_device_record_t *dev)
{
    v4l2_ctx_t *ctx = dev ? (v4l2_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx) {
        return EDM_OK;
    }
    return edm_comm_close(&ctx->channel);
}

static void v4l2_destroy(edm_device_record_t *dev)
{
    if (!dev || !dev->adapter_ctx) {
        return;
    }
    v4l2_ctx_t *ctx = (v4l2_ctx_t *)dev->adapter_ctx;
    edm_comm_close(&ctx->channel);
    free(ctx);
    dev->adapter_ctx = NULL;
}

static const edm_device_ops_t g_v4l2_ops = {
    .initialize = v4l2_initialize,
    .open       = v4l2_open,
    .read_data  = v4l2_read_data,
    .write_data = NULL,
    .get_status = v4l2_get_status,
    .configure  = v4l2_configure,
    .reset      = NULL,
    .close      = v4l2_close,
    .destroy    = v4l2_destroy
};

static const edm_device_adapter_t g_v4l2_adapter = {
    .type = EDM_DEV_TYPE_V4L2,
    .iface = EDM_IFACE_V4L2_IOCTL,
    .name = "v4l2-ioctl-adapter",
    .supported_caps = EDM_CAP_READ | EDM_CAP_CONFIGURE | EDM_CAP_IOCTL | EDM_CAP_POLL_EPOLL | EDM_CAP_STREAM,
    .ops = &g_v4l2_ops
};

const edm_device_adapter_t *edm_v4l2_adapter_descriptor(void)
{
    return &g_v4l2_adapter;
}
