#include "abstraction/device_abstraction.h"
#include "adapters.h"
#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "discovery/discovery_manager.h"
#include "events/event_engine.h"
#include "lifecycle/lifecycle_manager.h"
#include "logging/logger.h"
#include "registry/device_registry.h"

#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_tests_run = 0;

#define RUN_TEST(fn)                                      \
    do {                                                  \
        printf("[RUN ] %s\n", #fn);                       \
        fn();                                             \
        ++g_tests_run;                                    \
        printf("[PASS] %s\n", #fn);                       \
    } while (0)

static void test_lifecycle_fsm_matrix(void)
{
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_NOT_DISCOVERED, EDM_STATE_DISCOVERED));
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_DISCOVERED, EDM_STATE_INITIALIZING));
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_INITIALIZING, EDM_STATE_READY));
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_READY, EDM_STATE_ACTIVE));
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_ACTIVE, EDM_STATE_ERROR));
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_ERROR, EDM_STATE_INITIALIZING));
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_ACTIVE, EDM_STATE_DISCONNECTED));
    assert(edm_lifecycle_is_valid_transition(EDM_STATE_DISCONNECTED, EDM_STATE_DISCOVERED));

    /* Disallowed transitions */
    assert(!edm_lifecycle_is_valid_transition(EDM_STATE_DISCOVERED, EDM_STATE_ACTIVE));
    assert(!edm_lifecycle_is_valid_transition(EDM_STATE_DISCONNECTED, EDM_STATE_ACTIVE));
    assert(!edm_lifecycle_is_valid_transition(EDM_STATE_ERROR, EDM_STATE_ACTIVE));
    assert(!edm_lifecycle_is_valid_transition(EDM_STATE_ACTIVE, EDM_STATE_ACTIVE));
}

static void test_bounded_event_queue_and_backpressure(void)
{
    edm_event_engine_t *engine = NULL;
    assert(edm_event_engine_create(4, &engine) == EDM_OK);

    edm_event_t info_evt;
    memset(&info_evt, 0, sizeof(info_evt));
    info_evt.type = EDM_EVT_DEVICE_DISCOVERED;
    info_evt.severity = EDM_SEV_INFO;
    snprintf(info_evt.device_id, sizeof(info_evt.device_id), "dev-1");

    for (int i = 0; i < 4; ++i) {
        snprintf(info_evt.message, sizeof(info_evt.message), "info-%d", i);
        assert(edm_event_engine_publish(engine, &info_evt) == EDM_OK);
    }
    assert(edm_event_engine_queue_size(engine) == 4);

    /* 5th INFO event must hit bounded backpressure */
    assert(edm_event_engine_publish(engine, &info_evt) == EDM_ERR_QUEUE_FULL);
    assert(edm_event_engine_dropped_count(engine) == 1);

    /* Higher-priority ERROR event evicts oldest INFO event instead of being lost */
    edm_event_t err_evt = info_evt;
    err_evt.type = EDM_EVT_DEVICE_FAILURE;
    err_evt.severity = EDM_SEV_ERROR;
    snprintf(err_evt.message, sizeof(err_evt.message), "critical-fault");
    assert(edm_event_engine_publish(engine, &err_evt) == EDM_OK);
    assert(edm_event_engine_queue_size(engine) == 4);
    assert(edm_event_engine_dropped_count(engine) == 2);

    edm_event_engine_destroy(engine);
}

typedef struct {
    pthread_mutex_t lock;
    size_t received;
    size_t failures_seen;
} sub_counter_t;

static void count_events_cb(const edm_event_t *evt, void *user_ctx)
{
    sub_counter_t *c = (sub_counter_t *)user_ctx;
    pthread_mutex_lock(&c->lock);
    c->received++;
    if (evt->type == EDM_EVT_DEVICE_FAILURE) {
        c->failures_seen++;
    }
    pthread_mutex_unlock(&c->lock);
}

typedef struct {
    edm_event_engine_t *engine;
    int id;
} prod_arg_t;

static void *event_producer_worker(void *arg)
{
    prod_arg_t *pa = (prod_arg_t *)arg;
    for (int i = 0; i < 40; ++i) {
        edm_event_t evt;
        memset(&evt, 0, sizeof(evt));
        evt.type = EDM_EVT_STATE_CHANGED;
        evt.severity = EDM_SEV_INFO;
        snprintf(evt.device_id, sizeof(evt.device_id), "dev-%d", pa->id);
        snprintf(evt.message, sizeof(evt.message), "msg-%d", i);
        assert(edm_event_engine_publish(pa->engine, &evt) == EDM_OK);
    }
    return NULL;
}

