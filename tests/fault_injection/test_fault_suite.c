#include "abstraction/device_abstraction.h"
#include "adapters.h"
#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "discovery/discovery_manager.h"
#include "events/event_engine.h"
#include "fault_detection/fault_detector.h"
#include "lifecycle/lifecycle_manager.h"
#include "logging/logger.h"
#include "monitoring/health_monitor.h"
#include "recovery/recovery_engine.h"
#include "registry/device_registry.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int g_tests_run = 0;

#define RUN_TEST(fn)                                      \
    do {                                                  \
        printf("[RUN ] %s\n", #fn);                       \
        fn();                                             \
        ++g_tests_run;                                    \
        printf("[PASS] %s\n", #fn);                       \
    } while (0)

static void sleep_ms(uint32_t ms)
{
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)((ms % 1000u) * 1000000u)
    };
    nanosleep(&ts, NULL);
}

static void write_text(const char *path, const char *s)
{
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(s, fp);
    fclose(fp);
}

typedef struct {
    edm_device_registry_t *reg;
    edm_event_engine_t *events;
} lc_ctx_t;

static void on_evt_activate(const edm_event_t *evt, void *user_ctx)
{
    lc_ctx_t *ctx = (lc_ctx_t *)user_ctx;
    if (evt->type == EDM_EVT_DEVICE_DISCOVERED ||
        evt->type == EDM_EVT_DEVICE_RECONNECTED) {
        (void)edm_lifecycle_activate_device(ctx->reg, ctx->events, evt->device_id);
    }
}

