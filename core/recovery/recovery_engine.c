#include "recovery_engine.h"
#include "../abstraction/device_abstraction.h"
#include "../lifecycle/lifecycle_manager.h"
#include "../logging/logger.h"
#include "../persistence/db_manager.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EDM_RECOVERY_QUEUE_CAP   128
#define EDM_RECOVERY_HISTORY_CAP 256

typedef struct {
    char device_id[EDM_MAX_ID_LEN];
    edm_fault_type_t fault_type;
} recovery_job_t;

struct edm_recovery_engine {
    pthread_mutex_t lock;
    pthread_cond_t wake_cond;

    edm_device_registry_t *registry;
    edm_event_engine_t *events;
    edm_db_manager_t *db;

    recovery_job_t queue[EDM_RECOVERY_QUEUE_CAP];
    size_t q_head;
    size_t q_tail;
    size_t q_count;
    char active_device_id[EDM_MAX_ID_LEN];

    edm_recovery_record_t history[EDM_RECOVERY_HISTORY_CAP];
    size_t history_head;
    size_t history_count;
    uint64_t next_attempt_id;
    unsigned int rng_seed;

    bool running;
    bool stop_requested;
    pthread_t worker_thread;
};

const char *edm_recovery_strategy_str(edm_recovery_strategy_t strategy)
{
    switch (strategy) {
    case EDM_RECOVERY_REOPEN_FD:      return "REOPEN_FD";
    case EDM_RECOVERY_REINIT_ADAPTER: return "REINIT_ADAPTER";
    case EDM_RECOVERY_DEVICE_RESET:   return "DEVICE_RESET";
    case EDM_RECOVERY_MANUAL_RESET:   return "MANUAL_RESET";
    case EDM_RECOVERY_NONE:
    default:                          return "NONE";
    }
}

const char *edm_recovery_status_str(edm_recovery_status_t status)
{
    switch (status) {
    case EDM_REC_STATUS_PENDING:     return "PENDING";
    case EDM_REC_STATUS_IN_PROGRESS: return "IN_PROGRESS";
    case EDM_REC_STATUS_SUCCEEDED:   return "SUCCEEDED";
    case EDM_REC_STATUS_FAILED:      return "FAILED";
    case EDM_REC_STATUS_SKIPPED:     return "SKIPPED";
    default:                         return "UNKNOWN";
    }
}

uint32_t edm_recovery_compute_backoff_ms(uint32_t base_ms,
                                         uint32_t max_ms,
                                         uint32_t attempt_number,
                                         uint8_t jitter_pct,
                                         unsigned int *rng_seed)
{
    if (base_ms == 0) {
        return 0;
    }
    if (max_ms < base_ms) {
        max_ms = base_ms;
    }

    uint32_t shift = (attempt_number > 1 && attempt_number <= 11) ? (attempt_number - 1u) : 0u;
    if (attempt_number > 11) {
        shift = 10u;
    }

    uint64_t raw = (uint64_t)base_ms << shift;
    if (raw > max_ms) {
        raw = max_ms;
    }

    uint32_t delay = (uint32_t)raw;
    if (jitter_pct > 0 && rng_seed) {
        uint8_t clamped = (jitter_pct > 50) ? 50 : jitter_pct;
        uint32_t span = (delay * clamped) / 100u;
        if (span > 0) {
            int r = rand_r(rng_seed);
            int32_t offset = (int32_t)(r % (int)(2 * span + 1)) - (int32_t)span;
            int64_t adjusted = (int64_t)delay + offset;
            delay = (adjusted < 1) ? 1u : (uint32_t)adjusted;
        }
    }
    return delay;
}

static edm_recovery_strategy_t select_strategy(edm_fault_type_t fault_type,
                                               uint32_t attempt_number,
                                               uint32_t capabilities)
{
    if (fault_type == EDM_FAULT_DISCONNECTED ||
        fault_type == EDM_FAULT_PERMISSION_DENIED) {
        return EDM_RECOVERY_NONE;
    }

    if (attempt_number >= 3 && (capabilities & EDM_CAP_RESET)) {
        return EDM_RECOVERY_DEVICE_RESET;
    }

    switch (fault_type) {
    case EDM_FAULT_TIMEOUT:
    case EDM_FAULT_READ_FAILURE:
    case EDM_FAULT_WRITE_FAILURE:
    case EDM_FAULT_MIDDLEWARE_COMM:
        return (attempt_number == 1) ? EDM_RECOVERY_REOPEN_FD : EDM_RECOVERY_REINIT_ADAPTER;
    case EDM_FAULT_INIT_FAILURE:
    case EDM_FAULT_DRIVER_ERROR:
    case EDM_FAULT_INVALID_DATA:
    default:
        return EDM_RECOVERY_REINIT_ADAPTER;
    }
}

