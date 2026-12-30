#include "abstraction/device_abstraction.h"
#include "adapters.h"
#include "common/edm_errors.h"
#include "common/edm_types.h"
#include "config/config_manager.h"
#include "logging/logger.h"
#include "registry/device_registry.h"

#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_tests_run = 0;

#define RUN_TEST(fn)                                      \
    do {                                                  \
        printf("[RUN ] %s\n", #fn);                       \
        fn();                                             \
        ++g_tests_run;                                    \
        printf("[PASS] %s\n", #fn);                       \
    } while (0)

static void write_text_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(content, fp);
    fclose(fp);
}

static void test_adapter_factory_and_capability_validation(void)
{
    edm_abstraction_clear_adapters();
    assert(edm_adapters_register_all() == EDM_OK);

    assert(edm_abstraction_find_adapter(EDM_DEV_TYPE_IIO) != NULL);
    assert(edm_abstraction_find_adapter(EDM_DEV_TYPE_V4L2) != NULL);
    assert(edm_abstraction_find_adapter(EDM_DEV_TYPE_TTY) != NULL);
    assert(edm_abstraction_find_adapter(EDM_DEV_TYPE_VIRTUAL_CHAR) != NULL);

    /* Reject inconsistent capability advertisement (EDM_CAP_WRITE without write_data) */
    static const edm_device_ops_t bad_ops = { .read_data = NULL, .write_data = NULL };
    static const edm_device_adapter_t bad_adapter = {
        .type = EDM_DEV_TYPE_IIO,
        .iface = EDM_IFACE_IIO_SYSFS,
        .name = "invalid",
        .supported_caps = EDM_CAP_WRITE,
        .ops = &bad_ops
    };
    assert(edm_abstraction_register_adapter(&bad_adapter) == EDM_ERR_INVALID_ARG);
}

static void test_iio_sysfs_adapter_lifecycle_and_read(void)
{
    const char *dir = "/tmp/edm_iio_test_dev0";
    mkdir(dir, 0755);

    char name_path[256], raw_path[256], scale_path[256], freq_path[256];
    snprintf(name_path, sizeof(name_path), "%s/name", dir);
    snprintf(raw_path, sizeof(raw_path), "%s/in_temp_raw", dir);
    snprintf(scale_path, sizeof(scale_path), "%s/in_temp_scale", dir);
    snprintf(freq_path, sizeof(freq_path), "%s/sampling_frequency", dir);

    write_text_file(name_path, "bmp280\n");
    write_text_file(raw_path, "23500\n");
    write_text_file(scale_path, "0.001\n");
    write_text_file(freq_path, "10\n");

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(8, &reg) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "iio-test0");
    snprintf(rec.name, sizeof(rec.name), "bmp280");
    rec.type = EDM_DEV_TYPE_IIO;
    snprintf(rec.sysfs_path, sizeof(rec.sysfs_path), "%s", dir);
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", dir);
    rec.policy = cfg.default_policy;
    assert(register_device(reg, &rec) == EDM_OK);

    edm_device_record_t *dev = NULL;
    assert(find_device(reg, "iio-test0", &dev) == EDM_OK);
    assert(edm_abstraction_bind_device(dev) == EDM_OK);

    /* Unsupported ops must return EDM_ERR_UNSUPPORTED cleanly */
    size_t written = 0;
    assert(edm_device_op_write(dev, "x", 1, &written) == EDM_ERR_UNSUPPORTED);
    assert(edm_device_op_reset(dev) == EDM_ERR_UNSUPPORTED);
    assert(!edm_abstraction_has_capability(dev, EDM_CAP_POLL_EPOLL));

    assert(edm_device_op_initialize(dev) == EDM_OK);
    assert(edm_device_op_open(dev) == EDM_OK);

    uint8_t raw_copy[64] = {0};
    edm_device_data_t data = { .data = raw_copy, .data_cap = sizeof(raw_copy) };
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(data.has_numeric_value);
    assert(fabs(data.numeric_value - 23.5) < 1e-6);

    /* Update sysfs value while fd remains open and verify lseek(0) refreshes reading */
    write_text_file(raw_path, "25250\n");
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(fabs(data.numeric_value - 25.25) < 1e-6);
    assert(dev->comm_success_count == 2);

    edm_adapter_config_t acfg;
    memset(&acfg, 0, sizeof(acfg));
    acfg.sample_rate_hz = 50;
    assert(edm_device_op_configure(dev, &acfg) == EDM_OK);

    edm_health_status_t st = EDM_HEALTH_UNKNOWN;
    assert(edm_device_op_get_status(dev, &st) == EDM_OK);
    assert(st == EDM_HEALTH_HEALTHY);

    assert(edm_device_op_close(dev) == EDM_OK);
    edm_registry_release_device(reg, dev);
    edm_registry_destroy(reg);

    unlink(name_path);
    unlink(raw_path);
    unlink(scale_path);
    unlink(freq_path);
    rmdir(dir);
}

