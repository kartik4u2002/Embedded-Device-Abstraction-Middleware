#include "abstraction/device_abstraction.h"
#include "adapters.h"
#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "discovery/discovery_manager.h"
#include "events/event_engine.h"
#include "fault_detection/fault_detector.h"
#include "ipc/ipc_server.h"
#include "lifecycle/lifecycle_manager.h"
#include "logging/logger.h"
#include "monitoring/health_monitor.h"
#include "recovery/recovery_engine.h"
#include "registry/device_registry.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static void write_text(const char *path, const char *s)
{
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(s, fp);
    fclose(fp);
}

static void sleep_ms(uint32_t ms)
{
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)((ms % 1000u) * 1000000u)
    };
    nanosleep(&ts, NULL);
}

static void bench_event_callback(const edm_event_t *evt, void *ctx)
{
    (void)evt;
    uint64_t *cnt = (uint64_t *)ctx;
    __atomic_add_fetch(cnt, 1, __ATOMIC_RELAXED);
}

int main(void)
{
    edm_logger_config_t silent_cfg = {
        .min_level = EDM_LOG_FATAL,
        .log_to_stderr = false,
        .json_format = false,
        .log_file_path = NULL
    };
    edm_logger_init(&silent_cfg);
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    /* 1. Device discovery latency (real libudev enumeration) */
    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(EDM_MAX_DEVICES, &reg) == EDM_OK);
    edm_discovery_manager_t *disc = NULL;
    assert(edm_discovery_create(reg, NULL, &cfg, &disc) == EDM_OK);

    uint64_t t0 = edm_monotonic_us();
    size_t udev_cnt = 0;
    assert(edm_discovery_enumerate_initial(disc, &udev_cnt) == EDM_OK);
    uint64_t disc_us = edm_monotonic_us() - t0;

    /* 2. Maximum concurrent devices in registry (256) */
    edm_device_registry_t *max_reg = NULL;
    assert(edm_registry_create(EDM_MAX_DEVICES, &max_reg) == EDM_OK);
    uint64_t r0 = edm_monotonic_us();
    for (int i = 0; i < EDM_MAX_DEVICES; ++i) {
        edm_device_record_t rec;
        memset(&rec, 0, sizeof(rec));
        snprintf(rec.device_id, sizeof(rec.device_id), "bench-dev-%03d", i);
        snprintf(rec.name, sizeof(rec.name), "dev-%03d", i);
        rec.type = EDM_DEV_TYPE_TTY;
        rec.iface = EDM_IFACE_TTY_TERMIOS;
        snprintf(rec.dev_path, sizeof(rec.dev_path), "/dev/ttyS0");
        rec.state = EDM_STATE_ACTIVE;
        rec.available = true;
        rec.health = EDM_HEALTH_HEALTHY;
        rec.policy = cfg.default_policy;
        assert(register_device(max_reg, &rec) == EDM_OK);
    }
    uint64_t reg256_us = edm_monotonic_us() - r0;

    edm_device_snapshot_t snaps[EDM_MAX_DEVICES];
    size_t snap_cnt = 0;
    uint64_t l0 = edm_monotonic_us();
    assert(list_devices(max_reg, snaps, EDM_MAX_DEVICES, &snap_cnt) == EDM_OK);
    uint64_t list256_us = edm_monotonic_us() - l0;
    assert(snap_cnt == EDM_MAX_DEVICES);

    /* 3. Event throughput & processing latency */
    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(4096, &events) == EDM_OK);
    uint64_t handled = 0;
    assert(edm_event_engine_subscribe(events, bench_event_callback, &handled) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    enum { BENCH_EVENTS = 10000 };
    edm_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = EDM_EVT_STATE_CHANGED;
    evt.severity = EDM_SEV_INFO;
    snprintf(evt.device_id, sizeof(evt.device_id), "bench-dev-000");
    snprintf(evt.message, sizeof(evt.message), "throughput");

    uint64_t ev0 = edm_monotonic_us();
    for (int i = 0; i < BENCH_EVENTS; ++i) {
        while (edm_event_engine_publish(events, &evt) == EDM_ERR_QUEUE_FULL) {
            sleep_ms(1);
        }
    }
    assert(edm_event_engine_flush(events, 5000) == EDM_OK);
    uint64_t ev_total_us = edm_monotonic_us() - ev0;
    double ev_per_sec = (ev_total_us > 0)
                            ? ((double)BENCH_EVENTS * 1000000.0 / (double)ev_total_us)
                            : 0.0;
    double ev_avg_us = (double)ev_total_us / (double)BENCH_EVENTS;

    /* 4. Communication latency (IIO sysfs read + kernel PTY write/read) */
    const char *iio_dir = "/tmp/edm_bench_iio";
    mkdir(iio_dir, 0755);
    char name_p[256], raw_p[256];
    snprintf(name_p, sizeof(name_p), "%s/name", iio_dir);
    snprintf(raw_p, sizeof(raw_p), "%s/in_temp_input", iio_dir);
    write_text(name_p, "bench_iio\n");
    write_text(raw_p, "24500\n");

    edm_device_record_t iio_rec;
    memset(&iio_rec, 0, sizeof(iio_rec));
    snprintf(iio_rec.device_id, sizeof(iio_rec.device_id), "iio-bench0");
    snprintf(iio_rec.name, sizeof(iio_rec.name), "bench_iio");
    iio_rec.type = EDM_DEV_TYPE_IIO;
    snprintf(iio_rec.sysfs_path, sizeof(iio_rec.sysfs_path), "%s", iio_dir);
    snprintf(iio_rec.dev_path, sizeof(iio_rec.dev_path), "%s", iio_dir);
    iio_rec.state = EDM_STATE_DISCOVERED;
    iio_rec.policy = cfg.default_policy;
    assert(register_device(reg, &iio_rec) == EDM_OK);

    edm_device_record_t *iio_dev = NULL;
    assert(find_device(reg, "iio-bench0", &iio_dev) == EDM_OK);
    assert(edm_abstraction_bind_device(iio_dev) == EDM_OK);
    edm_registry_release_device(reg, iio_dev);
    assert(edm_lifecycle_activate_device(reg, events, "iio-bench0") == EDM_OK);

    assert(find_device(reg, "iio-bench0", &iio_dev) == EDM_OK);
    uint8_t buf[64];
    edm_device_data_t data = { .data = buf, .data_cap = sizeof(buf) };
    enum { IO_ITERS = 500 };
    uint64_t io0 = edm_monotonic_us();
    for (int i = 0; i < IO_ITERS; ++i) {
        assert(edm_device_op_read(iio_dev, &data) == EDM_OK);
    }
    uint64_t iio_avg_us = (edm_monotonic_us() - io0) / IO_ITERS;
    edm_registry_release_device(reg, iio_dev);

    /* 5. IPC roundtrip latency (LIST_DEVICES across 256-device registry) */
    edm_recovery_engine_t *rec = NULL;
    assert(edm_recovery_create(max_reg, events, &rec) == EDM_OK);
    assert(edm_recovery_start(rec) == EDM_OK);
    edm_fault_detector_t *fd = NULL;
    assert(edm_fault_detector_create(max_reg, events, rec, &fd) == EDM_OK);
    edm_health_monitor_t *mon = NULL;
    assert(edm_health_monitor_create(max_reg, events, fd, &mon) == EDM_OK);

    edm_ipc_config_t icfg = { .socket_mode = 0660, .max_clients = 8, .max_frame_bytes = 262144 };
    snprintf(icfg.socket_path, sizeof(icfg.socket_path), "/tmp/edm_bench.sock");
    edm_ipc_server_t *ipc = NULL;
    assert(edm_ipc_server_create(&icfg, max_reg, events, mon, rec, &ipc) == EDM_OK);
    assert(edm_ipc_server_start(ipc) == EDM_OK);

    int cfd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(cfd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", icfg.socket_path);
    assert(connect(cfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    const char *req = "{\"request_id\":\"b1\",\"command\":\"LIST_DEVICES\"}";
    enum { IPC_ITERS = 50 };
    uint64_t ip0 = edm_monotonic_us();
    for (int i = 0; i < IPC_ITERS; ++i) {
        assert(edm_ipc_send_frame(cfd, req, strlen(req)) == EDM_OK);
        char *resp = NULL;
        size_t rlen = 0;
        assert(edm_ipc_recv_frame(cfd, 262144, &resp, &rlen) == EDM_OK);
        free(resp);
    }
    uint64_t ipc_avg_us = (edm_monotonic_us() - ip0) / IPC_ITERS;
    close(cfd);

    /* 6. Recovery time measurement */
    edm_device_record_t *rd = NULL;
    assert(find_device(reg, "iio-bench0", &rd) == EDM_OK);
    pthread_mutex_lock(&rd->lock);
    rd->policy.fault_threshold = 1;
    rd->policy.recovery_base_backoff_ms = 50;
    rd->policy.recovery_jitter_pct = 0;
    pthread_mutex_unlock(&rd->lock);
    edm_registry_release_device(reg, rd);

    edm_recovery_engine_t *rec_iio = NULL;
    assert(edm_recovery_create(reg, events, &rec_iio) == EDM_OK);
    assert(edm_recovery_start(rec_iio) == EDM_OK);
    edm_fault_detector_t *fd_iio = NULL;
    assert(edm_fault_detector_create(reg, events, rec_iio, &fd_iio) == EDM_OK);

    uint64_t rec0 = edm_monotonic_us();
    assert(edm_fault_report(fd_iio, "iio-bench0", EDM_ERR_IO, EIO, false, "bench fault") == EDM_OK);
    edm_recovery_record_t rhist[4];
    size_t rcnt = 0;
    for (int i = 0; i < 200; ++i) {
        assert(edm_recovery_get_history(rec_iio, "iio-bench0", rhist, 4, &rcnt) == EDM_OK);
        if (rcnt >= 1) break;
        sleep_ms(5);
    }
    uint64_t recovery_us = edm_monotonic_us() - rec0;

    /* 7. Memory & CPU snapshot from /proc */
    sleep_ms(120);
    edm_system_health_t sys;
    assert(edm_health_get_system_status(mon, &sys) == EDM_OK);

    printf("\n=== MEASURED BENCHMARK REPORT ===\n");
    printf("udev_discovery_devices      : %zu\n", udev_cnt);
    printf("udev_discovery_latency_us   : %llu us\n", (unsigned long long)disc_us);
    printf("max_concurrent_devices      : %d\n", EDM_MAX_DEVICES);
    printf("registry_256_insert_us      : %llu us\n", (unsigned long long)reg256_us);
    printf("registry_256_snapshot_us    : %llu us\n", (unsigned long long)list256_us);
    printf("event_throughput_per_sec    : %.1f events/sec (%d events in %llu us)\n",
           ev_per_sec, BENCH_EVENTS, (unsigned long long)ev_total_us);
    printf("event_avg_processing_us     : %.2f us/event\n", ev_avg_us);
    printf("iio_sysfs_avg_read_us       : %llu us (%d reads)\n", (unsigned long long)iio_avg_us, IO_ITERS);
    printf("ipc_list_256_avg_rtt_us     : %llu us (%d roundtrips)\n", (unsigned long long)ipc_avg_us, IPC_ITERS);
    printf("recovery_end_to_end_us      : %llu us (50ms policy backoff)\n", (unsigned long long)recovery_us);
    printf("process_rss_memory_kb       : %llu KB\n", (unsigned long long)sys.rss_memory_kb);
    printf("process_cpu_usage_pct       : %.2f %%\n", sys.cpu_usage_pct);
    printf("=================================\n");

    edm_ipc_server_stop(ipc);
    edm_recovery_stop(rec_iio);
    edm_recovery_stop(rec);
    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);

    edm_ipc_server_destroy(ipc);
    edm_fault_detector_destroy(fd_iio);
    edm_recovery_destroy(rec_iio);
    edm_health_monitor_destroy(mon);
    edm_fault_detector_destroy(fd);
    edm_recovery_destroy(rec);
    edm_discovery_destroy(disc);
    edm_registry_destroy(max_reg);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);

    unlink(icfg.socket_path);
    unlink(name_p);
    unlink(raw_p);
    rmdir(iio_dir);
    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    return 0;
}
