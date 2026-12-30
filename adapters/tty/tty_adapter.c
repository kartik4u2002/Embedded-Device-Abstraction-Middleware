#include "tty_adapter.h"
#include "../../core/communication/comm_engine.h"
#include "../../core/logging/logger.h"
#include "../../core/registry/device_registry.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
    edm_comm_channel_t channel;
    uint32_t baud_rate;
    struct termios saved_termios;
    bool has_saved_termios;
} tty_ctx_t;

static speed_t map_baud_rate(uint32_t baud, bool *valid)
{
    *valid = true;
    switch (baud) {
    case 9600:   return B9600;
    case 19200:  return B19200;
    case 38400:  return B38400;
    case 57600:  return B57600;
    case 115200: return B115200;
    default:
        *valid = false;
        return B115200;
    }
}

static edm_err_t apply_termios_8n1(int fd, uint32_t baud_rate)
{
    struct termios tio;
    if (tcgetattr(fd, &tio) < 0) {
        return (errno == ENOTTY) ? EDM_ERR_UNSUPPORTED : EDM_ERR_IO;
    }

    bool ok = false;
    speed_t spd = map_baud_rate(baud_rate, &ok);
    if (!ok) {
        return EDM_ERR_CONFIG;
    }

    cfsetispeed(&tio, spd);
    cfsetospeed(&tio, spd);

    /* Configure raw 8N1 mode without software flow control or canonical line editing. */
    tio.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    tio.c_oflag &= (tcflag_t)~OPOST;
    tio.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    tio.c_cflag &= (tcflag_t)~(CSIZE | PARENB | CSTOPB);
    tio.c_cflag |= (tcflag_t)(CS8 | CREAD | CLOCAL);

    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;

    if (tcsetattr(fd, TCSANOW, &tio) < 0) {
        return EDM_ERR_IO;
    }
    return EDM_OK;
}

