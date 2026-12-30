#include "event_engine.h"
#include "../logging/logger.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EDM_MAX_SUBSCRIBERS 16
#define EDM_EVENT_HISTORY_CAP 512

typedef struct {
    edm_event_handler_fn handler;
    void *user_ctx;
} subscriber_slot_t;

struct edm_event_engine {
    pthread_mutex_t lock;
    pthread_cond_t not_empty;
    pthread_cond_t drained_cond;

    edm_event_t *queue;
    size_t capacity;
    size_t head;
    size_t tail;
    size_t count;

    edm_event_t history[EDM_EVENT_HISTORY_CAP];
    size_t history_head;
    size_t history_count;

    subscriber_slot_t subscribers[EDM_MAX_SUBSCRIBERS];
    size_t subscriber_count;

    uint64_t next_event_id;
    uint64_t dropped_count;
    uint64_t processed_count;

    bool running;
    bool stop_requested;
    bool dispatching;
    pthread_t worker_thread;
};

const char *edm_event_type_str(edm_event_type_t type)
{
    switch (type) {
    case EDM_EVT_DEVICE_DISCOVERED:   return "DEVICE_DISCOVERED";
    case EDM_EVT_DEVICE_REGISTERED:   return "DEVICE_REGISTERED";
    case EDM_EVT_DEVICE_INITIALIZED:  return "DEVICE_INITIALIZED";
    case EDM_EVT_DEVICE_ACTIVATED:    return "DEVICE_ACTIVATED";
    case EDM_EVT_DEVICE_DISCONNECTED: return "DEVICE_DISCONNECTED";
    case EDM_EVT_DEVICE_RECONNECTED:  return "DEVICE_RECONNECTED";
    case EDM_EVT_DEVICE_FAILURE:      return "DEVICE_FAILURE";
    case EDM_EVT_RECOVERY_INITIATED:  return "RECOVERY_INITIATED";
    case EDM_EVT_RECOVERY_SUCCEEDED:  return "RECOVERY_SUCCEEDED";
    case EDM_EVT_RECOVERY_FAILED:     return "RECOVERY_FAILED";
    case EDM_EVT_CONFIG_CHANGED:      return "CONFIG_CHANGED";
    case EDM_EVT_STATE_CHANGED:       return "STATE_CHANGED";
    case EDM_EVT_NONE:
    default:                          return "NONE";
    }
}

const char *edm_event_severity_str(edm_event_severity_t sev)
{
    switch (sev) {
    case EDM_SEV_INFO:     return "INFO";
    case EDM_SEV_WARNING:  return "WARNING";
    case EDM_SEV_ERROR:    return "ERROR";
    case EDM_SEV_CRITICAL: return "CRITICAL";
    default:               return "UNKNOWN";
    }
}

static void record_history_locked(edm_event_engine_t *engine, const edm_event_t *evt)
{
    engine->history[engine->history_head] = *evt;
    engine->history_head = (engine->history_head + 1) % EDM_EVENT_HISTORY_CAP;
    if (engine->history_count < EDM_EVENT_HISTORY_CAP) {
        ++engine->history_count;
    }
}

/* Evict the oldest low-severity (INFO) entry so ERROR/CRITICAL events survive backpressure. */
static bool try_evict_oldest_info_locked(edm_event_engine_t *engine)
{
    for (size_t offset = 0; offset < engine->count; ++offset) {
        size_t idx = (engine->head + offset) % engine->capacity;
        if (engine->queue[idx].severity == EDM_SEV_INFO) {
            /* Shift preceding elements forward by 1 to close the gap at idx. */
            for (size_t j = offset; j > 0; --j) {
                size_t cur = (engine->head + j) % engine->capacity;
                size_t prev = (engine->head + j - 1) % engine->capacity;
                engine->queue[cur] = engine->queue[prev];
            }
            engine->head = (engine->head + 1) % engine->capacity;
            --engine->count;
            ++engine->dropped_count;
            return true;
        }
    }
    return false;
}