static void test_concurrent_event_producers_and_flush(void)
{
    edm_event_engine_t *engine = NULL;
    assert(edm_event_engine_create(256, &engine) == EDM_OK);

    sub_counter_t counter = { .lock = PTHREAD_MUTEX_INITIALIZER, .received = 0, .failures_seen = 0 };
    assert(edm_event_engine_subscribe(engine, count_events_cb, &counter) == EDM_OK);
    assert(edm_event_engine_start(engine) == EDM_OK);

    enum { NUM_PROD = 4 };
    pthread_t threads[NUM_PROD];
    prod_arg_t args[NUM_PROD];
    for (int i = 0; i < NUM_PROD; ++i) {
        args[i].engine = engine;
        args[i].id = i;
        assert(pthread_create(&threads[i], NULL, event_producer_worker, &args[i]) == 0);
    }
    for (int i = 0; i < NUM_PROD; ++i) {
        pthread_join(threads[i], NULL);
    }

    assert(edm_event_engine_flush(engine, 2000) == EDM_OK);
    assert(edm_event_engine_processed_count(engine) == 160);
    assert(counter.received == 160);

    edm_event_t hist[32];
    size_t hcount = 0;
    assert(edm_event_engine_get_history(engine, "dev-2", hist, 32, &hcount) == EDM_OK);
    assert(hcount == 32);

    edm_event_engine_destroy(engine);
    pthread_mutex_destroy(&counter.lock);
}

typedef struct {
    edm_device_registry_t *registry;
    edm_event_engine_t *events;
} lc_sub_ctx_t;

static void lifecycle_auto_activate_cb(const edm_event_t *evt, void *user_ctx)
{
    lc_sub_ctx_t *ctx = (lc_sub_ctx_t *)user_ctx;
    if (evt->type == EDM_EVT_DEVICE_DISCOVERED ||
        evt->type == EDM_EVT_DEVICE_RECONNECTED) {
        (void)edm_lifecycle_activate_device(ctx->registry, ctx->events, evt->device_id);
    }
}

static void test_discovery_event_lifecycle_integration(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    assert(master_fd >= 0);
    assert(grantpt(master_fd) == 0);
    assert(unlockpt(master_fd) == 0);
    const char *slave_path = ptsname(master_fd);
    assert(slave_path != NULL);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(128, &events) == EDM_OK);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(32, &reg) == EDM_OK);

    lc_sub_ctx_t sub_ctx = { .registry = reg, .events = events };
    assert(edm_event_engine_subscribe(events, lifecycle_auto_activate_cb, &sub_ctx) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    edm_discovery_manager_t *mgr = NULL;
    assert(edm_discovery_create(reg, events, &cfg, &mgr) == EDM_OK);

    /* 1. Good PTY device -> automatically becomes ACTIVE */
    edm_discovery_info_t good;
    memset(&good, 0, sizeof(good));
    snprintf(good.device_id, sizeof(good.device_id), "tty-pty-good");
    snprintf(good.name, sizeof(good.name), "pty-good");
    good.type = EDM_DEV_TYPE_TTY;
    good.iface = EDM_IFACE_TTY_TERMIOS;
    snprintf(good.dev_path, sizeof(good.dev_path), "%s", slave_path);
    snprintf(good.sysfs_path, sizeof(good.sysfs_path), "/sys/class/tty/pty-good");

    /* 2. Bad TTY path -> automatically transitions DISCOVERED -> INITIALIZING -> ERROR */
    edm_discovery_info_t bad = good;
    snprintf(bad.device_id, sizeof(bad.device_id), "tty-missing");
    snprintf(bad.name, sizeof(bad.name), "tty-missing");
    snprintf(bad.dev_path, sizeof(bad.dev_path), "/dev/nonexistent_tty_phase4");

    assert(edm_discovery_handle_event(mgr, &good, true) == EDM_OK);
    assert(edm_discovery_handle_event(mgr, &bad, true) == EDM_OK);
    assert(edm_event_engine_flush(events, 2000) == EDM_OK);

    edm_device_record_t *d_good = NULL;
    edm_device_record_t *d_bad = NULL;
    assert(find_device(reg, "tty-pty-good", &d_good) == EDM_OK);
    assert(find_device(reg, "tty-missing", &d_bad) == EDM_OK);

    pthread_mutex_lock(&d_good->lock);
    assert(d_good->state == EDM_STATE_ACTIVE);
    assert(d_good->available == true);
    pthread_mutex_unlock(&d_good->lock);

    pthread_mutex_lock(&d_bad->lock);
    assert(d_bad->state == EDM_STATE_ERROR);
    assert(d_bad->available == false);
    pthread_mutex_unlock(&d_bad->lock);

    edm_registry_release_device(reg, d_good);
    edm_registry_release_device(reg, d_bad);

    /* 3. Remove and reconnect PTY device */
    assert(edm_discovery_handle_event(mgr, &good, false) == EDM_OK);
    assert(edm_event_engine_flush(events, 2000) == EDM_OK);

    assert(find_device(reg, "tty-pty-good", &d_good) == EDM_OK);
    assert(d_good->state == EDM_STATE_DISCONNECTED);
    edm_registry_release_device(reg, d_good);

    assert(edm_discovery_handle_event(mgr, &good, true) == EDM_OK);
    assert(edm_event_engine_flush(events, 2000) == EDM_OK);

    assert(find_device(reg, "tty-pty-good", &d_good) == EDM_OK);
    assert(d_good->state == EDM_STATE_ACTIVE);
    edm_registry_release_device(reg, d_good);

    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);
    edm_discovery_destroy(mgr);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);
    close(master_fd);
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

    RUN_TEST(test_lifecycle_fsm_matrix);
    RUN_TEST(test_bounded_event_queue_and_backpressure);
    RUN_TEST(test_concurrent_event_producers_and_flush);
    RUN_TEST(test_discovery_event_lifecycle_integration);

    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    printf("All %d Phase 4 tests passed.\n", g_tests_run);
    return 0;
}
