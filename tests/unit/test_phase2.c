#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "discovery/discovery_manager.h"
#include "logging/logger.h"
#include "registry/device_registry.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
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

static edm_device_record_t make_sample_record(const char *id,
                                              const char *name,
                                              edm_device_type_t type,
                                              const char *path)
{
    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "%s", id);
    snprintf(rec.name, sizeof(rec.name), "%s", name);
    rec.type = type;
    rec.iface = EDM_IFACE_CHARDEV;
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", path);
    snprintf(rec.sysfs_path, sizeof(rec.sysfs_path), "/sys/devices/virtual/%s", id);
    snprintf(rec.vendor, sizeof(rec.vendor), "AcmeEmbedded");
    snprintf(rec.model, sizeof(rec.model), "SimDev-1");
    rec.capabilities = EDM_CAP_READ | EDM_CAP_WRITE;
    rec.state = EDM_STATE_DISCOVERED;
    rec.available = true;
    rec.health = EDM_HEALTH_UNKNOWN;
    return rec;
}

static void test_registry_crud_and_snapshots(void)
{
    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(8, &reg) == EDM_OK);
    assert(edm_registry_count(reg) == 0);

    edm_device_record_t rec1 = make_sample_record("vchar-0", "virtual0", EDM_DEV_TYPE_VIRTUAL_CHAR, "/dev/embedded_virtual_device");
    edm_device_record_t rec2 = make_sample_record("tty-usb0", "ttyUSB0", EDM_DEV_TYPE_TTY, "/dev/ttyUSB0");

    assert(register_device(reg, &rec1) == EDM_OK);
    assert(register_device(reg, &rec1) == EDM_ERR_ALREADY_EXISTS);
    assert(register_device(reg, &rec2) == EDM_OK);
    assert(edm_registry_count(reg) == 2);

    assert(update_device_status(reg, "vchar-0", EDM_STATE_ACTIVE, true, EDM_HEALTH_HEALTHY) == EDM_OK);
    assert(update_device_capabilities(reg, "vchar-0", EDM_CAP_READ | EDM_CAP_RESET) == EDM_OK);

    edm_device_snapshot_t snaps[4];
    size_t count = 0;
    assert(list_devices(reg, snaps, 4, &count) == EDM_OK);
    assert(count == 2);
    assert(strcmp(snaps[0].device_id, "vchar-0") == 0);
    assert(snaps[0].state == EDM_STATE_ACTIVE);
    assert(snaps[0].health == EDM_HEALTH_HEALTHY);
    assert(snaps[0].capabilities == (EDM_CAP_READ | EDM_CAP_RESET));

    assert(unregister_device(reg, "tty-usb0") == EDM_OK);
    assert(unregister_device(reg, "tty-usb0") == EDM_ERR_NOT_FOUND);
    assert(edm_registry_count(reg) == 1);

    edm_registry_destroy(reg);
}

static void test_registry_refcount_prevents_dangling_pointer(void)
{
    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(4, &reg) == EDM_OK);

    edm_device_record_t rec = make_sample_record("iio-dev0", "bmp280", EDM_DEV_TYPE_IIO, "/dev/iio:device0");
    assert(register_device(reg, &rec) == EDM_OK);

    /* Worker acquires a ref via find_device() */
    edm_device_record_t *held = NULL;
    assert(find_device(reg, "iio-dev0", &held) == EDM_OK);
    assert(held != NULL);

    /* Concurrent hotplug/unregister removes device from active lookup */
    assert(unregister_device(reg, "iio-dev0") == EDM_OK);
    assert(edm_registry_count(reg) == 0);

    edm_device_record_t *missing = NULL;
    assert(find_device(reg, "iio-dev0", &missing) == EDM_ERR_NOT_FOUND);

    /* Held pointer remains valid until explicitly released (no UAF under ASan) */
    pthread_mutex_lock(&held->lock);
    assert(strcmp(held->name, "bmp280") == 0);
    pthread_mutex_unlock(&held->lock);

    edm_registry_release_device(reg, held);
    edm_registry_destroy(reg);
}