static void append_history(edm_recovery_engine_t *rec, const edm_recovery_record_t *record)
{
    pthread_mutex_lock(&rec->lock);
    rec->history[rec->history_head] = *record;
    rec->history_head = (rec->history_head + 1) % EDM_RECOVERY_HISTORY_CAP;
    if (rec->history_count < EDM_RECOVERY_HISTORY_CAP) {
        ++rec->history_count;
    }
    edm_db_manager_t *db = rec->db;
    pthread_mutex_unlock(&rec->lock);

    if (db) {
        (void)edm_db_insert_recovery(db, record);
    }
}

static void publish_recovery_event(edm_event_engine_t *events,
                                   edm_event_type_t type,
                                   edm_event_severity_t sev,
                                   const edm_recovery_record_t *r)
{
    if (!events || !r) {
        return;
    }
    edm_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = type;
    evt.severity = sev;
    evt.timestamp = edm_timestamp_now();
    evt.fault_type = r->trigger_fault;
    evt.error_code = r->result_code;
    snprintf(evt.device_id, sizeof(evt.device_id), "%s", r->device_id);
    snprintf(evt.message, sizeof(evt.message),
             "strategy=%s attempt=%u status=%s: %.160s",
             edm_recovery_strategy_str(r->strategy),
             r->attempt_number,
             edm_recovery_status_str(r->status),
             r->notes);
    edm_event_engine_publish(events, &evt);
}

static edm_err_t interruptible_sleep_ms(edm_recovery_engine_t *rec, uint32_t ms)
{
    if (ms == 0) {
        return EDM_OK;
    }

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(ms / 1000u);
    ts.tv_nsec += (long)((ms % 1000u) * 1000000u);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&rec->lock);
    while (!rec->stop_requested) {
        int rc = pthread_cond_timedwait(&rec->wake_cond, &rec->lock, &ts);
        if (rc == ETIMEDOUT) {
            break;
        }
    }
    bool stopped = rec->stop_requested;
    pthread_mutex_unlock(&rec->lock);

    return stopped ? EDM_ERR_INVALID_STATE : EDM_OK;
}

static edm_err_t execute_single_recovery_step(edm_recovery_engine_t *rec,
                                            const char *device_id,
                                            edm_recovery_strategy_t strategy)
{
    edm_device_record_t *dev = NULL;
    edm_err_t err = find_device(rec->registry, device_id, &dev);
    if (err != EDM_OK) {
        return err;
    }

    /* Check device is not DISCONNECTED before touching hardware. */
    pthread_mutex_lock(&dev->lock);
    edm_lifecycle_state_t st = dev->state;
    pthread_mutex_unlock(&dev->lock);

    if (st == EDM_STATE_DISCONNECTED) {
        edm_registry_release_device(rec->registry, dev);
        return EDM_ERR_DISCONNECTED;
    }

    if (st == EDM_STATE_ERROR || st == EDM_STATE_READY || st == EDM_STATE_ACTIVE) {
        (void)edm_lifecycle_transition(rec->registry, rec->events,
                                       device_id, EDM_STATE_INITIALIZING,
                                       "recovery reinitializing");
    }

    if (strategy == EDM_RECOVERY_DEVICE_RESET || strategy == EDM_RECOVERY_MANUAL_RESET) {
        if (edm_abstraction_has_capability(dev, EDM_CAP_RESET)) {
            err = edm_device_op_reset(dev);
            if (err == EDM_OK) {
                err = edm_device_op_close(dev);
                if (err == EDM_OK) {
                    err = edm_device_op_initialize(dev);
                }
                if (err == EDM_OK) {
                    err = edm_device_op_open(dev);
                }
            }
        } else {
            /* Fall back to safe close -> initialize -> open if device has no reset op. */
            (void)edm_device_op_close(dev);
            err = edm_device_op_initialize(dev);
            if (err == EDM_OK) {
                err = edm_device_op_open(dev);
            }
        }
    } else if (strategy == EDM_RECOVERY_REOPEN_FD) {
        (void)edm_device_op_close(dev);
        err = edm_device_op_open(dev);
    } else if (strategy == EDM_RECOVERY_REINIT_ADAPTER) {
        (void)edm_device_op_close(dev);
        err = edm_device_op_initialize(dev);
        if (err == EDM_OK) {
            err = edm_device_op_open(dev);
        }
    } else {
        err = EDM_ERR_UNSUPPORTED;
    }

    if (err == EDM_OK) {
        pthread_mutex_lock(&dev->lock);
        dev->consecutive_failures = 0;
        dev->health = EDM_HEALTH_HEALTHY;
        pthread_mutex_unlock(&dev->lock);
    }

    edm_registry_release_device(rec->registry, dev);

    if (err == EDM_OK) {
        (void)edm_lifecycle_transition(rec->registry, rec->events, device_id,
                                       EDM_STATE_READY, "recovery ready");
        (void)edm_lifecycle_transition(rec->registry, rec->events, device_id,
                                       EDM_STATE_ACTIVE, "recovery succeeded");
    } else {
        (void)edm_lifecycle_transition(rec->registry, rec->events, device_id,
                                       EDM_STATE_ERROR, edm_strerror(err));
    }

    return err;
}