static void test_all_fault_injection_scenarios(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    const char *iio_dir = "/tmp/edm_fi_iio0";
    mkdir(iio_dir, 0755);
    char name_p[256], raw_p[256];
    snprintf(name_p, sizeof(name_p), "%s/name", iio_dir);
    snprintf(raw_p, sizeof(raw_p), "%s/in_temp_input", iio_dir);
    write_text(name_p, "fi_temp\n");
    write_text(raw_p, "25000\n");

    int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    assert(master_fd >= 0);
    assert(grantpt(master_fd) == 0);
    assert(unlockpt(master_fd) == 0);
    const char *pty_path = ptsname(master_fd);
    assert(pty_path != NULL);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);
    cfg.default_policy.fault_threshold = 2;
    cfg.default_policy.max_retry_attempts = 2;
    cfg.default_policy.recovery_base_backoff_ms = 50;
    cfg.default_policy.recovery_max_backoff_ms = 100;
    cfg.default_policy.recovery_jitter_pct = 0;

    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(256, &events) == EDM_OK);
    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(32, &reg) == EDM_OK);

    lc_ctx_t lctx = { .reg = reg, .events = events };
    assert(edm_event_engine_subscribe(events, on_evt_activate, &lctx) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    edm_recovery_engine_t *rec = NULL;
    assert(edm_recovery_create(reg, events, &rec) == EDM_OK);
    assert(edm_recovery_start(rec) == EDM_OK);

    edm_fault_detector_t *fd = NULL;
    assert(edm_fault_detector_create(reg, events, rec, &fd) == EDM_OK);

    edm_discovery_manager_t *disc = NULL;
    assert(edm_discovery_create(reg, events, &cfg, &disc) == EDM_OK);

    /* 1. Failed initialization (missing path) */
    edm_discovery_info_t bad_init;
    memset(&bad_init, 0, sizeof(bad_init));
    snprintf(bad_init.device_id, sizeof(bad_init.device_id), "tty-badinit");
    snprintf(bad_init.name, sizeof(bad_init.name), "badinit");
    bad_init.type = EDM_DEV_TYPE_TTY;
    bad_init.iface = EDM_IFACE_TTY_TERMIOS;
    snprintf(bad_init.dev_path, sizeof(bad_init.dev_path), "/dev/nonexistent_fi_tty");
    assert(edm_discovery_handle_event(disc, &bad_init, true) == EDM_OK);

    /* 2. Live PTY + IIO activation */
    edm_discovery_info_t pty_info;
    memset(&pty_info, 0, sizeof(pty_info));
    snprintf(pty_info.device_id, sizeof(pty_info.device_id), "tty-fi-pty");
    snprintf(pty_info.name, sizeof(pty_info.name), "fi-pty");
    pty_info.type = EDM_DEV_TYPE_TTY;
    pty_info.iface = EDM_IFACE_TTY_TERMIOS;
    snprintf(pty_info.dev_path, sizeof(pty_info.dev_path), "%s", pty_path);
    assert(edm_discovery_handle_event(disc, &pty_info, true) == EDM_OK);

    edm_discovery_info_t iio_info;
    memset(&iio_info, 0, sizeof(iio_info));
    snprintf(iio_info.device_id, sizeof(iio_info.device_id), "iio-fi0");
    snprintf(iio_info.name, sizeof(iio_info.name), "fi_temp");
    iio_info.type = EDM_DEV_TYPE_IIO;
    iio_info.iface = EDM_IFACE_IIO_SYSFS;
    snprintf(iio_info.dev_path, sizeof(iio_info.dev_path), "%s", iio_dir);
    snprintf(iio_info.sysfs_path, sizeof(iio_info.sysfs_path), "%s", iio_dir);
    assert(edm_discovery_handle_event(disc, &iio_info, true) == EDM_OK);

    assert(edm_event_engine_flush(events, 2000) == EDM_OK);

    edm_device_record_t *d = NULL;
    assert(find_device(reg, "tty-badinit", &d) == EDM_OK);
    pthread_mutex_lock(&d->lock);
    assert(d->state == EDM_STATE_ERROR);
    pthread_mutex_unlock(&d->lock);
    edm_registry_release_device(reg, d);

    /* 3. Communication timeout on empty PTY read */
    assert(find_device(reg, "tty-fi-pty", &d) == EDM_OK);
    uint8_t rx[32];
    edm_device_data_t data = { .data = rx, .data_cap = sizeof(rx) };
    pthread_mutex_lock(&d->lock);
    d->policy.comm_timeout_ms = 30;
    pthread_mutex_unlock(&d->lock);
    assert(edm_device_op_read(d, &data) == EDM_ERR_TIMEOUT);
    edm_registry_release_device(reg, d);

    /* 4. Repeated read/write failure -> fault detection -> recovery success */
    unlink(raw_p);
    assert(edm_fault_report(fd, "iio-fi0", EDM_ERR_IO, EIO, false, "read failure 1") == EDM_OK);
    assert(edm_fault_report(fd, "iio-fi0", EDM_ERR_IO, EIO, false, "read failure 2") == EDM_OK);
    write_text(raw_p, "27500\n");

    edm_recovery_record_t rhist[8];
    size_t rcnt = 0;
    for (int i = 0; i < 60; ++i) {
        assert(edm_recovery_get_history(rec, "iio-fi0", rhist, 8, &rcnt) == EDM_OK);
        if (rcnt >= 1) break;
        sleep_ms(20);
    }
    assert(rcnt >= 1);
    assert(rhist[rcnt - 1].status == EDM_REC_STATUS_SUCCEEDED);

    /* 5. Write failure & Permission denied classification + non-recovery */
    assert(edm_fault_report(fd, "tty-fi-pty", EDM_ERR_IO, EIO, true, "write failure 1") == EDM_OK);
    assert(edm_fault_report(fd, "tty-fi-pty", EDM_ERR_PERM, EACCES, false, "permission denied") == EDM_OK);
    assert(find_device(reg, "tty-fi-pty", &d) == EDM_OK);
    pthread_mutex_lock(&d->lock);
    assert(d->state == EDM_STATE_ERROR);
    pthread_mutex_unlock(&d->lock);
    edm_registry_release_device(reg, d);

    /* 6. Recovery failure on permanently missing node */
    assert(edm_fault_report(fd, "tty-badinit", EDM_ERR_TIMEOUT, ETIMEDOUT, false, "timeout 1") == EDM_OK);
    assert(edm_fault_report(fd, "tty-badinit", EDM_ERR_TIMEOUT, ETIMEDOUT, false, "timeout 2") == EDM_OK);
    for (int i = 0; i < 60; ++i) {
        assert(edm_recovery_get_history(rec, "tty-badinit", rhist, 8, &rcnt) == EDM_OK);
        if (rcnt >= 2) break;
        sleep_ms(20);
    }
    assert(rcnt == 2);
    assert(rhist[0].status == EDM_REC_STATUS_FAILED);
    assert(rhist[1].status == EDM_REC_STATUS_FAILED);

    /* 7. Device disconnection + reconnection */
    assert(edm_discovery_handle_event(disc, &iio_info, false) == EDM_OK);
    assert(edm_event_engine_flush(events, 2000) == EDM_OK);
    assert(find_device(reg, "iio-fi0", &d) == EDM_OK);
    pthread_mutex_lock(&d->lock);
    assert(d->state == EDM_STATE_DISCONNECTED);
    pthread_mutex_unlock(&d->lock);
    edm_registry_release_device(reg, d);

    assert(edm_discovery_handle_event(disc, &iio_info, true) == EDM_OK);
    assert(edm_event_engine_flush(events, 2000) == EDM_OK);
    assert(find_device(reg, "iio-fi0", &d) == EDM_OK);
    pthread_mutex_lock(&d->lock);
    assert(d->state == EDM_STATE_ACTIVE);
    pthread_mutex_unlock(&d->lock);
    edm_registry_release_device(reg, d);

    edm_recovery_stop(rec);
    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);
    edm_discovery_destroy(disc);
    edm_fault_detector_destroy(fd);
    edm_recovery_destroy(rec);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);
    close(master_fd);

    unlink(name_p);
    unlink(raw_p);
    rmdir(iio_dir);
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

    RUN_TEST(test_all_fault_injection_scenarios);

    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    printf("All %d fault-injection suite tests passed.\n", g_tests_run);
    return 0;
}