static void test_tty_adapter_with_real_kernel_pty(void)
{
    int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    assert(master_fd >= 0);
    assert(grantpt(master_fd) == 0);
    assert(unlockpt(master_fd) == 0);

    const char *slave_name = ptsname(master_fd);
    assert(slave_name != NULL);

    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(8, &reg) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_device_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.device_id, sizeof(rec.device_id), "tty-pty0");
    snprintf(rec.name, sizeof(rec.name), "pty0");
    rec.type = EDM_DEV_TYPE_TTY;
    snprintf(rec.dev_path, sizeof(rec.dev_path), "%s", slave_name);
    rec.policy = cfg.default_policy;
    assert(register_device(reg, &rec) == EDM_OK);

    edm_device_record_t *dev = NULL;
    assert(find_device(reg, "tty-pty0", &dev) == EDM_OK);
    assert(edm_abstraction_bind_device(dev) == EDM_OK);
    assert(edm_abstraction_has_capability(dev, EDM_CAP_POLL_EPOLL));
    assert(edm_abstraction_has_capability(dev, EDM_CAP_WRITE));

    assert(edm_device_op_initialize(dev) == EDM_OK);
    assert(edm_device_op_open(dev) == EDM_OK);

    edm_adapter_config_t acfg;
    memset(&acfg, 0, sizeof(acfg));
    acfg.baud_rate = 115200;
    acfg.timeout_ms = 200;
    assert(edm_device_op_configure(dev, &acfg) == EDM_OK);

    /* Invalid baud rate must return EDM_ERR_CONFIG */
    acfg.baud_rate = 12345;
    assert(edm_device_op_configure(dev, &acfg) == EDM_ERR_CONFIG);

    /* Write via TTY adapter and read from kernel PTY master */
    const char *tx = "CMD:PING";
    size_t written = 0;
    assert(edm_device_op_write(dev, tx, strlen(tx), &written) == EDM_OK);
    assert(written == strlen(tx));

    char master_rx[32] = {0};
    ssize_t mn = read(master_fd, master_rx, sizeof(master_rx) - 1);
    assert(mn == (ssize_t)strlen(tx));
    assert(strcmp(master_rx, tx) == 0);

    /* Write from PTY master and read via epoll-driven TTY adapter */
    const char *reply = "RSP:OK";
    assert(write(master_fd, reply, strlen(reply)) == (ssize_t)strlen(reply));

    uint8_t rx_buf[32] = {0};
    edm_device_data_t data = { .data = rx_buf, .data_cap = sizeof(rx_buf) - 1 };
    assert(edm_device_op_read(dev, &data) == EDM_OK);
    assert(data.data_len == strlen(reply));
    assert(strcmp((char *)rx_buf, reply) == 0);

    edm_health_status_t st = EDM_HEALTH_UNKNOWN;
    assert(edm_device_op_get_status(dev, &st) == EDM_OK);
    assert(st == EDM_HEALTH_HEALTHY);
    assert(edm_device_op_reset(dev) == EDM_OK);
    assert(edm_device_op_close(dev) == EDM_OK);

    edm_registry_release_device(reg, dev);
    edm_registry_destroy(reg);
    close(master_fd);
}

static void test_v4l2_and_virtual_chardev_contracts(void)
{
    edm_device_registry_t *reg = NULL;
    assert(edm_registry_create(8, &reg) == EDM_OK);

    edm_daemon_config_t cfg;
    edm_config_set_defaults(&cfg);

    edm_device_record_t v4l2_rec;
    memset(&v4l2_rec, 0, sizeof(v4l2_rec));
    snprintf(v4l2_rec.device_id, sizeof(v4l2_rec.device_id), "video-test99");
    snprintf(v4l2_rec.name, sizeof(v4l2_rec.name), "video99");
    v4l2_rec.type = EDM_DEV_TYPE_V4L2;
    snprintf(v4l2_rec.dev_path, sizeof(v4l2_rec.dev_path), "/dev/nonexistent_video99");
    v4l2_rec.policy = cfg.default_policy;
    assert(register_device(reg, &v4l2_rec) == EDM_OK);

    edm_device_record_t *v4l2_dev = NULL;
    assert(find_device(reg, "video-test99", &v4l2_dev) == EDM_OK);
    assert(edm_abstraction_bind_device(v4l2_dev) == EDM_OK);
    assert(edm_device_op_initialize(v4l2_dev) == EDM_OK);
    assert(edm_device_op_open(v4l2_dev) == EDM_ERR_NOT_FOUND);
    size_t w = 0;
    assert(edm_device_op_write(v4l2_dev, "x", 1, &w) == EDM_ERR_UNSUPPORTED);
    edm_registry_release_device(reg, v4l2_dev);

    edm_device_record_t vdev_rec;
    memset(&vdev_rec, 0, sizeof(vdev_rec));
    snprintf(vdev_rec.device_id, sizeof(vdev_rec.device_id), "vchar-test0");
    snprintf(vdev_rec.name, sizeof(vdev_rec.name), "embedded_virtual_device");
    vdev_rec.type = EDM_DEV_TYPE_VIRTUAL_CHAR;
    snprintf(vdev_rec.dev_path, sizeof(vdev_rec.dev_path), "/dev/nonexistent_embedded_vdev");
    vdev_rec.policy = cfg.default_policy;
    assert(register_device(reg, &vdev_rec) == EDM_OK);

    edm_device_record_t *vdev = NULL;
    assert(find_device(reg, "vchar-test0", &vdev) == EDM_OK);
    assert(edm_abstraction_bind_device(vdev) == EDM_OK);
    assert(edm_abstraction_has_capability(vdev, EDM_CAP_IOCTL));
    assert(edm_abstraction_has_capability(vdev, EDM_CAP_RESET));
    assert(edm_device_op_initialize(vdev) == EDM_OK);
    assert(edm_device_op_open(vdev) == EDM_ERR_NOT_FOUND);
    edm_registry_release_device(reg, vdev);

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

    RUN_TEST(test_adapter_factory_and_capability_validation);
    RUN_TEST(test_iio_sysfs_adapter_lifecycle_and_read);
    RUN_TEST(test_tty_adapter_with_real_kernel_pty);
    RUN_TEST(test_v4l2_and_virtual_chardev_contracts);

    edm_abstraction_clear_adapters();
    edm_logger_shutdown();
    printf("All %d Phase 3 tests passed.\n", g_tests_run);
    return 0;
}
