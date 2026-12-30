#include "fault_detector.h"
#include "../lifecycle/lifecycle_manager.h"
#include "../logging/logger.h"
#include "../recovery/recovery_engine.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EDM_FAULT_HISTORY_CAP 256

typedef struct {
    bool in_use;
    char device_id[EDM_MAX_ID_LEN];
    uint32_t streak;
    edm_fault_type_t last_fault;
    edm_timestamp_t last_at;
} fault_slot_t;

struct edm_fault_detector {
    pthread_mutex_t lock;
    edm_device_registry_t *registry;
    edm_event_engine_t *events;
    edm_recovery_engine_t *recovery;

    fault_slot_t slots[EDM_MAX_DEVICES];
    edm_fault_record_t history[EDM_FAULT_HISTORY_CAP];
    size_t history_head;
    size_t history_count;
};

edm_fault_type_t edm_fault_classify_error(edm_err_t err, int sys_errno, bool is_write)
{
    if (err == EDM_ERR_DISCONNECTED || sys_errno == ENODEV ||
        sys_errno == ENXIO || sys_errno == EPIPE || sys_errno == ECONNRESET) {
        return EDM_FAULT_DISCONNECTED;
    }
    if (err == EDM_ERR_PERM || sys_errno == EACCES || sys_errno == EPERM) {
        return EDM_FAULT_PERMISSION_DENIED;
    }
    if (err == EDM_ERR_TIMEOUT || sys_errno == ETIMEDOUT || sys_errno == EAGAIN) {
        return EDM_FAULT_TIMEOUT;
    }
    if (err == EDM_ERR_INVALID_DATA) {
        return EDM_FAULT_INVALID_DATA;
    }
    if (err == EDM_ERR_COMM) {
        return EDM_FAULT_MIDDLEWARE_COMM;
    }
    if (err == EDM_ERR_UNSUPPORTED || sys_errno == ENOTTY || sys_errno == EINVAL) {
        return EDM_FAULT_DRIVER_ERROR;
    }
    if (err == EDM_ERR_IO) {
        return is_write ? EDM_FAULT_WRITE_FAILURE : EDM_FAULT_READ_FAILURE;
    }
    if (err == EDM_ERR_NOT_FOUND || err == EDM_ERR_INVALID_STATE) {
        return EDM_FAULT_INIT_FAILURE;
    }
    return EDM_FAULT_DRIVER_ERROR;
}

static fault_slot_t *find_or_alloc_slot_locked(edm_fault_detector_t *fd, const char *device_id)
{
    fault_slot_t *free_slot = NULL;
    for (size_t i = 0; i < EDM_MAX_DEVICES; ++i) {
        if (fd->slots[i].in_use && strcmp(fd->slots[i].device_id, device_id) == 0) {
            return &fd->slots[i];
        }
        if (!fd->slots[i].in_use && !free_slot) {
            free_slot = &fd->slots[i];
        }
    }
    if (free_slot) {
        memset(free_slot, 0, sizeof(*free_slot));
        free_slot->in_use = true;
        snprintf(free_slot->device_id, sizeof(free_slot->device_id), "%s", device_id);
    }
    return free_slot;
}

edm_err_t edm_fault_detector_create(edm_device_registry_t *registry,
                                    edm_event_engine_t *events,
                                    edm_recovery_engine_t *recovery,
                                    edm_fault_detector_t **out_fd)
{
    if (!registry || !out_fd) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_fault_detector_t *fd = calloc(1, sizeof(*fd));
    if (!fd) {
        return EDM_ERR_NO_MEM;
    }
    if (pthread_mutex_init(&fd->lock, NULL) != 0) {
        free(fd);
        return EDM_ERR_INTERNAL;
    }

    fd->registry = registry;
    fd->events = events;
    fd->recovery = recovery;
    *out_fd = fd;
    return EDM_OK;
}

void edm_fault_detector_destroy(edm_fault_detector_t *fd)
{
    if (!fd) {
        return;
    }
    pthread_mutex_destroy(&fd->lock);
    free(fd);
}