static void test_discovery_duplicate_and_reconnect(void)
{
    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(64, &reg) == EDM_OK);

    edm_discovery_manager_t *mgr = NULL;
    assert(edm_discovery_create(reg, NULL, &cfg, &mgr) == EDM_OK);

    /* Real startup udev enumeration populates live registry */
    size_t scanned = 0;
    assert(edm_discovery_enumerate_initial(mgr, &scanned) == EDM_OK);
    assert(edm_registry_count(reg) == scanned);

    /* Simulate dynamic add, duplicate add, remove, and reconnect */
    edm_discovery_info_t info;
    memset(&info, 0, sizeof(info));
    snprintf(info.device_id, sizeof(info.device_id), "misc-embedded_virtual_device");
    snprintf(info.name, sizeof(info.name), "embedded_virtual_device");
    info.type = EDM_DEV_TYPE_VIRTUAL_CHAR;
    info.iface = EDM_IFACE_CHARDEV;
    snprintf(info.dev_path, sizeof(info.dev_path), "/dev/embedded_virtual_device");
    snprintf(info.sysfs_path, sizeof(info.sysfs_path), "/sys/class/misc/embedded_virtual_device");
    snprintf(info.vendor, sizeof(info.vendor), "EDM");
    snprintf(info.model, sizeof(info.model), "VirtualChar");

    assert(edm_discovery_handle_event(mgr, &info, true) == EDM_OK);
    assert(edm_registry_count(reg) == scanned + 1);

    /* Duplicate add must not create a duplicate entry */
    assert(edm_discovery_handle_event(mgr, &info, true) == EDM_OK);
    assert(edm_registry_count(reg) == scanned + 1);

    /* Remove marks DISCONNECTED and available=false */
    assert(edm_discovery_handle_event(mgr, &info, false) == EDM_OK);
    edm_device_record_t *dev = NULL;
    assert(find_device(reg, info.device_id, &dev) == EDM_OK);
    pthread_mutex_lock(&dev->lock);
    assert(dev->state == EDM_STATE_DISCONNECTED);
    assert(dev->available == false);
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    /* Reconnect transitions DISCONNECTED -> DISCOVERED and available=true */
    assert(edm_discovery_handle_event(mgr, &info, true) == EDM_OK);
    assert(find_device(reg, info.device_id, &dev) == EDM_OK);
    pthread_mutex_lock(&dev->lock);
    assert(dev->state == EDM_STATE_DISCOVERED);
    assert(dev->available == true);
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    /* Start and stop epoll-driven udev_monitor cleanly */
    assert(edm_discovery_start_monitor(mgr) == EDM_OK);
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };
    nanosleep(&ts, NULL);
    edm_discovery_stop_monitor(mgr);

    edm_discovery_destroy(mgr);
    edm_registry_destroy(reg);
}

typedef struct {
    edm_device_registry_t *reg;
    edm_discovery_manager_t *mgr;
    int worker_id;
} conc_arg_t;

static void *concurrent_registry_worker(void *arg)
{
    conc_arg_t *ca = (conc_arg_t *)arg;
    char dev_id[EDM_MAX_ID_LEN];
    snprintf(dev_id, sizeof(dev_id), "tty-conc%d", ca->worker_id);

    for (int iter = 0; iter < 50; ++iter) {
        edm_discovery_info_t info;
        memset(&info, 0, sizeof(info));
        snprintf(info.device_id, sizeof(info.device_id), "%s", dev_id);
        snprintf(info.name, sizeof(info.name), "conc%d", ca->worker_id);
        info.type = EDM_DEV_TYPE_TTY;
        info.iface = EDM_IFACE_TTY_TERMIOS;
        snprintf(info.dev_path, sizeof(info.dev_path), "/dev/ttyS%d", ca->worker_id);
        snprintf(info.sysfs_path, sizeof(info.sysfs_path), "/sys/class/tty/conc%d", ca->worker_id);
        snprintf(info.vendor, sizeof(info.vendor), "TestVendor");
        snprintf(info.model, sizeof(info.model), "TestModel");

        /* Add + duplicate add */
        assert(edm_discovery_handle_event(ca->mgr, &info, true) == EDM_OK);
        assert(edm_discovery_handle_event(ca->mgr, &info, true) == EDM_OK);

        edm_device_record_t *dev = NULL;
        if (find_device(ca->reg, dev_id, &dev) == EDM_OK) {
            pthread_mutex_lock(&dev->lock);
            dev->comm_success_count++;
            pthread_mutex_unlock(&dev->lock);
            edm_registry_release_device(ca->reg, dev);
        }

        edm_device_snapshot_t snaps[16];
        size_t cnt = 0;
        assert(list_devices(ca->reg, snaps, 16, &cnt) == EDM_OK);

        /* Remove + reconnect */
        assert(edm_discovery_handle_event(ca->mgr, &info, false) == EDM_OK);
        assert(edm_discovery_handle_event(ca->mgr, &info, true) == EDM_OK);
    }
    return NULL;
}

static void test_concurrent_registry_and_discovery(void)
{
    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(64, &reg) == EDM_OK);

    edm_discovery_manager_t *mgr = NULL;
    assert(edm_discovery_create(reg, NULL, &cfg, &mgr) == EDM_OK);

    enum { NUM_WORKERS = 6 };
    pthread_t threads[NUM_WORKERS];
    conc_arg_t args[NUM_WORKERS];

    for (int i = 0; i < NUM_WORKERS; ++i) {
        args[i].reg = reg;
        args[i].mgr = mgr;
        args[i].worker_id = i;
        assert(pthread_create(&threads[i], NULL, concurrent_registry_worker, &args[i]) == 0);
    }
    for (int i = 0; i < NUM_WORKERS; ++i) {
        pthread_join(threads[i], NULL);
    }

    assert(edm_registry_count(reg) == NUM_WORKERS);

    edm_discovery_destroy(mgr);
    edm_registry_destroy(reg);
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

    RUN_TEST(test_registry_crud_and_snapshots);
    RUN_TEST(test_registry_refcount_prevents_dangling_pointer);
    RUN_TEST(test_discovery_duplicate_and_reconnect);
    RUN_TEST(test_concurrent_registry_and_discovery);

    edm_logger_shutdown();
    printf("All %d Phase 2 tests passed.\n", g_tests_run);
    return 0;
}