static edm_err_t tty_initialize(edm_device_record_t *dev)
{
    if (!dev || dev->dev_path[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    tty_ctx_t *ctx = dev->adapter_ctx;
    if (!ctx) {
        ctx = calloc(1, sizeof(*ctx));
        if (!ctx) {
            return EDM_ERR_NO_MEM;
        }
        dev->adapter_ctx = ctx;
    }

    ctx->baud_rate = 115200;
    ctx->has_saved_termios = false;
    edm_comm_channel_init(&ctx->channel, dev->dev_path, true, dev->policy.comm_timeout_ms);
    return EDM_OK;
}

static edm_err_t tty_open(edm_device_record_t *dev)
{
    tty_ctx_t *ctx = dev ? (tty_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx) {
        return EDM_ERR_INVALID_STATE;
    }
    if (ctx->channel.is_open) {
        return EDM_OK;
    }

    /* O_NOCTTY ensures opening a serial port never makes it the daemon's controlling terminal. */
    edm_err_t err = edm_comm_open(&ctx->channel, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (err != EDM_OK) {
        return err;
    }

    if (tcgetattr(ctx->channel.fd, &ctx->saved_termios) == 0) {
        ctx->has_saved_termios = true;
    }

    err = apply_termios_8n1(ctx->channel.fd, ctx->baud_rate);
    if (err != EDM_OK) {
        EDM_LOG_WARN("tty", dev->device_id, err,
                     "Failed to apply initial 8N1 termios on %s", dev->dev_path);
    }

    return EDM_OK;
}

static edm_err_t tty_read_data(edm_device_record_t *dev, edm_device_data_t *out_data)
{
    tty_ctx_t *ctx = dev ? (tty_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_data || !out_data->data || out_data->data_cap == 0) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open) {
        return EDM_ERR_DISCONNECTED;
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

static edm_err_t tty_write_data(edm_device_record_t *dev,
                                const void *buf,
                                size_t len,
                                size_t *out_written)
{
    tty_ctx_t *ctx = dev ? (tty_ctx_t *)dev->adapter_ctx : NULL;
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

static edm_err_t tty_get_status(edm_device_record_t *dev, edm_health_status_t *out_status)
{
    tty_ctx_t *ctx = dev ? (tty_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !out_status) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ctx->channel.is_open || ctx->channel.fd < 0) {
        *out_status = EDM_HEALTH_OFFLINE;
        return EDM_ERR_DISCONNECTED;
    }

    struct termios tio;
    if (tcgetattr(ctx->channel.fd, &tio) < 0) {
        *out_status = EDM_HEALTH_CRITICAL;
        return EDM_ERR_IO;
    }

    *out_status = EDM_HEALTH_HEALTHY;
    return EDM_OK;
}

static edm_err_t tty_configure(edm_device_record_t *dev, const edm_adapter_config_t *cfg)
{
    tty_ctx_t *ctx = dev ? (tty_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !cfg) {
        return EDM_ERR_INVALID_ARG;
    }

    uint32_t new_baud = (cfg->baud_rate > 0) ? cfg->baud_rate : ctx->baud_rate;
    bool ok = false;
    (void)map_baud_rate(new_baud, &ok);
    if (!ok) {
        return EDM_ERR_CONFIG;
    }

    ctx->baud_rate = new_baud;
    if (cfg->timeout_ms >= 10 && cfg->timeout_ms <= 60000) {
        ctx->channel.default_timeout_ms = cfg->timeout_ms;
    }

    if (ctx->channel.is_open && ctx->channel.fd >= 0) {
        return apply_termios_8n1(ctx->channel.fd, ctx->baud_rate);
    }
    return EDM_OK;
}

static edm_err_t tty_reset(edm_device_record_t *dev)
{
    tty_ctx_t *ctx = dev ? (tty_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx || !ctx->channel.is_open || ctx->channel.fd < 0) {
        return EDM_ERR_DISCONNECTED;
    }
    if (tcflush(ctx->channel.fd, TCIOFLUSH) < 0) {
        return EDM_ERR_IO;
    }
    return EDM_OK;
}

static edm_err_t tty_close(edm_device_record_t *dev)
{
    tty_ctx_t *ctx = dev ? (tty_ctx_t *)dev->adapter_ctx : NULL;
    if (!ctx) {
        return EDM_OK;
    }
    if (ctx->channel.is_open && ctx->channel.fd >= 0 && ctx->has_saved_termios) {
        tcsetattr(ctx->channel.fd, TCSANOW, &ctx->saved_termios);
    }
    return edm_comm_close(&ctx->channel);
}

static void tty_destroy(edm_device_record_t *dev)
{
    if (!dev || !dev->adapter_ctx) {
        return;
    }
    tty_ctx_t *ctx = (tty_ctx_t *)dev->adapter_ctx;
    if (ctx->channel.is_open && ctx->channel.fd >= 0 && ctx->has_saved_termios) {
        tcsetattr(ctx->channel.fd, TCSANOW, &ctx->saved_termios);
    }
    edm_comm_close(&ctx->channel);
    free(ctx);
    dev->adapter_ctx = NULL;
}

static const edm_device_ops_t g_tty_ops = {
    .initialize = tty_initialize,
    .open       = tty_open,
    .read_data  = tty_read_data,
    .write_data = tty_write_data,
    .get_status = tty_get_status,
    .configure  = tty_configure,
    .reset      = tty_reset,
    .close      = tty_close,
    .destroy    = tty_destroy
};

static const edm_device_adapter_t g_tty_adapter = {
    .type = EDM_DEV_TYPE_TTY,
    .iface = EDM_IFACE_TTY_TERMIOS,
    .name = "tty-termios-adapter",
    .supported_caps = EDM_CAP_READ | EDM_CAP_WRITE | EDM_CAP_CONFIGURE |
                      EDM_CAP_RESET | EDM_CAP_POLL_EPOLL | EDM_CAP_IOCTL,
    .ops = &g_tty_ops
};

const edm_device_adapter_t *edm_tty_adapter_descriptor(void)
{
    return &g_tty_adapter;
}