edm_err_t edm_fault_report(edm_fault_detector_t *fd,
                           const char *device_id,
                           edm_err_t err,
                           int sys_errno,
                           bool is_write,
                           const char *detail)
{
    if (!fd || !device_id || device_id[0] == '\0' || err == EDM_OK) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_fault_type_t ftype = edm_fault_classify_error(err, sys_errno, is_write);

    /* Query device policy threshold outside fd->lock to preserve lock hierarchy. */
    uint32_t threshold = 3;
    edm_lifecycle_state_t cur_state = EDM_STATE_NOT_DISCOVERED;
    bool recovery_enabled = true;

    edm_device_record_t *dev = NULL;
    edm_err_t ferr = find_device(fd->registry, device_id, &dev);
    if (ferr != EDM_OK) {
        return ferr;
    }

    pthread_mutex_lock(&dev->lock);
    threshold = (dev->policy.fault_threshold > 0) ? dev->policy.fault_threshold : 3;
    recovery_enabled = dev->policy.recovery_enabled;
    cur_state = dev->state;
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(fd->registry, dev);

    pthread_mutex_lock(&fd->lock);
    fault_slot_t *slot = find_or_alloc_slot_locked(fd, device_id);
    uint32_t streak = 1;
    if (slot) {
        slot->streak++;
        slot->last_fault = ftype;
        slot->last_at = edm_timestamp_now();
        streak = slot->streak;
    }

    edm_fault_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "%s", device_id);
    rec.fault_type = ftype;
    rec.error_code = err;
    rec.sys_errno = sys_errno;
    rec.consecutive_count = streak;
    rec.detected_at = edm_timestamp_now();
    snprintf(rec.detail, sizeof(rec.detail), "%s",
             (detail && detail[0] != '\0') ? detail : edm_strerror(err));

    fd->history[fd->history_head] = rec;
    fd->history_head = (fd->history_head + 1) % EDM_FAULT_HISTORY_CAP;
    if (fd->history_count < EDM_FAULT_HISTORY_CAP) {
        ++fd->history_count;
    }
    pthread_mutex_unlock(&fd->lock);

    bool trip_fault = (streak >= threshold) ||
                      (ftype == EDM_FAULT_DISCONNECTED) ||
                      (ftype == EDM_FAULT_PERMISSION_DENIED);

    if (!trip_fault) {
        /* Debounce single transient glitches: mark DEGRADED without tripping ERROR yet. */
        if (cur_state == EDM_STATE_ACTIVE || cur_state == EDM_STATE_READY) {
            (void)update_device_status(fd->registry, device_id,
                                       cur_state, true, EDM_HEALTH_DEGRADED);
        }
        EDM_LOG_WARN("fault", device_id, err,
                     "Transient fault %s (%u/%u): %s",
                     edm_fault_type_str(ftype), streak, threshold, rec.detail);
        return EDM_OK;
    }

    EDM_LOG_ERR("fault", device_id, err,
                "Fault confirmed type=%s streak=%u/%u detail=%s",
                edm_fault_type_str(ftype), streak, threshold, rec.detail);

    if (ftype == EDM_FAULT_DISCONNECTED) {
        if (cur_state != EDM_STATE_DISCONNECTED) {
            (void)edm_lifecycle_transition(fd->registry, fd->events, device_id,
                                           EDM_STATE_DISCONNECTED, rec.detail);
        }
    } else if (cur_state != EDM_STATE_ERROR && cur_state != EDM_STATE_DISCONNECTED) {
        (void)edm_lifecycle_transition(fd->registry, fd->events, device_id,
                                       EDM_STATE_ERROR, rec.detail);
    }

    if (fd->events) {
        edm_event_t evt;
        memset(&evt, 0, sizeof(evt));
        evt.type = EDM_EVT_DEVICE_FAILURE;
        evt.severity = EDM_SEV_ERROR;
        evt.fault_type = ftype;
        evt.error_code = err;
        evt.timestamp = rec.detected_at;
        snprintf(evt.device_id, sizeof(evt.device_id), "%s", device_id);
        snprintf(evt.message, sizeof(evt.message), "%.32s: %.210s",
                 edm_fault_type_str(ftype), rec.detail);
        edm_event_engine_publish(fd->events, &evt);
    }

    if (fd->recovery && recovery_enabled &&
        ftype != EDM_FAULT_DISCONNECTED &&
        ftype != EDM_FAULT_PERMISSION_DENIED) {
        (void)edm_recovery_schedule(fd->recovery, device_id, ftype);
    }

    return EDM_OK;
}

edm_err_t edm_fault_clear(edm_fault_detector_t *fd, const char *device_id)
{
    if (!fd || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&fd->lock);
    for (size_t i = 0; i < EDM_MAX_DEVICES; ++i) {
        if (fd->slots[i].in_use && strcmp(fd->slots[i].device_id, device_id) == 0) {
            fd->slots[i].streak = 0;
            fd->slots[i].last_fault = EDM_FAULT_NONE;
            break;
        }
    }
    pthread_mutex_unlock(&fd->lock);
    return EDM_OK;
}

edm_err_t edm_fault_get_recent(const edm_fault_detector_t *fd,
                               const char *device_id,
                               edm_fault_record_t *out_records,
                               size_t max_records,
                               size_t *out_count)
{
    if (!fd || !out_count || (max_records > 0 && !out_records)) {
        return EDM_ERR_INVALID_ARG;
    }

    *out_count = 0;
    pthread_mutex_t *mtx = (pthread_mutex_t *)&fd->lock;
    pthread_mutex_lock(mtx);

    size_t start = (fd->history_count == EDM_FAULT_HISTORY_CAP) ? fd->history_head : 0;
    size_t copied = 0;
    bool filter = (device_id && device_id[0] != '\0');

    for (size_t i = 0; i < fd->history_count && copied < max_records; ++i) {
        size_t idx = (start + i) % EDM_FAULT_HISTORY_CAP;
        const edm_fault_record_t *r = &fd->history[idx];
        if (!filter || strcmp(r->device_id, device_id) == 0) {
            out_records[copied++] = *r;
        }
    }

    *out_count = copied;
    pthread_mutex_unlock(mtx);
    return EDM_OK;
}
