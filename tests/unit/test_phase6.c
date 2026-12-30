#include "abstraction/device_abstraction.h"
#include "adapters.h"
#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "events/event_engine.h"
#include "fault_detection/fault_detector.h"
#include "lifecycle/lifecycle_manager.h"
#include "logging/logger.h"
#include "recovery/recovery_engine.h"
#include "registry/device_registry.h"
#include "../kernel/virtual_device/virtual_device_ioctl.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_tests_run = 0;

#define RUN_TEST(fn)                                      \
    do {                                                  \
        printf("[RUN ] %s\n", #fn);                       \
        fn();                                             \
        ++g_tests_run;                                    \
        printf("[PASS] %s\n", #fn);                       \
    } while (0)

static void test_virtual_chardev_ioctl_abi_constants(void)
{
    /* Verify IOCTL numbers encode expected direction and payload sizes. */
    assert(_IOC_TYPE(EDM_VDEV_IOC_GET_STATUS) == EDM_VDEV_IOC_MAGIC);
    assert(_IOC_SIZE(EDM_VDEV_IOC_GET_STATUS) == sizeof(struct edm_vdev_status));
    assert(_IOC_SIZE(EDM_VDEV_IOC_SET_CONFIG) == sizeof(struct edm_vdev_config));
    assert(_IOC_SIZE(EDM_VDEV_IOC_INJECT_FAULT) == sizeof(struct edm_vdev_fault_cfg));
    assert(_IOC_DIR(EDM_VDEV_IOC_RESET) == _IOC_NONE);
}

static void test_pty_simulator_with_middleware_and_fault_recovery(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    /* Spawn build/edm-vdev-sim --pty-sim 5 and capture its dynamic /dev/pts/N path */
    int pipefd[2];
    assert(pipe(pipefd) == 0);

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        execl("./build/edm-vdev-sim", "edm-vdev-sim", "--pty-sim", "6", (char *)NULL);
        _exit(127);
    }

    close(pipefd[1]);
    char line[256] = {0};
    ssize_t n = read(pipefd[0], line, sizeof(line) - 1);
    close(pipefd[0]);
    assert(n > 0);

    char *pts = strstr(line, "/dev/pts/");
    assert(pts != NULL);
    char *end = strchr(pts, ' ');
    if (end) {
        *end = '\0';
    }

    edm_event_engine_t *events = NULL;
    assert(edm_event_engine_create(64, &events) == EDM_OK);
    assert(edm_event_engine_start(events) == EDM_OK);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(16, &reg) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "tty-pty-sim");
    snprintf(rec.name, sizeof(rec.name), "vdev-pty-sim");
    rec.type = EDM_DEV_TYPE_TTY;
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", pts);
    rec.state = EDM_STATE_DISCOVERED;
    rec.available = true;
    rec.policy = cfg.default_policy;
    assert(register_device(reg, &rec) == EDM_OK);

    edm_device_record_t *dev = NULL;
    assert(find_device(reg, "tty-pty-sim", &dev) == EDM_OK);
    assert(edm_abstraction_bind_device(dev) == EDM_OK);
    edm_registry_release_device(reg, dev);

    assert(edm_lifecycle_activate_device(reg, events, "tty-pty-sim") == EDM_OK);
    assert(find_device(reg, "tty-pty-sim", &dev) == EDM_OK);

    /* 1. Normal SET + READ */
    size_t w = 0;
    uint8_t rx[64] = {0};
    edm_device_data_t data = { .data = rx, .data_cap = sizeof(rx) - 1 };

    assert(edm_device_op_write(dev, "SET:3150\n", 9, &w) == EDM_OK);
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(strstr((char *)rx, "OK:BASE=3150") != NULL);

    memset(rx, 0, sizeof(rx));
    data.data_len = 0;
    assert(edm_device_op_write(dev, "READ\n", 5, &w) == EDM_OK);
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(strstr((char *)rx, "3150") != NULL);

    /* 2. Inject FAULT -> observe ERR:EIO -> RESET -> recover normal reading */
    memset(rx, 0, sizeof(rx));
    assert(edm_device_op_write(dev, "FAULT\n", 6, &w) == EDM_OK);
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(strstr((char *)rx, "ERR:FAULT_INJECTED") != NULL);

    memset(rx, 0, sizeof(rx));
    assert(edm_device_op_write(dev, "READ\n", 5, &w) == EDM_OK);
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(strstr((char *)rx, "ERR:EIO") != NULL);

    memset(rx, 0, sizeof(rx));
    assert(edm_device_op_write(dev, "RESET\n", 6, &w) == EDM_OK);
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(strstr((char *)rx, "OK:RESET") != NULL);

    /* Request simulator exit cleanly after draining OK:RESET */
    assert(edm_device_op_write(dev, "QUIT\n", 5, &w) == EDM_OK);

    edm_registry_release_device(reg, dev);
    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(reg);
    edm_registry_destroy(reg);
    edm_event_engine_destroy(events);

    int status = 0;
    waitpid(pid, &status, 0);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void test_virtual_chardev_adapter_against_dev_null_or_live_node(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(8, &reg) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    const char *target_path = (access("/dev/embedded_virtual_device", R_OK | W_OK) == 0)
                                  ? "/dev/embedded_virtual_device"
                                  : "/dev/null";

    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "vdev-node0");
    snprintf(rec.name, sizeof(rec.name), "embedded_virtual_device");
    rec.type = EDM_DEV_TYPE_VIRTUAL_CHAR;
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", target_path);
    rec.policy = cfg.default_policy;
    assert(register_device(reg, &rec) == EDM_OK);

    edm_device_record_t *dev = NULL;
    assert(find_device(reg, "vdev-node0", &dev) == EDM_OK);
    assert(edm_abstraction_bind_device(dev) == EDM_OK);
    assert(edm_device_op_initialize(dev) == EDM_OK);
    assert(edm_device_op_open(dev) == EDM_OK);

    size_t w = 0;
    assert(edm_device_op_write(dev, "2750", 4, &w) == EDM_OK);
    assert(w == 4);

    if (strcmp(target_path, "/dev/embedded_virtual_device") == 0) {
        edm_health_status_t st = EDM_HEALTH_UNKNOWN;
        assert(edm_device_op_get_status(dev, &st) == EDM_OK);
        assert(st == EDM_HEALTH_HEALTHY);
        assert(edm_device_op_reset(dev) == EDM_OK);
    } else {
        /* /dev/null does not implement EDM_VDEV_IOC_GET_STATUS -> cleanly returns EDM_ERR_UNSUPPORTED */
        edm_health_status_t st = EDM_HEALTH_UNKNOWN;
        assert(edm_device_op_get_status(dev, &st) == EDM_ERR_UNSUPPORTED);
    }

    assert(edm_device_op_close(dev) == EDM_OK);
    edm_registry_release_device(reg, dev);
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

    RUN_TEST(test_virtual_chardev_ioctl_abi_constants);
    RUN_TEST(test_pty_simulator_with_middleware_and_fault_recovery);
    RUN_TEST(test_virtual_chardev_adapter_against_dev_null_or_live_node);

    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    printf("All %d Phase 6 tests passed.\n", g_tests_run);
    return 0;
}
