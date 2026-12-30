#include "abstraction/device_abstraction.h"
#include "adapters.h"
#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "events/event_engine.h"
#include "fault_detection/fault_detector.h"
#include "ipc/ipc_server.h"
#include "lifecycle/lifecycle_manager.h"
#include "logging/logger.h"
#include "monitoring/health_monitor.h"
#include "persistence/db_manager.h"
#include "recovery/recovery_engine.h"
#include "registry/device_registry.h"

#include <arpa/inet.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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

static int connect_uds(const char *sock_path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    assert(strlen(sock_path) < sizeof(addr.sun_path));
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", sock_path);
    assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    return fd;
}

static void test_sqlite_migrations_fk_and_persistence(void)
{
    const char *db_path = "/tmp/edm_phase7_unit.db";
    unlink(db_path);

    edm_db_manager_t *db = NULL;
    assert(edm_db_open(db_path, &db) == EDM_OK);
    assert(edm_db_schema_version(db) == 1);

    edm_device_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snprintf(snap.device_id, sizeof(snap.device_id), "tty-db0");
    snprintf(snap.name, sizeof(snap.name), "ttyDB0");
    snap.type = EDM_DEV_TYPE_TTY;
    snap.iface = EDM_IFACE_TTY_TERMIOS;
    snprintf(snap.dev_path, sizeof(snap.dev_path), "/dev/ttyS0");
    snprintf(snap.sysfs_path, sizeof(snap.sysfs_path), "/sys/class/tty/ttyS0");
    snprintf(snap.vendor, sizeof(snap.vendor), "Acme");
    snprintf(snap.model, sizeof(snap.model), "UART");
    snap.capabilities = EDM_CAP_READ | EDM_CAP_WRITE;
    snap.state = EDM_STATE_ACTIVE;
    snap.available = true;
    snap.health = EDM_HEALTH_HEALTHY;
    assert(edm_db_upsert_device(db, &snap) == EDM_OK);

    /* FK enforcement: inserting event for unknown device must fail */
    edm_event_t bad_evt;
    memset(&bad_evt, 0, sizeof(bad_evt));
    bad_evt.event_id = 1;
    bad_evt.type = EDM_EVT_DEVICE_DISCOVERED;
    bad_evt.severity = EDM_SEV_INFO;
    snprintf(bad_evt.device_id, sizeof(bad_evt.device_id), "unknown-dev");
    assert(edm_db_insert_event(db, &bad_evt) == EDM_ERR_IO);

    /* Valid event insert + query */
    edm_event_t good_evt = bad_evt;
    snprintf(good_evt.device_id, sizeof(good_evt.device_id), "tty-db0");
    snprintf(good_evt.message, sizeof(good_evt.message), "Activated cleanly");
    assert(edm_db_insert_event(db, &good_evt) == EDM_OK);

    edm_db_event_row_t erows[8];
    size_t ecount = 0;
    assert(edm_db_query_events(db, "tty-db0", erows, 8, &ecount) == EDM_OK);
    assert(ecount == 1);
    assert(strcmp(erows[0].event_type, "DEVICE_DISCOVERED") == 0);

    /* Save & reload device policy config */
    edm_device_policy_config_t pol = {
        .monitor_interval_ms = 1500,
        .comm_timeout_ms = 600,
        .recovery_enabled = true,
        .max_retry_attempts = 4,
        .recovery_base_backoff_ms = 250,
        .recovery_max_backoff_ms = 5000,
        .recovery_jitter_pct = 15,
        .fault_threshold = 2
    };
    assert(edm_db_save_device_config(db, "tty-db0", &pol) == EDM_OK);

    edm_device_policy_config_t loaded;
    memset(&loaded, 0, sizeof(loaded));
    assert(edm_db_load_device_config(db, "tty-db0", &loaded) == EDM_OK);
    assert(loaded.monitor_interval_ms == 1500);
    assert(loaded.max_retry_attempts == 4);
    assert(loaded.fault_threshold == 2);

    /* Recovery log persistence */
    edm_recovery_record_t rrec;
    memset(&rrec, 0, sizeof(rrec));
    rrec.attempt_id = 77;
    snprintf(rrec.device_id, sizeof(rrec.device_id), "tty-db0");
    rrec.trigger_fault = EDM_FAULT_TIMEOUT;
    rrec.strategy = EDM_RECOVERY_REOPEN_FD;
    rrec.status = EDM_REC_STATUS_SUCCEEDED;
    rrec.attempt_number = 1;
    rrec.backoff_ms = 250;
    rrec.started_at = edm_timestamp_now();
    rrec.finished_at = rrec.started_at;
    snprintf(rrec.notes, sizeof(rrec.notes), "Reopened fd");
    assert(edm_db_insert_recovery(db, &rrec) == EDM_OK);

    edm_db_recovery_row_t rrows[8];
    size_t rcount = 0;
    assert(edm_db_query_recovery_history(db, "tty-db0", rrows, 8, &rcount) == EDM_OK);
    assert(rcount == 1);
    assert(rrows[0].attempt_id == 77);
    assert(strcmp(rrows[0].status, "SUCCEEDED") == 0);

    /* Health metric & middleware log + prune */
    edm_health_metrics_t hm;
    memset(&hm, 0, sizeof(hm));
    snprintf(hm.device_id, sizeof(hm.device_id), "tty-db0");
    hm.status = EDM_HEALTH_HEALTHY;
    hm.state = EDM_STATE_ACTIVE;
    hm.avg_latency_us = 120;
    assert(edm_db_insert_health_metric(db, &hm) == EDM_OK);
    assert(edm_db_insert_middleware_log(db, "INFO", "test", "tty-db0", 0, "ok") == EDM_OK);

    assert(edm_db_prune_older_than(db, edm_timestamp_now().wall_ms + 60000LL) == EDM_OK);
    assert(edm_db_query_events(db, "tty-db0", erows, 8, &ecount) == EDM_OK);
    assert(ecount == 0);

    edm_db_close(db);
    unlink(db_path);
}

