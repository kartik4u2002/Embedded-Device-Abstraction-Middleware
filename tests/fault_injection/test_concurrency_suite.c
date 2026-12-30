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

typedef struct {
    edm_device_registry_t *reg;
    edm_discovery_manager_t *disc;
    edm_event_engine_t *events;
    int worker_idx;
    volatile int *stop_flag;
} stress_ctx_t;

static void *discovery_churn_worker(void *arg)
{
    stress_ctx_t *ctx = (stress_ctx_t *)arg;
    char dev_id[EDM_MAX_ID_LEN];
    snprintf(dev_id, sizeof(dev_id), "iio-conc-%d", ctx->worker_idx);

    for (int i = 0; i < 60 && !(*ctx->stop_flag); ++i) {
        edm_discovery_info_t info;
        memset(&info, 0, sizeof(info));
        snprintf(info.device_id, sizeof(info.device_id), "%s", dev_id);
        snprintf(info.name, sizeof(info.name), "conc%d", ctx->worker_idx);
        info.type = EDM_DEV_TYPE_IIO;
        info.iface = EDM_IFACE_IIO_SYSFS;
        snprintf(info.dev_path, sizeof(info.dev_path), "/tmp/edm_conc_iio");
        snprintf(info.sysfs_path, sizeof(info.sysfs_path), "/tmp/edm_conc_iio");

        (void)edm_discovery_handle_event(ctx->disc, &info, true);
        (void)edm_discovery_handle_event(ctx->disc, &info, false);
        (void)edm_discovery_handle_event(ctx->disc, &info, true);
    }
    return NULL;
}

static void *device_io_and_removal_worker(void *arg)
{
    stress_ctx_t *ctx = (stress_ctx_t *)arg;
    for (int i = 0; i < 80 && !(*ctx->stop_flag); ++i) {
        edm_device_record_t *dev = NULL;
        if (find_device(ctx->reg, "iio-shared", &dev) == EDM_OK) {
            uint8_t buf[32];
            edm_device_data_t data = { .data = buf, .data_cap = sizeof(buf) };
            (void)edm_device_op_read(dev, &data);
            edm_registry_release_device(ctx->reg, dev);
        }
        edm_device_snapshot_t snaps[32];
        size_t cnt = 0;
        (void)list_devices(ctx->reg, snaps, 32, &cnt);
    }
    return NULL;
}

static void test_concurrency_churn_removal_and_graceful_shutdown(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    const char *dir = "/tmp/edm_conc_iio";
    mkdir(dir, 0755);
    char name_p[256], raw_p[256];
    snprintf(name_p, sizeof(name_p), "%s/name", dir);
    snprintf(raw_p, sizeof(raw_p), "%s/in_temp_input", dir);
    FILE *fp = fopen(name_p, "w");
    assert(fp != NULL);
    fputs("conc_iio\n", fp);
    fclose(fp);
    fp = fopen(raw_p, "w");
    assert(fp != NULL);
    fputs("22000\n", fp);
    fclose(fp);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);
    cfg.default_policy.monitor_interval_ms = 100;

    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(256, &events) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(64, &reg) == EDM_OK);

    edm_recovery_engine_t *rec = NULL;
    assert(edm_recovery_create(reg, events, &rec) == EDM_OK);
    assert(edm_recovery_start(rec) == EDM_OK);

    edm_fault_detector_t *fd = NULL;
    assert(edm_fault_detector_create(reg, events, rec, &fd) == EDM_OK);

    edm_health_monitor_t *mon = NULL;
    assert(edm_health_monitor_create(reg, events, fd, &mon) == EDM_OK);
    assert(edm_health_monitor_start(mon) == EDM_OK);

    edm_discovery_manager_t *disc = NULL;
    assert(edm_discovery_create(reg, events, &cfg, &disc) == EDM_OK);
    assert(edm_discovery_start_monitor(disc) == EDM_OK);

    edm_ipc_config_t icfg = {
        .socket_mode = 0660,
        .max_clients = 16,
        .max_frame_bytes = 65536
    };
    snprintf(icfg.socket_path, sizeof(icfg.socket_path), "/tmp/edm_conc_test.sock");
    edm_ipc_server_t *ipc = NULL;
    assert(edm_ipc_server_create(&icfg, reg, events, mon, rec, &ipc) == EDM_OK);
    assert(edm_ipc_server_start(ipc) == EDM_OK);

    /* Register & activate shared IIO device read concurrently while removing/re-registering */
    edm_device_record_t shared;
    memset(&shared, 0, sizeof(shared));
    snprintf(shared.device_id, sizeof(shared.device_id), "iio-shared");
    snprintf(shared.name, sizeof(shared.name), "conc_iio");
    shared.type = EDM_DEV_TYPE_IIO;
    snprintf(shared.dev_path, sizeof(shared.dev_path), "%s", dir);
    snprintf(shared.sysfs_path, sizeof(shared.sysfs_path), "%s", dir);
    shared.state = EDM_STATE_DISCOVERED;
    shared.available = true;
    shared.policy = cfg.default_policy;
    assert(register_device(reg, &shared) == EDM_OK);

    edm_device_record_t *d = NULL;
    assert(find_device(reg, "iio-shared", &d) == EDM_OK);
    assert(edm_abstraction_bind_device(d) == EDM_OK);
    edm_registry_release_device(reg, d);
    assert(edm_lifecycle_activate_device(reg, events, "iio-shared") == EDM_OK);

    volatile int stop_flag = 0;
    enum { N_CHURN = 4, N_IO = 4 };
    pthread_t churn_th[N_CHURN];
    pthread_t io_th[N_IO];
    stress_ctx_t churn_ctx[N_CHURN];
    stress_ctx_t io_ctx[N_IO];

    for (int i = 0; i < N_CHURN; ++i) {
        churn_ctx[i] = (stress_ctx_t){ reg, disc, events, i, &stop_flag };
        assert(pthread_create(&churn_th[i], NULL, discovery_churn_worker, &churn_ctx[i]) == 0);
    }
    for (int i = 0; i < N_IO; ++i) {
        io_ctx[i] = (stress_ctx_t){ reg, disc, events, i, &stop_flag };
        assert(pthread_create(&io_th[i], NULL, device_io_and_removal_worker, &io_ctx[i]) == 0);
    }

    /* Unregister shared device mid-flight while IO threads hold find_device refs */
    struct timespec ts = { 0, 20000000L };
    nanosleep(&ts, NULL);
    (void)unregister_device(reg, "iio-shared");

    for (int i = 0; i < N_CHURN; ++i) pthread_join(churn_th[i], NULL);
    for (int i = 0; i < N_IO; ++i) pthread_join(io_th[i], NULL);

    /* Graceful shutdown while all background engines are live */
    edm_ipc_server_stop(ipc);
    edm_discovery_stop_monitor(disc);
    edm_health_monitor_stop(mon);
    edm_recovery_stop(rec);
    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);

    edm_ipc_server_destroy(ipc);
    edm_discovery_destroy(disc);
    edm_health_monitor_destroy(mon);
    edm_fault_detector_destroy(fd);
    edm_recovery_destroy(rec);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);

    unlink("/tmp/edm_conc_test.sock");
    unlink(name_p);
    unlink(raw_p);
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

    RUN_TEST(test_concurrency_churn_removal_and_graceful_shutdown);

    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    printf("All %d concurrency suite tests passed.\n", g_tests_run);
    return 0;
}