static void run_recovery_job(edm_recovery_engine_t *rec, const recovery_job_t *job)
{
    edm_device_record_t *dev = NULL;
    if (find_device(rec->registry, job->device_id, &dev) != EDM_OK) {
        return;
    }

    pthread_mutex_lock(&dev->lock);
    edm_device_policy_config_t policy = dev->policy;
    uint32_t caps = dev->capabilities;
    edm_lifecycle_state_t state = dev->state;
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(rec->registry, dev);

    if (!policy.recovery_enabled || state == EDM_STATE_DISCONNECTED) {
        edm_recovery_record_t skipped;
        memset(&skipped, 0, sizeof(skipped));
        pthread_mutex_lock(&rec->lock);
        skipped.attempt_id = rec->next_attempt_id++;
        pthread_mutex_unlock(&rec->lock);
        snprintf(skipped.device_id, sizeof(skipped.device_id), "%s", job->device_id);
        skipped.trigger_fault = job->fault_type;
        skipped.strategy = EDM_RECOVERY_NONE;
        skipped.status = EDM_REC_STATUS_SKIPPED;
        skipped.started_at = edm_timestamp_now();
        skipped.finished_at = skipped.started_at;
        skipped.result_code = EDM_ERR_UNSUPPORTED;
        snprintf(skipped.notes, sizeof(skipped.notes), "Recovery disabled or device disconnected");
        append_history(rec, &skipped);
        return;
    }

    uint32_t max_attempts = (policy.max_retry_attempts > 0) ? policy.max_retry_attempts : 1;

    for (uint32_t attempt = 1; attempt <= max_attempts; ++attempt) {
        edm_recovery_strategy_t strategy = select_strategy(job->fault_type, attempt, caps);

        edm_recovery_record_t r;
        memset(&r, 0, sizeof(r));
        pthread_mutex_lock(&rec->lock);
        r.attempt_id = rec->next_attempt_id++;
        uint32_t backoff = edm_recovery_compute_backoff_ms(
            policy.recovery_base_backoff_ms,
            policy.recovery_max_backoff_ms,
            attempt,
            policy.recovery_jitter_pct,
            &rec->rng_seed);
        bool stopped = rec->stop_requested;
        pthread_mutex_unlock(&rec->lock);

        if (stopped) {
            break;
        }

        snprintf(r.device_id, sizeof(r.device_id), "%s", job->device_id);
        r.trigger_fault = job->fault_type;
        r.strategy = strategy;
        r.attempt_number = attempt;
        r.backoff_ms = backoff;
        r.started_at = edm_timestamp_now();

        if (strategy == EDM_RECOVERY_NONE) {
            r.status = EDM_REC_STATUS_SKIPPED;
            r.finished_at = r.started_at;
            r.result_code = EDM_ERR_UNSUPPORTED;
            snprintf(r.notes, sizeof(r.notes), "Fault %s is not automatically recoverable",
                     edm_fault_type_str(job->fault_type));
            append_history(rec, &r);
            return;
        }

        r.status = EDM_REC_STATUS_IN_PROGRESS;
        snprintf(r.notes, sizeof(r.notes), "Starting recovery attempt %u/%u", attempt, max_attempts);
        publish_recovery_event(rec->events, EDM_EVT_RECOVERY_INITIATED, EDM_SEV_INFO, &r);

        if (interruptible_sleep_ms(rec, backoff) != EDM_OK) {
            break;
        }

        edm_err_t res = execute_single_recovery_step(rec, job->device_id, strategy);
        r.finished_at = edm_timestamp_now();
        r.result_code = res;

        if (res == EDM_OK) {
            r.status = EDM_REC_STATUS_SUCCEEDED;
            snprintf(r.notes, sizeof(r.notes), "Recovered via %s on attempt %u",
                     edm_recovery_strategy_str(strategy), attempt);
            append_history(rec, &r);
            publish_recovery_event(rec->events, EDM_EVT_RECOVERY_SUCCEEDED, EDM_SEV_INFO, &r);
            EDM_LOG_INFO("recovery", job->device_id, "%s", r.notes);
            return;
        }

        r.status = EDM_REC_STATUS_FAILED;
        snprintf(r.notes, sizeof(r.notes), "Attempt %u/%u failed: %s",
                 attempt, max_attempts, edm_strerror(res));
        append_history(rec, &r);
        publish_recovery_event(rec->events, EDM_EVT_RECOVERY_FAILED,
                               (attempt == max_attempts) ? EDM_SEV_CRITICAL : EDM_SEV_WARNING, &r);
        EDM_LOG_WARN("recovery", job->device_id, res, "%s", r.notes);
    }
}

