#include "health_monitor.h"
#include "../abstraction/device_abstraction.h"
#include "../logging/logger.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    bool in_use;
    char device_id[EDM_MAX_ID_LEN];
    int64_t last_check_mono_ms;
    uint64_t avg_latency_us;
} dev_health_cache_t;

struct edm_health_monitor {
    pthread_mutex_t lock;
    pthread_cond_t wake_cond;

    edm_device_registry_t *registry;
    edm_event_engine_t *events;
    edm_fault_detector_t *faults;

    int64_t start_wall_ms;
    int64_t start_mono_ms;
    dev_health_cache_t cache[EDM_MAX_DEVICES];

    uint64_t prev_proc_ticks;
    int64_t prev_sample_mono_ms;
    double last_cpu_pct;

    bool running;
    bool stop_requested;
    pthread_t worker_thread;
};

static dev_health_cache_t *find_or_alloc_cache_locked(edm_health_monitor_t *mon,
                                                      const char *device_id)
{
    dev_health_cache_t *free_slot = NULL;
    for (size_t i = 0; i < EDM_MAX_DEVICES; ++i) {
        if (mon->cache[i].in_use && strcmp(mon->cache[i].device_id, device_id) == 0) {
            return &mon->cache[i];
        }
        if (!mon->cache[i].in_use && !free_slot) {
            free_slot = &mon->cache[i];
        }
    }
    if (free_slot) {
        memset(free_slot, 0, sizeof(*free_slot));
        free_slot->in_use = true;
        snprintf(free_slot->device_id, sizeof(free_slot->device_id), "%.63s", device_id);
    }
    return free_slot;
}

static uint64_t read_proc_rss_kb(void)
{
    FILE *fp = fopen("/proc/self/status", "r");
    if (!fp) {
        return 0;
    }
    char line[256];
    uint64_t rss_kb = 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            unsigned long val = 0;
            if (sscanf(line + 6, "%lu", &val) == 1) {
                rss_kb = (uint64_t)val;
            }
            break;
        }
    }
    fclose(fp);
    return rss_kb;
}

static uint64_t read_proc_cpu_ticks(void)
{
    FILE *fp = fopen("/proc/self/stat", "r");
    if (!fp) {
        return 0;
    }
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    if (n == 0) {
        return 0;
    }
    buf[n] = '\0';

    /* Comm field can contain spaces/parentheses; anchor after the last ')'. */
    char *rparen = strrchr(buf, ')');
    if (!rparen) {
        return 0;
    }

    char *p = rparen + 1;
    int field = 3; /* field 3 is state right after ')' */
    unsigned long utime = 0;
    unsigned long stime = 0;
    char *saveptr = NULL;
    for (char *tok = strtok_r(p, " ", &saveptr); tok != NULL; tok = strtok_r(NULL, " ", &saveptr)) {
        if (field == 14) {
            utime = strtoul(tok, NULL, 10);
        } else if (field == 15) {
            stime = strtoul(tok, NULL, 10);
            break;
        }
        ++field;
    }
    return (uint64_t)utime + (uint64_t)stime;
}

