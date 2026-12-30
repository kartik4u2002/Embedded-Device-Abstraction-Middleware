#ifndef EDM_COMM_ENGINE_H
#define EDM_COMM_ENGINE_H

#include "../common/edm_errors.h"
#include "../common/edm_types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file comm_engine.h
 * @brief Low-level POSIX fd communication, epoll readiness (when supported),
 *        timeout enforcement, and latency measurement.
 */

typedef struct {
    int fd;
    bool is_open;
    bool supports_epoll;
    uint32_t default_timeout_ms;
    uint64_t last_latency_us;
    char device_path[EDM_MAX_PATH_LEN];
} edm_comm_channel_t;

void edm_comm_channel_init(edm_comm_channel_t *ch,
                           const char *device_path,
                           bool supports_epoll,
                           uint32_t default_timeout_ms);

edm_err_t edm_comm_open(edm_comm_channel_t *ch, int open_flags);
edm_err_t edm_comm_close(edm_comm_channel_t *ch);

edm_err_t edm_comm_read(edm_comm_channel_t *ch,
                        void *buf,
                        size_t len,
                        size_t *out_bytes_read,
                        uint32_t timeout_ms);

edm_err_t edm_comm_write(edm_comm_channel_t *ch,
                         const void *buf,
                         size_t len,
                         size_t *out_bytes_written,
                         uint32_t timeout_ms);

edm_err_t edm_comm_ioctl(edm_comm_channel_t *ch,
                         unsigned long request,
                         void *arg);

#ifdef __cplusplus
}
#endif

#endif /* EDM_COMM_ENGINE_H */
