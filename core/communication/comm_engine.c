#include "comm_engine.h"
#include "../logging/logger.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <unistd.h>

static edm_err_t map_errno(int err)
{
    switch (err) {
    case EACCES:
    case EPERM:
        return EDM_ERR_PERM;
    case ENODEV:
    case ENXIO:
    case EPIPE:
    case ECONNRESET:
        return EDM_ERR_DISCONNECTED;
    case ETIMEDOUT:
    case EAGAIN:
#if EAGAIN != EWOULDBLOCK
    case EWOULDBLOCK:
#endif
        return EDM_ERR_TIMEOUT;
    case EBUSY:
        return EDM_ERR_BUSY;
    case ENOENT:
        return EDM_ERR_NOT_FOUND;
    case EINVAL:
    case ENOTTY:
        return EDM_ERR_UNSUPPORTED;
    default:
        return EDM_ERR_IO;
    }
}

void edm_comm_channel_init(edm_comm_channel_t *ch,
                           const char *device_path,
                           bool supports_epoll,
                           uint32_t default_timeout_ms)
{
    if (!ch) {
        return;
    }
    memset(ch, 0, sizeof(*ch));
    ch->fd = -1;
    ch->is_open = false;
    ch->supports_epoll = supports_epoll;
    ch->default_timeout_ms = (default_timeout_ms > 0) ? default_timeout_ms : 1000;
    if (device_path) {
        snprintf(ch->device_path, sizeof(ch->device_path), "%s", device_path);
    }
}

edm_err_t edm_comm_open(edm_comm_channel_t *ch, int open_flags)
{
    int fd;

    if (!ch || ch->device_path[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }
    if (ch->is_open && ch->fd >= 0) {
        return EDM_ERR_ALREADY_EXISTS;
    }

    /* Always set O_CLOEXEC so daemon child processes never inherit device fds. */
    fd = open(ch->device_path, open_flags | O_CLOEXEC);
    if (fd < 0) {
        int saved = errno;
        EDM_LOG_WARN("comm", ch->device_path, map_errno(saved),
                     "open(%s) failed: %s", ch->device_path, strerror(saved));
        return map_errno(saved);
    }

    ch->fd = fd;
    ch->is_open = true;
    return EDM_OK;
}

edm_err_t edm_comm_close(edm_comm_channel_t *ch)
{
    if (!ch) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ch->is_open || ch->fd < 0) {
        ch->fd = -1;
        ch->is_open = false;
        return EDM_OK;
    }

    /* On Linux, do not retry close() on EINTR because the fd is already closed. */
    int rc = close(ch->fd);
    int saved = errno;
    ch->fd = -1;
    ch->is_open = false;

    if (rc < 0 && saved != EINTR) {
        return map_errno(saved);
    }
    return EDM_OK;
}

static edm_err_t wait_fd_epoll(int fd, uint32_t events, uint32_t timeout_ms)
{
    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) {
        return map_errno(errno);
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.fd = fd;

    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
        int saved = errno;
        close(epfd);
        /* Kernel returns EPERM from epoll_ctl when an fd does not implement poll(). */
        return (saved == EPERM) ? EDM_ERR_UNSUPPORTED : map_errno(saved);
    }

    struct epoll_event out_ev;
    int nfds;
    do {
        nfds = epoll_wait(epfd, &out_ev, 1, (int)timeout_ms);
    } while (nfds < 0 && errno == EINTR);

    int saved = errno;
    close(epfd);

    if (nfds < 0) {
        return map_errno(saved);
    }
    if (nfds == 0) {
        return EDM_ERR_TIMEOUT;
    }
    if ((out_ev.events & (EPOLLERR | EPOLLHUP)) && !(out_ev.events & events)) {
        return (out_ev.events & EPOLLHUP) ? EDM_ERR_DISCONNECTED : EDM_ERR_IO;
    }
    return EDM_OK;
}

edm_err_t edm_comm_read(edm_comm_channel_t *ch,
                        void *buf,
                        size_t len,
                        size_t *out_bytes_read,
                        uint32_t timeout_ms)
{
    uint64_t t_start;
    uint32_t effective_timeout;

    if (out_bytes_read) {
        *out_bytes_read = 0;
    }
    if (!ch || !buf || len == 0) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ch->is_open || ch->fd < 0) {
        return EDM_ERR_DISCONNECTED;
    }

    effective_timeout = (timeout_ms > 0) ? timeout_ms : ch->default_timeout_ms;
    t_start = edm_monotonic_us();

    if (ch->supports_epoll) {
        edm_err_t werr = wait_fd_epoll(ch->fd, EPOLLIN, effective_timeout);
        if (werr == EDM_ERR_UNSUPPORTED) {
            ch->supports_epoll = false;
        } else if (werr != EDM_OK) {
            ch->last_latency_us = edm_monotonic_us() - t_start;
            return werr;
        }
    }

    ssize_t n;
    do {
        n = read(ch->fd, buf, len);
    } while (n < 0 && errno == EINTR);

    ch->last_latency_us = edm_monotonic_us() - t_start;

    if (n < 0) {
        return map_errno(errno);
    }
    if (out_bytes_read) {
        *out_bytes_read = (size_t)n;
    }
    return EDM_OK;
}

edm_err_t edm_comm_write(edm_comm_channel_t *ch,
                         const void *buf,
                         size_t len,
                         size_t *out_bytes_written,
                         uint32_t timeout_ms)
{
    uint64_t t_start;
    uint32_t effective_timeout;

    if (out_bytes_written) {
        *out_bytes_written = 0;
    }
    if (!ch || !buf || len == 0) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ch->is_open || ch->fd < 0) {
        return EDM_ERR_DISCONNECTED;
    }

    effective_timeout = (timeout_ms > 0) ? timeout_ms : ch->default_timeout_ms;
    t_start = edm_monotonic_us();

    if (ch->supports_epoll) {
        edm_err_t werr = wait_fd_epoll(ch->fd, EPOLLOUT, effective_timeout);
        if (werr == EDM_ERR_UNSUPPORTED) {
            ch->supports_epoll = false;
        } else if (werr != EDM_OK) {
            ch->last_latency_us = edm_monotonic_us() - t_start;
            return werr;
        }
    }

    ssize_t n;
    do {
        n = write(ch->fd, buf, len);
    } while (n < 0 && errno == EINTR);

    ch->last_latency_us = edm_monotonic_us() - t_start;

    if (n < 0) {
        return map_errno(errno);
    }
    if (out_bytes_written) {
        *out_bytes_written = (size_t)n;
    }
    return EDM_OK;
}

edm_err_t edm_comm_ioctl(edm_comm_channel_t *ch,
                         unsigned long request,
                         void *arg)
{
    uint64_t t_start;
    int rc;

    if (!ch) {
        return EDM_ERR_INVALID_ARG;
    }
    if (!ch->is_open || ch->fd < 0) {
        return EDM_ERR_DISCONNECTED;
    }

    t_start = edm_monotonic_us();
    do {
        rc = ioctl(ch->fd, request, arg);
    } while (rc < 0 && errno == EINTR);
    ch->last_latency_us = edm_monotonic_us() - t_start;

    if (rc < 0) {
        return map_errno(errno);
    }
    return EDM_OK;
}