void edm_health_monitor_poll_once(edm_health_monitor_t *mon, bool force)
{
    if (!mon || !mon->registry) {
        return;
    }

    edm_device_snapshot_t snaps[EDM_MAX_DEVICES];
    size_t count = 0;
    if (list_devices(mon->registry, snaps, EDM_MAX_DEVICES, &count) != EDM_OK) {
        return;
    }

    int64_t now_mono = edm_timestamp_now().monotonic_ms;

    for (size_t i = 0; i < count; ++i) {
        edm_device_record_t *dev = NULL;
        if (find_device(mon->registry, snaps[i].device_id, &dev) != EDM_OK) {
            continue;
        }

        pthread_mutex_lock(&dev->lock);
        edm_lifecycle_state_t state = dev->state;
        uint32_t interval_ms = (dev->policy.monitor_interval_ms > 0)
                                   ? dev->policy.monitor_interval_ms
                                   : 2000;
        pthread_mutex_unlock(&dev->lock);

        if (state != EDM_STATE_ACTIVE && state != EDM_STATE_READY) {
            edm_registry_release_device(mon->registry, dev);
            continue;
        }

        pthread_mutex_lock(&mon->lock);
        dev_health_cache_t *c = find_or_alloc_cache_locked(mon, snaps[i].device_id);
        bool due = force || !c || (c->last_check_mono_ms == 0) ||
                   ((now_mono - c->last_check_mono_ms) >= (int64_t)interval_ms);
        if (due && c) {
            c->last_check_mono_ms = now_mono;
        }
        pthread_mutex_unlock(&mon->lock);

        if (!due) {
            edm_registry_release_device(mon->registry, dev);
            continue;
        }

        uint64_t t0 = edm_monotonic_us();
        edm_health_status_t probe_status = EDM_HEALTH_UNKNOWN;
        edm_err_t perr = edm_device_op_get_status(dev, &probe_status);
        uint64_t latency = edm_monotonic_us() - t0;

        if (perr == EDM_ERR_UNSUPPORTED) {
            /* Adapter does not implement get_status(); treat ACTIVE/READY as healthy. */
            perr = EDM_OK;
            probe_status = EDM_HEALTH_HEALTHY;
        }

        if (perr == EDM_OK && probe_status == EDM_HEALTH_HEALTHY) {
            pthread_mutex_lock(&dev->lock);
            dev->health = EDM_HEALTH_HEALTHY;
            dev->consecutive_failures = 0;
            if (dev->last_latency_us == 0) {
                dev->last_latency_us = latency;
            }
            uint64_t sample_lat = dev->last_latency_us;
            pthread_mutex_unlock(&dev->lock);

            pthread_mutex_lock(&mon->lock);
            if (c) {
                c->avg_latency_us = (c->avg_latency_us == 0)
                                        ? sample_lat
                                        : ((c->avg_latency_us * 3ULL + sample_lat) / 4ULL);
            }
            pthread_mutex_unlock(&mon->lock);

            if (mon->faults) {
                (void)edm_fault_clear(mon->faults, snaps[i].device_id);
            }
            edm_registry_release_device(mon->registry, dev);
        } else {
            edm_err_t fault_err = (perr != EDM_OK) ? perr : EDM_ERR_IO;
            pthread_mutex_lock(&dev->lock);
            dev->comm_failure_count++;
            dev->consecutive_failures++;
            pthread_mutex_unlock(&dev->lock);
            edm_registry_release_device(mon->registry, dev);

            if (mon->faults) {
                (void)edm_fault_report(mon->faults, snaps[i].device_id,
                                       fault_err, 0, false,
                                       "periodic health probe failed");
            }
        }
    }
}

static void *health_worker_fn(void *arg)
{
    edm_health_monitor_t *mon = (edm_health_monitor_t *)arg;
    EDM_LOG_INFO("monitoring", NULL, "Health monitor thread started");

    for (;;) {
        edm_health_monitor_poll_once(mon, false);

        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 250000000L; /* 250ms tick for low-overhead interval scheduling */
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }

        pthread_mutex_lock(&mon->lock);
        while (!mon->stop_requested) {
            int rc = pthread_cond_timedwait(&mon->wake_cond, &mon->lock, &ts);
            if (rc == ETIMEDOUT) {
                break;
            }
        }
        bool stopped = mon->stop_requested;
        pthread_mutex_unlock(&mon->lock);

        if (stopped) {
            break;
        }
    }

    EDM_LOG_INFO("monitoring", NULL, "Health monitor thread stopped");
    return NULL;
}

edm_err_t edm_health_monitor_create(edm_device_registry_t *registry,
                                    edm_event_engine_t *events,
                                    edm_fault_detector_t *faults,
                                    edm_health_monitor_t **out_mon)
{
    if (!registry || !out_mon) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_health_monitor_t *mon = calloc(1, sizeof(*mon));
    if (!mon) {
        return EDM_ERR_NO_MEM;
    }
    if (pthread_mutex_init(&mon->lock, NULL) != 0) {
        free(mon);
        return EDM_ERR_INTERNAL;
    }
    if (pthread_cond_init(&mon->wake_cond, NULL) != 0) {
        pthread_mutex_destroy(&mon->lock);
        free(mon);
        return EDM_ERR_INTERNAL;
    }

    edm_timestamp_t now = edm_timestamp_now();
    mon->registry = registry;
    mon->events = events;
    mon->faults = faults;
    mon->start_wall_ms = now.wall_ms;
    mon->start_mono_ms = now.monotonic_ms;
    mon->prev_sample_mono_ms = now.monotonic_ms;
    mon->prev_proc_ticks = read_proc_cpu_ticks();

    *out_mon = mon;
    return EDM_OK;
}

void edm_health_monitor_destroy(edm_health_monitor_t *mon)
{
    if (!mon) {
        return;
    }
    edm_health_monitor_stop(mon);
    pthread_cond_destroy(&mon->wake_cond);
    pthread_mutex_destroy(&mon->lock);
    free(mon);
}

edm_err_t edm_health_monitor_start(edm_health_monitor_t *mon)
{
    if (!mon) {
        return EDM_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&mon->lock);
    if (mon->running) {
        pthread_mutex_unlock(&mon->lock);
        return EDM_ERR_ALREADY_EXISTS;
    }
    mon->stop_requested = false;
    if (pthread_create(&mon->worker_thread, NULL, health_worker_fn, mon) != 0) {
        pthread_mutex_unlock(&mon->lock);
        return EDM_ERR_INTERNAL;
    }
    mon->running = true;
    pthread_mutex_unlock(&mon->lock);
    return EDM_OK;
}