static void test_ipc_framed_protocol_and_all_commands(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    const char *db_path = "/tmp/edm_phase7_ipc.db";
    const char *sock_path = "/tmp/edm_phase7_ipc.sock";
    unlink(db_path);
    unlink(sock_path);

    int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    assert(master_fd >= 0);
    assert(grantpt(master_fd) == 0);
    assert(unlockpt(master_fd) == 0);
    const char *slave_path = ptsname(master_fd);
    assert(slave_path != NULL);

    edm_db_manager_t *db = NULL;
    assert(edm_db_open(db_path, &db) == EDM_OK);

    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(128, &events) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(16, &reg) == EDM_OK);

    edm_recovery_engine_t *recovery = NULL;
    assert(edm_recovery_create(reg, events, &recovery) == EDM_OK);
    edm_recovery_set_db(recovery, db);
    assert(edm_recovery_start(recovery) == EDM_OK);

    edm_fault_detector_t *faults = NULL;
    assert(edm_fault_detector_create(reg, events, recovery, &faults) == EDM_OK);

    edm_health_monitor_t *mon = NULL;
    assert(edm_health_monitor_create(reg, events, faults, &mon) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "tty-ipc0");
    snprintf(rec.name, sizeof(rec.name), "pty-ipc0");
    rec.type = EDM_DEV_TYPE_TTY;
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", slave_path);
    rec.state = EDM_STATE_DISCOVERED;
    rec.available = true;
    rec.policy = cfg.default_policy;
    assert(register_device(reg, &rec) == EDM_OK);

    edm_device_record_t *dev = NULL;
    assert(find_device(reg, "tty-ipc0", &dev) == EDM_OK);
    assert(edm_abstraction_bind_device(dev) == EDM_OK);
    edm_registry_release_device(reg, dev);

    assert(edm_lifecycle_activate_device(reg, events, "tty-ipc0") == EDM_OK);
    assert(edm_event_engine_flush(events, 2000) == EDM_OK);

    /* Upsert device + seed one event in SQLite */
    edm_device_snapshot_t snaps[4];
    size_t scnt = 0;
    assert(list_devices(reg, snaps, 4, &scnt) == EDM_OK);
    assert(scnt == 1);
    assert(edm_db_upsert_device(db, &snaps[0]) == EDM_OK);

    edm_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_id = 10;
    ev.type = EDM_EVT_DEVICE_ACTIVATED;
    ev.severity = EDM_SEV_INFO;
    snprintf(ev.device_id, sizeof(ev.device_id), "tty-ipc0");
    snprintf(ev.message, sizeof(ev.message), "IPC test device active");
    assert(edm_db_insert_event(db, &ev) == EDM_OK);

    edm_ipc_config_t icfg = {
        .socket_mode = 0660,
        .max_clients = 8,
        .max_frame_bytes = 65536
    };
    snprintf(icfg.socket_path, sizeof(icfg.socket_path), "%s", sock_path);

    edm_ipc_server_t *srv = NULL;
    assert(edm_ipc_server_create(&icfg, reg, events, mon, recovery, &srv) == EDM_OK);
    edm_ipc_server_set_db(srv, db);
    edm_ipc_server_set_faults(srv, faults);
    assert(edm_ipc_server_start(srv) == EDM_OK);

    struct stat st;
    assert(stat(sock_path, &st) == 0);
    assert((st.st_mode & 0777) == 0660);

    int cfd = connect_uds(sock_path);

    /* 1. Send intentionally fragmented frame (split header + split body) */
    const char *req1 = "{\"request_id\":\"r1\",\"command\":\"LIST_DEVICES\"}";
    uint32_t net_len = htonl((uint32_t)strlen(req1));
    uint8_t hdr[4];
    memcpy(hdr, &net_len, 4);
    assert(write(cfd, hdr, 2) == 2);
    sleep_ms(10);
    assert(write(cfd, hdr + 2, 2) == 2);
    assert(write(cfd, req1, 10) == 10);
    sleep_ms(10);
    assert(write(cfd, req1 + 10, strlen(req1) - 10) == (ssize_t)(strlen(req1) - 10));

    char *resp = NULL;
    size_t rlen = 0;
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":true") != NULL);
    assert(strstr(resp, "\"tty-ipc0\"") != NULL);
    free(resp);

    /* 2. GET_DEVICE, GET_DEVICE_HEALTH, GET_SYSTEM_HEALTH */
    const char *req2 = "{\"request_id\":\"r2\",\"command\":\"GET_DEVICE\",\"device_id\":\"tty-ipc0\"}";
    assert(edm_ipc_send_frame(cfd, req2, strlen(req2)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":true") != NULL);
    assert(strstr(resp, "\"monitor_interval_ms\":2000") != NULL);
    free(resp);

    const char *req3 = "{\"request_id\":\"r3\",\"command\":\"GET_DEVICE_HEALTH\",\"device_id\":\"tty-ipc0\"}";
    assert(edm_ipc_send_frame(cfd, req3, strlen(req3)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":true") != NULL);
    free(resp);

    const char *req4 = "{\"request_id\":\"r4\",\"command\":\"GET_SYSTEM_HEALTH\"}";
    assert(edm_ipc_send_frame(cfd, req4, strlen(req4)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"daemon_status\":\"RUNNING\"") != NULL);
    assert(strstr(resp, "\"total_devices\":1") != NULL);
    free(resp);

    /* 3. UPDATE_DEVICE_CONFIG valid + invalid */
    const char *req5 =
        "{\"request_id\":\"r5\",\"command\":\"UPDATE_DEVICE_CONFIG\",\"device_id\":\"tty-ipc0\","
        "\"config\":{\"monitor_interval_ms\":1250,\"comm_timeout_ms\":750,\"max_retry_attempts\":5}}";
    assert(edm_ipc_send_frame(cfd, req5, strlen(req5)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":true") != NULL);
    assert(strstr(resp, "\"monitor_interval_ms\":1250") != NULL);
    free(resp);

    const char *req5_bad =
        "{\"request_id\":\"r5b\",\"command\":\"UPDATE_DEVICE_CONFIG\",\"device_id\":\"tty-ipc0\","
        "\"config\":{\"monitor_interval_ms\":5}}";
    assert(edm_ipc_send_frame(cfd, req5_bad, strlen(req5_bad)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":false") != NULL);
    free(resp);

    /* 4. RESET_DEVICE -> GET_RECOVERY_HISTORY -> GET_DEVICE_EVENTS */
    const char *req6 = "{\"request_id\":\"r6\",\"command\":\"RESET_DEVICE\",\"device_id\":\"tty-ipc0\"}";
    assert(edm_ipc_send_frame(cfd, req6, strlen(req6)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":true") != NULL);
    assert(strstr(resp, "\"SUCCEEDED\"") != NULL);
    free(resp);

    const char *req7 = "{\"request_id\":\"r7\",\"command\":\"GET_RECOVERY_HISTORY\",\"device_id\":\"tty-ipc0\"}";
    assert(edm_ipc_send_frame(cfd, req7, strlen(req7)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":true") != NULL);
    assert(strstr(resp, "\"MANUAL_RESET\"") != NULL);
    free(resp);

    const char *req8 = "{\"request_id\":\"r8\",\"command\":\"GET_DEVICE_EVENTS\",\"device_id\":\"tty-ipc0\"}";
    assert(edm_ipc_send_frame(cfd, req8, strlen(req8)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":true") != NULL);
    assert(strstr(resp, "IPC test device active") != NULL);
    free(resp);

    /* 5. Unknown command returns structured error */
    const char *req9 = "{\"request_id\":\"r9\",\"command\":\"NO_SUCH_CMD\"}";
    assert(edm_ipc_send_frame(cfd, req9, strlen(req9)) == EDM_OK);
    assert(edm_ipc_recv_frame(cfd, 65536, &resp, &rlen) == EDM_OK);
    assert(strstr(resp, "\"ok\":false") != NULL);
    free(resp);

    close(cfd);

    edm_ipc_server_stop(srv);
    edm_recovery_stop(recovery);
    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);

    edm_ipc_server_destroy(srv);
    edm_health_monitor_destroy(mon);
    edm_fault_detector_destroy(faults);
    edm_recovery_destroy(recovery);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);
    edm_db_close(db);
    close(master_fd);

    unlink(db_path);
    unlink(sock_path);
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

    RUN_TEST(test_sqlite_migrations_fk_and_persistence);
    RUN_TEST(test_ipc_framed_protocol_and_all_commands);

    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    printf("All %d Phase 7 tests passed.\n", g_tests_run);
    return 0;
}
