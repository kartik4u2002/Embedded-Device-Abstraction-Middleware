#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "communication/comm_engine.h"
#include "config/config_manager.h"
#include "discovery/discovery_manager.h"
#include "logging/logger.h"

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

static void *logger_worker(void *arg)
{
    int id = *(int *)arg;
    for (int i = 0; i < 25; ++i) {
        EDM_LOG_INFO("test_worker", "ttyS0", "worker=%d iter=%d", id, i);
    }
    return NULL;
}

static void test_logger_multithreaded_and_json(void)
{
    const char *log_path = "/tmp/edm_phase1_test.log";
    unlink(log_path);

    edm_logger_config_t cfg = {
        .min_level = EDM_LOG_INFO,
        .log_to_stderr = false,
        .json_format = true,
        .log_file_path = log_path
    };
    assert(edm_logger_init(&cfg) == EDM_OK);

    pthread_t threads[4];
    int ids[4] = {0, 1, 2, 3};
    for (int i = 0; i < 4; ++i) {
        assert(pthread_create(&threads[i], NULL, logger_worker, &ids[i]) == 0);
    }
    for (int i = 0; i < 4; ++i) {
        pthread_join(threads[i], NULL);
    }

    edm_logger_shutdown();
    edm_logger_config_t silent_cfg = {
        .min_level = EDM_LOG_FATAL,
        .log_to_stderr = false,
        .json_format = false,
        .log_file_path = NULL
    };
    edm_logger_init(&silent_cfg);

    FILE *fp = fopen(log_path, "r");
    assert(fp != NULL);
    char line[1024];
    int count = 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
        assert(strstr(line, "\"level\":\"INFO\"") != NULL);
        assert(strstr(line, "\"device_id\":\"ttyS0\"") != NULL);
        ++count;
    }
    fclose(fp);
    unlink(log_path);
    assert(count == 100);
}

static void test_config_validation_and_load(void)
{
    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);
    assert(edm_config_validate_daemon(&cfg) == EDM_OK);

    cfg.default_policy.monitor_interval_ms = 10; /* below minimum 100ms */
    assert(edm_config_validate_daemon(&cfg) == EDM_ERR_CONFIG);

    edm_daemon_config_t loaded;
    assert(edm_config_load_file("config/daemon.conf.example", &loaded) == EDM_OK);
    assert(loaded.enable_iio == true);
    assert(loaded.default_policy.max_retry_attempts == 3);
    assert(loaded.ipc_socket_mode == 0660);
}

static void test_comm_fd_and_selective_epoll(void)
{
    /* 1. Missing device path maps ENOENT -> EDM_ERR_NOT_FOUND */
    edm_comm_channel_t bad_ch;
    edm_comm_channel_init(&bad_ch, "/dev/nonexistent_edm_device_xyz", false, 200);
    assert(edm_comm_open(&bad_ch, O_RDONLY) == EDM_ERR_NOT_FOUND);
    assert(bad_ch.is_open == false);
    assert(bad_ch.fd == -1);

    /* 2. Regular file with supports_epoll = false succeeds */
    const char *tmp_path = "/tmp/edm_phase1_comm.dat";
    FILE *fp = fopen(tmp_path, "wb+");
    assert(fp != NULL);
    fclose(fp);

    edm_comm_channel_t file_ch;
    edm_comm_channel_init(&file_ch, tmp_path, false, 500);
    assert(edm_comm_open(&file_ch, O_RDWR) == EDM_OK);

    const char *payload = "EDM_COMM_OK";
    size_t written = 0;
    assert(edm_comm_write(&file_ch, payload, strlen(payload), &written, 200) == EDM_OK);
    assert(written == strlen(payload));
    assert(lseek(file_ch.fd, 0, SEEK_SET) == 0);

    char buf[32] = {0};
    size_t nread = 0;
    assert(edm_comm_read(&file_ch, buf, sizeof(buf) - 1, &nread, 200) == EDM_OK);
    assert(nread == strlen(payload));
    assert(strcmp(buf, payload) == 0);
    assert(edm_comm_close(&file_ch) == EDM_OK);
    assert(file_ch.fd == -1);
    assert(file_ch.is_open == false);
    unlink(tmp_path);

    /* 3. Pipe fds DO support epoll: verify timeout and readiness */
    int pipefds[2] = {-1, -1};
    assert(pipe(pipefds) == 0);

    edm_comm_channel_t rx_ch;
    edm_comm_channel_init(&rx_ch, "pipe-rx", true, 50);
    rx_ch.fd = pipefds[0];
    rx_ch.is_open = true;

    char pbuf[16];
    size_t pread = 0;
    /* Empty pipe must time out cleanly rather than blocking indefinitely */
    assert(edm_comm_read(&rx_ch, pbuf, sizeof(pbuf), &pread, 50) == EDM_ERR_TIMEOUT);

    const char *msg = "PING";
    assert(write(pipefds[1], msg, 4) == 4);
    assert(edm_comm_read(&rx_ch, pbuf, sizeof(pbuf), &pread, 200) == EDM_OK);
    assert(pread == 4);
    assert(memcmp(pbuf, "PING", 4) == 0);

    edm_comm_close(&rx_ch);
    close(pipefds[1]);
}

typedef struct {
    size_t count;
} scan_ctx_t;

static void on_device_found(const edm_discovery_info_t *info, bool added, void *user_ctx)
{
    scan_ctx_t *ctx = (scan_ctx_t *)user_ctx;
    assert(info != NULL);
    assert(added == true);
    assert(info->device_id[0] != '\0');
    assert(info->sysfs_path[0] != '\0');
    assert(info->type != EDM_DEV_TYPE_UNKNOWN);
    ++ctx->count;
}

static void test_libudev_enumeration(void)
{
    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_discovery_manager_t *mgr = NULL;
    assert(edm_discovery_create(NULL, NULL, &cfg, &mgr) == EDM_OK);
    assert(mgr != NULL);

    scan_ctx_t ctx = { .count = 0 };
    edm_discovery_set_callback(mgr, on_device_found, &ctx);

    size_t enumerated = 0;
    assert(edm_discovery_enumerate_initial(mgr, &enumerated) == EDM_OK);
    assert(enumerated == ctx.count);

    edm_discovery_destroy(mgr);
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

    RUN_TEST(test_logger_multithreaded_and_json);
    RUN_TEST(test_config_validation_and_load);
    RUN_TEST(test_comm_fd_and_selective_epoll);
    RUN_TEST(test_libudev_enumeration);

    edm_logger_shutdown();
    printf("All %d Phase 1 tests passed.\n", g_tests_run);
    return 0;
}
