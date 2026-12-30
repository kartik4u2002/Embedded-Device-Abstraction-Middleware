#include "iio_adapter.h"
#include "../../core/communication/comm_engine.h"
#include "../../core/logging/logger.h"
#include "../../core/registry/device_registry.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    edm_comm_channel_t channel;
    char channel_attr[EDM_MAX_STR_LEN];
    char channel_path[EDM_MAX_PATH_LEN];
    double scale;
    bool has_scale;
    uint32_t sample_rate_hz;
} iio_ctx_t;

static bool ends_with(const char *s, const char *suffix)
{
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    if (slen < suflen) {
        return false;
    }
    return strcmp(s + slen - suflen, suffix) == 0;
}

static void detect_iio_scale(const char *sysfs_path, const char *raw_attr, iio_ctx_t *ctx)
{
    ctx->scale = 1.0;
    ctx->has_scale = false;

    if (!ends_with(raw_attr, "_raw")) {
        return;
    }

    char prefix[EDM_MAX_STR_LEN];
    size_t base_len = strlen(raw_attr) - 4;
    if (base_len >= sizeof(prefix)) {
        return;
    }
    memcpy(prefix, raw_attr, base_len);
    prefix[base_len] = '\0';

    char scale_path[EDM_MAX_PATH_LEN * 2];
    snprintf(scale_path, sizeof(scale_path), "%s/%s_scale", sysfs_path, prefix);

    FILE *fp = fopen(scale_path, "r");
    if (!fp) {
        /* Fallback to shared type scale if per-channel scale does not exist (e.g. in_temp_scale). */
        return;
    }

    char buf[64] = {0};
    if (fgets(buf, sizeof(buf), fp) != NULL) {
        char *endp = NULL;
        double val = strtod(buf, &endp);
        if (endp != buf) {
            ctx->scale = val;
            ctx->has_scale = true;
        }
    }
    fclose(fp);
}

static edm_err_t iio_initialize(edm_device_record_t *dev)
{
    if (!dev || dev->sysfs_path[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    iio_ctx_t *ctx = dev->adapter_ctx;
    if (!ctx) {
        ctx = calloc(1, sizeof(*ctx));
        if (!ctx) {
            return EDM_ERR_NO_MEM;
        }
        ctx->scale = 1.0;
        ctx->channel.fd = -1;
        dev->adapter_ctx = ctx;
    }

    DIR *dir = opendir(dev->sysfs_path);
    if (!dir) {
        EDM_LOG_WARN("iio", dev->device_id, EDM_ERR_NOT_FOUND,
                     "Cannot open sysfs directory %s: %s",
                     dev->sysfs_path, strerror(errno));
        return EDM_ERR_NOT_FOUND;
    }

    char chosen[EDM_MAX_PATH_LEN] = {0};
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strncmp(ent->d_name, "in_", 3) != 0) {
            continue;
        }
        if (ends_with(ent->d_name, "_input")) {
            snprintf(chosen, sizeof(chosen), "%.255s", ent->d_name);
            break; /* Prefer kernel-scaled *_input attribute */
        }
        if (chosen[0] == '\0' && ends_with(ent->d_name, "_raw")) {
            snprintf(chosen, sizeof(chosen), "%.255s", ent->d_name);
        }
    }
    closedir(dir);

    if (chosen[0] == '\0') {
        EDM_LOG_WARN("iio", dev->device_id, EDM_ERR_UNSUPPORTED,
                     "No readable IIO input/raw channel found in %s", dev->sysfs_path);
        return EDM_ERR_UNSUPPORTED;
    }

    snprintf(ctx->channel_attr, sizeof(ctx->channel_attr), "%.127s", chosen);
    snprintf(ctx->channel_path, sizeof(ctx->channel_path), "%.*s/%.*s",
             180, dev->sysfs_path, 70, ctx->channel_attr);

    detect_iio_scale(dev->sysfs_path, ctx->channel_attr, ctx);

    /* Sysfs regular attributes do not support epoll; mark supports_epoll = false. */
    edm_comm_channel_init(&ctx->channel, ctx->channel_path, false, dev->policy.comm_timeout_ms);
    return EDM_OK;
}

static edm_err_t iio_open(edm_device_record_t *dev)
{
    iio_ctx_t *ctx = dev ? (iio_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || ctx->channel_path[0] == '\0') {
        return EDM_ERR_INVALID_STATE;
    }
    if (ctx->channel.is_open) {
        return EDM_OK;
    }
    return edm_comm_open(&ctx->channel, O_RDONLY);
}