void edm_health_monitor_stop(edm_health_monitor_t *mon)
{
    if (!mon) {
        return;
    }
    pthread_mutex_lock(&mon->lock);
    if (!mon->running) {
        pthread_mutex_unlock(&mon->lock);
        return;
    }
    mon->stop_requested = true;
    pthread_cond_broadcast(&mon->wake_cond);
    pthread_t th = mon->worker_thread;
    mon->running = false;
    pthread_mutex_unlock(&mon->lock);

    pthread_join(th, NULL);
}

edm_err_t edm_health_get_device_metrics(edm_health_monitor_t *mon,
                                        const char *device_id,
                                        edm_health_metrics_t *out_metrics)
{
    if (!mon || !device_id || device_id[0] == '\0' || !out_metrics) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_device_record_t *dev = NULL;
    edm_err_t err = find_device(mon->registry, device_id, &dev);
    if (err != EDM_OK) {
        return err;
    }

    edm_timestamp_t now = edm_timestamp_now();

    memset(out_metrics, 0, sizeof(*out_metrics));
    pthread_mutex_lock(&dev->lock);
    snprintf(out_metrics->device_id, sizeof(out_metrics->device_id), "%s", dev->device_id);
    out_metrics->status = dev->health;
    out_metrics->state = dev->state;
    out_metrics->last_latency_us = dev->last_latency_us;
    out_metrics->success_count = dev->comm_success_count;
    out_metrics->failure_count = dev->comm_failure_count;
    out_metrics->consecutive_failures = dev->consecutive_failures;
    out_metrics->last_success_wall_ms = dev->last_comm_at.wall_ms;
    out_metrics->data_freshness_ms = (dev->last_comm_at.wall_ms > 0)
                                         ? (now.wall_ms - dev->last_comm_at.wall_ms)
                                         : -1;
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(mon->registry, dev);

    pthread_mutex_lock(&mon->lock);
    for (size_t i = 0; i < EDM_MAX_DEVICES; ++i) {
        if (mon->cache[i].in_use && strcmp(mon->cache[i].device_id, device_id) == 0) {
            out_metrics->avg_latency_us = mon->cache[i].avg_latency_us;
            break;
        }
    }
    if (out_metrics->avg_latency_us == 0) {
        out_metrics->avg_latency_us = out_metrics->last_latency_us;
    }
    pthread_mutex_unlock(&mon->lock);

    return EDM_OK;
}

edm_err_t edm_health_get_system_status(edm_health_monitor_t *mon,
                                       edm_system_health_t *out_sys)
{
    if (!mon || !out_sys) {
        return EDM_ERR_INVALID_ARG;
    }

    memset(out_sys, 0, sizeof(*out_sys));
    edm_timestamp_t now = edm_timestamp_now();

    edm_device_snapshot_t snaps[EDM_MAX_DEVICES];
    size_t count = 0;
    if (list_devices(mon->registry, snaps, EDM_MAX_DEVICES, &count) == EDM_OK) {
        out_sys->total_devices = (uint32_t)count;
        for (size_t i = 0; i < count; ++i) {
            if (snaps[i].state == EDM_STATE_ACTIVE) {
                out_sys->active_devices++;
            } else if (snaps[i].state == EDM_STATE_ERROR) {
                out_sys->error_devices++;
            } else if (snaps[i].state == EDM_STATE_DISCONNECTED) {
                out_sys->disconnected_devices++;
            }
        }
    }

    if (mon->events) {
        out_sys->event_queue_size = (uint32_t)edm_event_engine_queue_size(mon->events);
        out_sys->events_dropped = edm_event_engine_dropped_count(mon->events);
    }

    uint64_t ticks = read_proc_cpu_ticks();
    long clk_tck = sysconf(_SC_CLK_TCK);
    if (clk_tck <= 0) {
        clk_tck = 100;
    }

    pthread_mutex_lock(&mon->lock);
    out_sys->daemon_start_wall_ms = mon->start_wall_ms;
    out_sys->uptime_ms = now.monotonic_ms - mon->start_mono_ms;

    int64_t dt_ms = now.monotonic_ms - mon->prev_sample_mono_ms;
    if (dt_ms >= 100 && ticks >= mon->prev_proc_ticks) {
        double dt_ticks = (double)(ticks - mon->prev_proc_ticks);
        double proc_sec = dt_ticks / (double)clk_tck;
        double wall_sec = (double)dt_ms / 1000.0;
        mon->last_cpu_pct = (proc_sec / wall_sec) * 100.0;
        mon->prev_proc_ticks = ticks;
        mon->prev_sample_mono_ms = now.monotonic_ms;
    }
    out_sys->cpu_usage_pct = mon->last_cpu_pct;
    pthread_mutex_unlock(&mon->lock);

    out_sys->rss_memory_kb = read_proc_rss_kb();
    return EDM_OK;
}