static void *recovery_worker_fn(void *arg)
{
    edm_recovery_engine_t *rec = (edm_recovery_engine_t *)arg;
    EDM_LOG_INFO("recovery", NULL, "Recovery engine worker started");

    for (;;) {
        pthread_mutex_lock(&rec->lock);
        while (rec->q_count == 0 && !rec->stop_requested) {
            pthread_cond_wait(&rec->wake_cond, &rec->lock);
        }
        if (rec->stop_requested) {
            pthread_mutex_unlock(&rec->lock);
            break;
        }

        recovery_job_t job = rec->queue[rec->q_head];
        rec->q_head = (rec->q_head + 1) % EDM_RECOVERY_QUEUE_CAP;
        --rec->q_count;
        snprintf(rec->active_device_id, sizeof(rec->active_device_id), "%s", job.device_id);
        pthread_mutex_unlock(&rec->lock);

        run_recovery_job(rec, &job);

        pthread_mutex_lock(&rec->lock);
        rec->active_device_id[0] = '\0';
        pthread_mutex_unlock(&rec->lock);
    }

    EDM_LOG_INFO("recovery", NULL, "Recovery engine worker stopped");
    return NULL;
}

edm_err_t edm_recovery_create(edm_device_registry_t *registry,
                              edm_event_engine_t *events,
                              edm_recovery_engine_t **out_rec)
{
    if (!registry || !out_rec) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_recovery_engine_t *rec = calloc(1, sizeof(*rec));
    if (!rec) {
        return EDM_ERR_NO_MEM;
    }
    if (pthread_mutex_init(&rec->lock, NULL) != 0) {
        free(rec);
        return EDM_ERR_INTERNAL;
    }
    if (pthread_cond_init(&rec->wake_cond, NULL) != 0) {
        pthread_mutex_destroy(&rec->lock);
        free(rec);
        return EDM_ERR_INTERNAL;
    }

    rec->registry = registry;
    rec->events = events;
    rec->next_attempt_id = 1;
    rec->rng_seed = (unsigned int)edm_monotonic_us();
    *out_rec = rec;
    return EDM_OK;
}

void edm_recovery_set_db(edm_recovery_engine_t *rec, edm_db_manager_t *db)
{
    if (!rec) {
        return;
    }
    pthread_mutex_lock(&rec->lock);
    rec->db = db;
    pthread_mutex_unlock(&rec->lock);
}

void edm_recovery_destroy(edm_recovery_engine_t *rec)
{
    if (!rec) {
        return;
    }
    edm_recovery_stop(rec);
    pthread_cond_destroy(&rec->wake_cond);
    pthread_mutex_destroy(&rec->lock);
    free(rec);
}

edm_err_t edm_recovery_start(edm_recovery_engine_t *rec)
{
    if (!rec) {
        return EDM_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&rec->lock);
    if (rec->running) {
        pthread_mutex_unlock(&rec->lock);
        return EDM_ERR_ALREADY_EXISTS;
    }
    rec->stop_requested = false;
    if (pthread_create(&rec->worker_thread, NULL, recovery_worker_fn, rec) != 0) {
        pthread_mutex_unlock(&rec->lock);
        return EDM_ERR_INTERNAL;
    }
    rec->running = true;
    pthread_mutex_unlock(&rec->lock);
    return EDM_OK;
}

void edm_recovery_stop(edm_recovery_engine_t *rec)
{
    if (!rec) {
        return;
    }
    pthread_mutex_lock(&rec->lock);
    if (!rec->running) {
        pthread_mutex_unlock(&rec->lock);
        return;
    }
    rec->stop_requested = true;
    pthread_cond_broadcast(&rec->wake_cond);
    pthread_t th = rec->worker_thread;
    rec->running = false;
    pthread_mutex_unlock(&rec->lock);

    pthread_join(th, NULL);
}