static edm_err_t iio_read_data(edm_device_record_t *dev, edm_device_data_t *out_data)
{
    iio_ctx_t *ctx = dev ? (iio_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_data) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open || ctx->channel.fd < 0) {
        return EDM_ERR_DISCONNECTED;
    }

    /* Seek to 0 on sysfs attribute fds so the kernel refreshes the attribute value. */
    if (lseek(ctx->channel.fd, 0, SEEK_SET) < 0) {
        return EDM_ERR_IO;
    }

    char raw_buf[64] = {0};
    size_t nread = 0;
    edm_err_t err = edm_comm_read(&ctx->channel, raw_buf, sizeof(raw_buf) - 1,
                                  &nread, dev->policy.comm_timeout_ms);
    dev->last_latency_us = ctx->channel.last_latency_us;
    if (err != EDM_OK) {
        return err;
    }
    if (nread == 0) {
        return EDM_ERR_IO;
    }

    char *endp = NULL;
    double raw_val = strtod(raw_buf, &endp);
    if (endp == raw_buf) {
        return EDM_ERR_INVALID_DATA;
    }

    out_data->timestamp = edm_timestamp_now();
    out_data->has_numeric_value = true;
    out_data->numeric_value = ctx->has_scale ? (raw_val * ctx->scale) : raw_val;
    snprintf(out_data->unit, sizeof(out_data->unit), "%s",
             strstr(ctx->channel_attr, "temp") ? "C" : "raw");

    if (out_data->data && out_data->data_cap > 0) {
        size_t copy_len = (nread < out_data->data_cap) ? nread : out_data->data_cap;
        memcpy(out_data->data, raw_buf, copy_len);
        out_data->data_len = copy_len;
    } else {
        out_data->data_len = 0;
    }

    return EDM_OK;
}

static edm_err_t iio_get_status(edm_device_record_t *dev, edm_health_status_t *out_status)
{
    iio_ctx_t *ctx = dev ? (iio_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_status) {
        return EDM_ERR_INVALID_ARG;
    }
    if (dev->sysfs_path[0] == '\0' || access(dev->sysfs_path, F_OK) != 0) {
        *out_status = EDM_HEALTH_OFFLINE;
        return EDM_ERR_DISCONNECTED;
    }
    if (ctx->channel_path[0] == '\0' || access(ctx->channel_path, R_OK) != 0) {
        *out_status = EDM_HEALTH_CRITICAL;
        return EDM_ERR_IO;
    }
    *out_status = ctx->channel.is_open ? EDM_HEALTH_HEALTHY : EDM_HEALTH_DEGRADED;
    return EDM_OK;
}

static edm_err_t iio_configure(edm_device_record_t *dev, const edm_adapter_config_t *cfg)
{
    iio_ctx_t *ctx = dev ? (iio_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !cfg) {
        return EDM_ERR_INVALID_ARG;
    }

    if (cfg->sample_rate_hz > 0) {
        char freq_path[EDM_MAX_PATH_LEN * 2];
        snprintf(freq_path, sizeof(freq_path), "%s/sampling_frequency", dev->sysfs_path);
        FILE *fp = fopen(freq_path, "w");
        if (fp) {
            fprintf(fp, "%u\n", cfg->sample_rate_hz);
            fclose(fp);
        }
        ctx->sample_rate_hz = cfg->sample_rate_hz;
    }

    if (strcmp(cfg->key, "channel") == 0 && cfg->value[0] != '\0') {
        if (strchr(cfg->value, '/') != NULL || strstr(cfg->value, "..") != NULL) {
            return EDM_ERR_INVALID_ARG;
        }
        char candidate[EDM_MAX_PATH_LEN];
        snprintf(candidate, sizeof(candidate), "%.*s/%.*s",
                 180, dev->sysfs_path, 70, cfg->value);
        if (access(candidate, R_OK) != 0) {
            return EDM_ERR_NOT_FOUND;
        }
        bool was_open = ctx->channel.is_open;
        if (was_open) {
            edm_comm_close(&ctx->channel);
        }
        snprintf(ctx->channel_attr, sizeof(ctx->channel_attr), "%s", cfg->value);
        snprintf(ctx->channel_path, sizeof(ctx->channel_path), "%s", candidate);
        detect_iio_scale(dev->sysfs_path, ctx->channel_attr, ctx);
        edm_comm_channel_init(&ctx->channel, ctx->channel_path, false, dev->policy.comm_timeout_ms);
        if (was_open) {
            return edm_comm_open(&ctx->channel, O_RDONLY);
        }
    }

    return EDM_OK;
}

static edm_err_t iio_close(edm_device_record_t *dev)
{
    iio_ctx_t *ctx = dev ? (iio_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx) {
        return EDM_OK;
    }
    return edm_comm_close(&ctx->channel);
}

static void iio_destroy(edm_device_record_t *dev)
{
    if (!dev || !dev->adapter_ctx) {
        return;
    }
    iio_ctx_t *ctx = (iio_ctx_t *)dev->adapter_ctx;
    edm_comm_close(&ctx->channel);
    free(ctx);
    dev->adapter_ctx = NULL;
}

static const edm_device_ops_t g_iio_ops = {
    .initialize = iio_initialize,
    .open       = iio_open,
    .read_data  = iio_read_data,
    .write_data = NULL, /* IIO sysfs sensor channels are read-only */
    .get_status = iio_get_status,
    .configure  = iio_configure,
    .reset      = NULL,
    .close      = iio_close,
    .destroy    = iio_destroy
};

static const edm_device_adapter_t g_iio_adapter = {
    .type = EDM_DEV_TYPE_IIO,
    .iface = EDM_IFACE_IIO_SYSFS,
    .name = "iio-sysfs-adapter",
    .supported_caps = EDM_CAP_READ | EDM_CAP_CONFIGURE,
    .ops = &g_iio_ops
};

const edm_device_adapter_t *edm_iio_adapter_descriptor(void)
{
    return &g_iio_adapter;
}
