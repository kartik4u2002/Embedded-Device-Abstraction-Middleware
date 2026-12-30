#include "abstraction/device_abstraction.h"
#include "adapters.h"
#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "events/event_engine.h"
#include "fault_detection/fault_detector.h"
#include "lifecycle/lifecycle_manager.h"
#include "logging/logger.h"
#include "monitoring/health_monitor.h"
#include "recovery/recovery_engine.h"
#include "registry/device_registry.h"

#include <assert.h>
#include <errno.h>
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

static void test_fault_classification_matrix(void)
{
    assert(edm_fault_classify_error(EDM_ERR_DISCONNECTED, 0, false) == EDM_FAULT_DISCONNECTED);
    assert(edm_fault_classify_error(EDM_ERR_IO, ENODEV, false) == EDM_FAULT_DISCONNECTED);
    assert(edm_fault_classify_error(EDM_ERR_TIMEOUT, 0, false) == EDM_FAULT_TIMEOUT);
    assert(edm_fault_classify_error(EDM_ERR_IO, 0, false) == EDM_FAULT_READ_FAILURE);
    assert(edm_fault_classify_error(EDM_ERR_IO, 0, true) == EDM_FAULT_WRITE_FAILURE);
    assert(edm_fault_classify_error(EDM_ERR_PERM, 0, false) == EDM_FAULT_PERMISSION_DENIED);
    assert(edm_fault_classify_error(EDM_ERR_INVALID_DATA, 0, false) == EDM_FAULT_INVALID_DATA);
    assert(edm_fault_classify_error(EDM_ERR_UNSUPPORTED, 0, false) == EDM_FAULT_DRIVER_ERROR);
    assert(edm_fault_classify_error(EDM_ERR_NOT_FOUND, 0, false) == EDM_FAULT_INIT_FAILURE);
    assert(edm_fault_classify_error(EDM_ERR_COMM, 0, false) == EDM_FAULT_MIDDLEWARE_COMM);
}

static void test_backoff_and_jitter_bounds(void)
{
    assert(edm_recovery_compute_backoff_ms(500, 10000, 1, 0, NULL) == 500);
    assert(edm_recovery_compute_backoff_ms(500, 10000, 2, 0, NULL) == 1000);
    assert(edm_recovery_compute_backoff_ms(500, 10000, 3, 0, NULL) == 2000);
    assert(edm_recovery_compute_backoff_ms(500, 10000, 4, 0, NULL) == 4000);
    assert(edm_recovery_compute_backoff_ms(500, 10000, 5, 0, NULL) == 8000);
    assert(edm_recovery_compute_backoff_ms(500, 10000, 6, 0, NULL) == 10000);

    unsigned int seed = 42;
    for (int i = 0; i < 50; ++i) {
        uint32_t d = edm_recovery_compute_backoff_ms(1000, 10000, 1, 20, &seed);
        assert(d >= 800 && d <= 1200);
    }
}