static void *event_worker_fn(void *arg)
{
    edm_event_engine_t *engine = (edm_event_engine_t *)arg;

    EDM_LOG_INFO("events", NULL, "Event worker thread started");

    for (;;) {
        pthread_mutex_lock(&engine->lock);
        while (engine->count == 0 && !engine->stop_requested) {
            pthread_cond_wait(&engine->not_empty, &engine->lock);
        }

        if (engine->count == 0 && engine->stop_requested) {
            pthread_mutex_unlock(&engine->lock);
            break;
        }

        edm_event_t evt = engine->queue[engine->head];
        engine->head = (engine->head + 1) % engine->capacity;
        --engine->count;
        engine->dispatching = true;
        record_history_locked(engine, &evt);
        ++engine->processed_count;

        /* Copy subscriber table so callbacks execute completely outside engine->lock. */
        subscriber_slot_t subs[EDM_MAX_SUBSCRIBERS];
        size_t sub_count = engine->subscriber_count;
        if (sub_count > 0) {
            memcpy(subs, engine->subscribers, sub_count * sizeof(subscriber_slot_t));
        }

        pthread_mutex_unlock(&engine->lock);

        for (size_t i = 0; i < sub_count; ++i) {
            if (subs[i].handler) {
                subs[i].handler(&evt, subs[i].user_ctx);
            }
        }

        pthread_mutex_lock(&engine->lock);
        engine->dispatching = false;
        if (engine->count == 0) {
            pthread_cond_broadcast(&engine->drained_cond);
        }
        pthread_mutex_unlock(&engine->lock);
    }

    EDM_LOG_INFO("events", NULL, "Event worker thread stopped");
    return NULL;
}

edm_err_t edm_event_engine_create(size_t capacity, edm_event_engine_t **out_engine)
{
    if (capacity == 0 || !out_engine) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_event_engine_t *engine = calloc(1, sizeof(*engine));
    if (!engine) {
        return EDM_ERR_NO_MEM;
    }

    engine->queue = calloc(capacity, sizeof(edm_event_t));
    if (!engine->queue) {
        free(engine);
        return EDM_ERR_NO_MEM;
    }

    if (pthread_mutex_init(&engine->lock, NULL) != 0) {
        free(engine->queue);
        free(engine);
        return EDM_ERR_INTERNAL;
    }

    if (pthread_cond_init(&engine->not_empty, NULL) != 0 ||
        pthread_cond_init(&engine->drained_cond, NULL) != 0) {
        pthread_cond_destroy(&engine->not_empty);
        pthread_mutex_destroy(&engine->lock);
        free(engine->queue);
        free(engine);
        return EDM_ERR_INTERNAL;
    }

    engine->capacity = capacity;
    engine->next_event_id = 1;
    *out_engine = engine;
    return EDM_OK;
}

void edm_event_engine_destroy(edm_event_engine_t *engine)
{
    if (!engine) {
        return;
    }

    edm_event_engine_stop(engine);

    pthread_cond_destroy(&engine->drained_cond);
    pthread_cond_destroy(&engine->not_empty);
    pthread_mutex_destroy(&engine->lock);
    free(engine->queue);
    free(engine);
}

edm_err_t edm_event_engine_start(edm_event_engine_t *engine)
{
    if (!engine) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&engine->lock);
    if (engine->running) {
        pthread_mutex_unlock(&engine->lock);
        return EDM_ERR_ALREADY_EXISTS;
    }

    engine->stop_requested = false;
    if (pthread_create(&engine->worker_thread, NULL, event_worker_fn, engine) != 0) {
        pthread_mutex_unlock(&engine->lock);
        return EDM_ERR_INTERNAL;
    }

    engine->running = true;
    pthread_mutex_unlock(&engine->lock);
    return EDM_OK;
}

void edm_event_engine_stop(edm_event_engine_t *engine)
{
    if (!engine) {
        return;
    }

    pthread_mutex_lock(&engine->lock);
    if (!engine->running) {
        pthread_mutex_unlock(&engine->lock);
        return;
    }

    engine->stop_requested = true;
    pthread_cond_broadcast(&engine->not_empty);
    pthread_t th = engine->worker_thread;
    engine->running = false;
    pthread_mutex_unlock(&engine->lock);

    pthread_join(th, NULL);
}

edm_err_t edm_event_engine_subscribe(edm_event_engine_t *engine,
                                     edm_event_handler_fn handler,
                                     void *user_ctx)
{
    if (!engine || !handler) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&engine->lock);
    if (engine->subscriber_count >= EDM_MAX_SUBSCRIBERS) {
        pthread_mutex_unlock(&engine->lock);
        return EDM_ERR_NO_MEM;
    }

    engine->subscribers[engine->subscriber_count].handler = handler;
    engine->subscribers[engine->subscriber_count].user_ctx = user_ctx;
    ++engine->subscriber_count;
    pthread_mutex_unlock(&engine->lock);
    return EDM_OK;
}