edm_err_t edm_recovery_schedule(edm_recovery_engine_t *rec,
                                const char *device_id,
                                edm_fault_type_t fault_type)
{
    if (!rec || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&rec->lock);
    if (rec->stop_requested) {
        pthread_mutex_unlock(&rec->lock);
        return EDM_ERR_INVALID_STATE;
    }

    /* Coalesce duplicate recovery requests already pending or executing for this device. */
    if (strcmp(rec->active_device_id, device_id) == 0) {
        pthread_mutex_unlock(&rec->lock);
        return EDM_OK;
    }
    for (size_t i = 0; i < rec->q_count; ++i) {
        size_t idx = (rec->q_head + i) % EDM_RECOVERY_QUEUE_CAP;
        if (strcmp(rec->queue[idx].device_id, device_id) == 0) {
            pthread_mutex_unlock(&rec->lock);
            return EDM_OK;
        }
    }

    if (rec->q_count >= EDM_RECOVERY_QUEUE_CAP) {
        pthread_mutex_unlock(&rec->lock);
        return EDM_ERR_QUEUE_FULL;
    }

    recovery_job_t *slot = &rec->queue[rec->q_tail];
    snprintf(slot->device_id, sizeof(slot->device_id), "%s", device_id);
    slot->fault_type = fault_type;
    rec->q_tail = (rec->q_tail + 1) % EDM_RECOVERY_QUEUE_CAP;
    ++rec->q_count;
    pthread_cond_signal(&rec->wake_cond);
    pthread_mutex_unlock(&rec->lock);
    return EDM_OK;
}

edm_err_t edm_recovery_manual_reset(edm_recovery_engine_t *rec,
                                    const char *device_id,
                                    edm_recovery_record_t *out_record)
{
    if (!rec || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    edm_recovery_record_t r;
    memset(&r, 0, sizeof(r));
    pthread_mutex_lock(&rec->lock);
    r.attempt_id = rec->next_attempt_id++;
    pthread_mutex_unlock(&rec->lock);

    snprintf(r.device_id, sizeof(r.device_id), "%s", device_id);
    r.trigger_fault = EDM_FAULT_NONE;
    r.strategy = EDM_RECOVERY_MANUAL_RESET;
    r.status = EDM_REC_STATUS_IN_PROGRESS;
    r.attempt_number = 1;
    r.started_at = edm_timestamp_now();
    snprintf(r.notes, sizeof(r.notes), "Manual reset initiated");
    publish_recovery_event(rec->events, EDM_EVT_RECOVERY_INITIATED, EDM_SEV_INFO, &r);

    edm_err_t res = execute_single_recovery_step(rec, device_id, EDM_RECOVERY_MANUAL_RESET);
    r.finished_at = edm_timestamp_now();
    r.result_code = res;

    if (res == EDM_OK) {
        r.status = EDM_REC_STATUS_SUCCEEDED;
        snprintf(r.notes, sizeof(r.notes), "Manual reset succeeded");
        publish_recovery_event(rec->events, EDM_EVT_RECOVERY_SUCCEEDED, EDM_SEV_INFO, &r);
    } else {
        r.status = EDM_REC_STATUS_FAILED;
        snprintf(r.notes, sizeof(r.notes), "Manual reset failed: %s", edm_strerror(res));
        publish_recovery_event(rec->events, EDM_EVT_RECOVERY_FAILED, EDM_SEV_ERROR, &r);
    }

    append_history(rec, &r);
    if (out_record) {
        *out_record = r;
    }
    return res;
}

edm_err_t edm_recovery_get_history(edm_recovery_engine_t *rec,
                                   const char *device_id,
                                   edm_recovery_record_t *out_records,
                                   size_t max_records,
                                   size_t *out_count)
{
    if (!rec || !out_count || (max_records > 0 && !out_records)) {
        return EDM_ERR_INVALID_ARG;
    }

    *out_count = 0;
    pthread_mutex_lock(&rec->lock);

    size_t start = (rec->history_count == EDM_RECOVERY_HISTORY_CAP) ? rec->history_head : 0;
    size_t copied = 0;
    bool filter = (device_id && device_id[0] != '\0');

    for (size_t i = 0; i < rec->history_count && copied < max_records; ++i) {
        size_t idx = (start + i) % EDM_RECOVERY_HISTORY_CAP;
        const edm_recovery_record_t *r = &rec->history[idx];
        if (!filter || strcmp(r->device_id, device_id) == 0) {
            out_records[copied++] = *r;
        }
    }

    *out_count = copied;
    pthread_mutex_unlock(&rec->lock);
    return EDM_OK;
}