static void test_fault_debouncing_and_automatic_recovery(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    const char *dir = "/tmp/edm_phase5_iio";
    mkdir(dir, 0755);
    char name_path[256], raw_path[256];
    snprintf(name_path, sizeof(name_path), "%s/name", dir);
    snprintf(raw_path, sizeof(raw_path), "%s/in_temp_input", dir);
    write_text(name_path, "sim_iio\n");
    write_text(raw_path, "24000\n");

    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(128, &events) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(16, &reg) == EDM_OK);

    edm_recovery_engine_t *rec_eng = NULL;
    assert(edm_recovery_create(reg, events, &rec_eng) == EDM_OK);
    assert(edm_recovery_start(rec_eng) == EDM_OK);

    edm_fault_detector_t *fd = NULL;
    assert(edm_fault_detector_create(reg, events, rec_eng, &fd) == EDM_OK);

    edm_health_monitor_t *mon = NULL;
    assert(edm_health_monitor_create(reg, events, fd, &mon) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);
    cfg.default_policy.fault_threshold = 3;
    cfg.default_policy.max_retry_attempts = 3;
    cfg.default_policy.recovery_base_backoff_ms = 50;
    cfg.default_policy.recovery_max_backoff_ms = 200;
    cfg.default_policy.recovery_jitter_pct = 0;

    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "iio-phase5");
    snprintf(rec.name, sizeof(rec.name), "sim_iio");
    rec.type = EDM_DEV_TYPE_IIO;
    snprintf(rec.sysfs_path, sizeof(rec.sysfs_path), "%s", dir);
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", dir);
    rec.state = EDM_STATE_DISCOVERED;
    rec.available = true;
    rec.policy = cfg.default_policy;
    assert(register_device(reg, &rec) == EDM_OK);

    edm_device_record_t *dev = NULL;
    assert(find_device(reg, "iio-phase5", &dev) == EDM_OK);
    assert(edm_abstraction_bind_device(dev) == EDM_OK);
    edm_registry_release_device(reg, dev);

    assert(edm_lifecycle_activate_device(reg, events, "iio-phase5") == EDM_OK);

    /* Remove sysfs attribute to simulate fault */
    unlink(raw_path);

    /* 1st & 2nd probe failures must debounce (stay ACTIVE, health=DEGRADED) */
    edm_health_monitor_poll_once(mon, true);
    assert(find_device(reg, "iio-phase5", &dev) == EDM_OK);
    pthread_mutex_lock(&dev->lock);
    assert(dev->state == EDM_STATE_ACTIVE);
    assert(dev->health == EDM_HEALTH_DEGRADED);
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    edm_health_monitor_poll_once(mon, true);
    assert(find_device(reg, "iio-phase5", &dev) == EDM_OK);
    pthread_mutex_lock(&dev->lock);
    assert(dev->state == EDM_STATE_ACTIVE);
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    /* Restore sysfs attribute right after 3rd probe triggers recovery */
    edm_health_monitor_poll_once(mon, true);
    write_text(raw_path, "26000\n");

    /* Wait briefly for recovery worker to finish backoff, reinit, and log history */
    edm_recovery_record_t rhist[8];
    size_t rcnt = 0;
    for (int i = 0; i < 60; ++i) {
        assert(edm_recovery_get_history(rec_eng, "iio-phase5", rhist, 8, &rcnt) == EDM_OK);
        if (rcnt >= 1) {
            break;
        }
        sleep_ms(25);
    }

    assert(rcnt >= 1);
    assert(rhist[rcnt - 1].status == EDM_REC_STATUS_SUCCEEDED);

    assert(find_device(reg, "iio-phase5", &dev) == EDM_OK);
    pthread_mutex_lock(&dev->lock);
    assert(dev->state == EDM_STATE_ACTIVE);
    assert(dev->health == EDM_HEALTH_HEALTHY);
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    edm_fault_record_t fhist[8];
    size_t fcnt = 0;
    assert(edm_fault_get_recent(fd, "iio-phase5", fhist, 8, &fcnt) == EDM_OK);
    assert(fcnt == 3);

    edm_health_metrics_t metrics;
    assert(edm_health_get_device_metrics(mon, "iio-phase5", &metrics) == EDM_OK);
    assert(metrics.status == EDM_HEALTH_HEALTHY);

    edm_system_health_t sys;
    assert(edm_health_get_system_status(mon, &sys) == EDM_OK);
    assert(sys.total_devices == 1);
    assert(sys.active_devices == 1);
    assert(sys.rss_memory_kb > 0);

    edm_recovery_stop(rec_eng);
    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);
    edm_health_monitor_destroy(mon);
    edm_fault_detector_destroy(fd);
    edm_recovery_destroy(rec_eng);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);

    unlink(name_path);
    unlink(raw_path);
    rmdir(dir);
}