edm_err_t edm_event_engine_publish(edm_event_engine_t *engine, const edm_event_t *event)
{
    if (!engine || !event || event->type == EDM_EVT_NONE) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&engine->lock);
    if (engine->stop_requested) {
        pthread_mutex_unlock(&engine->lock);
        return EDM_ERR_INVALID_STATE;
    }

    if (engine->count >= engine->capacity) {
        if (event->severity >= EDM_SEV_ERROR && try_evict_oldest_info_locked(engine)) {
            /* Evicted an INFO event to make room for ERROR/CRITICAL event. */
        } else {
            ++engine->dropped_count;
            pthread_mutex_unlock(&engine->lock);
            return EDM_ERR_QUEUE_FULL;
        }
    }

    edm_event_t copy = *event;
    copy.event_id = engine->next_event_id++;
    if (copy.timestamp.wall_ms == 0 && copy.timestamp.monotonic_ms == 0) {
        copy.timestamp = edm_timestamp_now();
    }

    engine->queue[engine->tail] = copy;
    engine->tail = (engine->tail + 1) % engine->capacity;
    ++engine->count;

    pthread_cond_signal(&engine->not_empty);
    pthread_mutex_unlock(&engine->lock);
    return EDM_OK;
}

size_t edm_event_engine_queue_size(const edm_event_engine_t *engine)
{
    if (!engine) {
        return 0;
    }
    pthread_mutex_t *mtx = (pthread_mutex_t *)&engine->lock;
    pthread_mutex_lock(mtx);
    size_t sz = engine->count;
    pthread_mutex_unlock(mtx);
    return sz;
}

uint64_t edm_event_engine_dropped_count(const edm_event_engine_t *engine)
{
    if (!engine) {
        return 0;
    }
    pthread_mutex_t *mtx = (pthread_mutex_t *)&engine->lock;
    pthread_mutex_lock(mtx);
    uint64_t d = engine->dropped_count;
    pthread_mutex_unlock(mtx);
    return d;
}

uint64_t edm_event_engine_processed_count(const edm_event_engine_t *engine)
{
    if (!engine) {
        return 0;
    }
    pthread_mutex_t *mtx = (pthread_mutex_t *)&engine->lock;
    pthread_mutex_lock(mtx);
    uint64_t p = engine->processed_count;
    pthread_mutex_unlock(mtx);
    return p;
}

edm_err_t edm_event_engine_get_history(const edm_event_engine_t *engine,
                                       const char *device_id,
                                       edm_event_t *out_events,
                                       size_t max_events,
                                       size_t *out_count)
{
    if (!engine || !out_count || (max_events > 0 && !out_events)) {
        return EDM_ERR_INVALID_ARG;
    }

    *out_count = 0;
    pthread_mutex_t *mtx = (pthread_mutex_t *)&engine->lock;
    pthread_mutex_lock(mtx);

    size_t start = (engine->history_count == EDM_EVENT_HISTORY_CAP)
                       ? engine->history_head
                       : 0;
    size_t copied = 0;
    bool filter_dev = (device_id && device_id[0] != '\0');

    for (size_t i = 0; i < engine->history_count && copied < max_events; ++i) {
        size_t idx = (start + i) % EDM_EVENT_HISTORY_CAP;
        const edm_event_t *evt = &engine->history[idx];
        if (!filter_dev || strcmp(evt->device_id, device_id) == 0) {
            out_events[copied++] = *evt;
        }
    }

    *out_count = copied;
    pthread_mutex_unlock(mtx);
    return EDM_OK;
}

edm_err_t edm_event_engine_flush(edm_event_engine_t *engine, uint32_t timeout_ms)
{
    if (!engine) {
        return EDM_ERR_INVALID_ARG;
    }

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(timeout_ms / 1000u);
    ts.tv_nsec += (long)((timeout_ms % 1000u) * 1000000u);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&engine->lock);
    while ((engine->count > 0 || engine->dispatching) && engine->running) {
        int rc = pthread_cond_timedwait(&engine->drained_cond, &engine->lock, &ts);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&engine->lock);
            return EDM_ERR_TIMEOUT;
        }
    }
    pthread_mutex_unlock(&engine->lock);
    return EDM_OK;
}