static void test_recovery_exhaustion_and_manual_reset(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    const char *dir = "/tmp/edm_phase5_exhaust";
    mkdir(dir, 0755);
    char name_path[256], raw_path[256];
    snprintf(name_path, sizeof(name_path), "%s/name", dir);
    snprintf(raw_path, sizeof(raw_path), "%s/in_temp_input", dir);
    write_text(name_path, "sim_exhaust\n");
    write_text(raw_path, "100\n");

    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(128, &events) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(16, &reg) == EDM_OK);

    edm_recovery_engine_t *rec_eng = NULL;
    assert(edm_recovery_create(reg, events, &rec_eng) == EDM_OK);
    assert(edm_recovery_start(rec_eng) == EDM_OK);

    edm_fault_detector_t *fd = NULL;
    assert(edm_fault_detector_create(reg, events, rec_eng, &fd) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);
    cfg.default_policy.fault_threshold = 1;
    cfg.default_policy.max_retry_attempts = 2;
    cfg.default_policy.recovery_base_backoff_ms = 20;
    cfg.default_policy.recovery_max_backoff_ms = 50;
    cfg.default_policy.recovery_jitter_pct = 0;

    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "iio-exhaust");
    snprintf(rec.name, sizeof(rec.name), "sim_exhaust");
    rec.type = EDM_DEV_TYPE_IIO;
    snprintf(rec.sysfs_path, sizeof(rec.sysfs_path), "%s", dir);
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", dir);
    rec.state = EDM_STATE_DISCOVERED;
    rec.available = true;
    rec.policy = cfg.default_policy;
    assert(register_device(reg, &rec) == EDM_OK);

    edm_device_record_t *dev = NULL;
    assert(find_device(reg, "iio-exhaust", &dev) == EDM_OK);
    assert(edm_abstraction_bind_device(dev) == EDM_OK);
    edm_registry_release_device(reg, dev);

    assert(edm_lifecycle_activate_device(reg, events, "iio-exhaust") == EDM_OK);

    /* Remove attribute and keep it missing so all 2 retries fail */
    unlink(raw_path);
    assert(edm_fault_report(fd, "iio-exhaust", EDM_ERR_IO, EIO, false, "forced I/O failure") == EDM_OK);

    edm_recovery_record_t rhist[8];
    size_t rcnt = 0;
    for (int i = 0; i < 40; ++i) {
        assert(edm_recovery_get_history(rec_eng, "iio-exhaust", rhist, 8, &rcnt) == EDM_OK);
        if (rcnt >= 2) {
            break;
        }
        sleep_ms(25);
    }
    assert(rcnt == 2);
    assert(rhist[0].status == EDM_REC_STATUS_FAILED);
    assert(rhist[1].status == EDM_REC_STATUS_FAILED);

    assert(find_device(reg, "iio-exhaust", &dev) == EDM_OK);
    pthread_mutex_lock(&dev->lock);
    assert(dev->state == EDM_STATE_ERROR);
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    /* Restore file and verify manual reset brings device back to ACTIVE */
    write_text(raw_path, "200\n");
    edm_recovery_record_t manual_rec;
    assert(edm_recovery_manual_reset(rec_eng, "iio-exhaust", &manual_rec) == EDM_OK);
    assert(manual_rec.status == EDM_REC_STATUS_SUCCEEDED);

    assert(find_device(reg, "iio-exhaust", &dev) == EDM_OK);
    pthread_mutex_lock(&dev->lock);
    assert(dev->state == EDM_STATE_ACTIVE);
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    edm_recovery_stop(rec_eng);
    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);
    edm_fault_detector_destroy(fd);
    edm_recovery_destroy(rec_eng);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);

    unlink(name_path);
    unlink(raw_path);
    rmdir(dir);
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

    RUN_TEST(test_fault_classification_matrix);
    RUN_TEST(test_backoff_and_jitter_bounds);
    RUN_TEST(test_fault_debouncing_and_automatic_recovery);
    RUN_TEST(test_recovery_exhaustion_and_manual_reset);

    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    printf("All %d Phase 5 tests passed.\n", g_tests_run);
    return 0;
}
