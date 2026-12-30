#include "../kernel/virtual_device/virtual_device_ioctl.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static const char *fault_mode_name(uint32_t mode)
{
    switch (mode) {
    case EDM_VDEV_FAULT_NONE:      return "NONE";
    case EDM_VDEV_FAULT_READ_EIO:  return "READ_EIO";
    case EDM_VDEV_FAULT_WRITE_EIO: return "WRITE_EIO";
    case EDM_VDEV_FAULT_TIMEOUT:   return "TIMEOUT";
    case EDM_VDEV_FAULT_OFFLINE:   return "OFFLINE";
    default:                       return "UNKNOWN";
    }
}

static bool parse_fault_mode(const char *arg, uint32_t *out_mode)
{
    if (strcmp(arg, "none") == 0)       { *out_mode = EDM_VDEV_FAULT_NONE; return true; }
    if (strcmp(arg, "read-eio") == 0)   { *out_mode = EDM_VDEV_FAULT_READ_EIO; return true; }
    if (strcmp(arg, "write-eio") == 0)  { *out_mode = EDM_VDEV_FAULT_WRITE_EIO; return true; }
    if (strcmp(arg, "timeout") == 0)    { *out_mode = EDM_VDEV_FAULT_TIMEOUT; return true; }
    if (strcmp(arg, "offline") == 0)    { *out_mode = EDM_VDEV_FAULT_OFFLINE; return true; }
    return false;
}

static int cmd_status(int fd)
{
    struct edm_vdev_status st;
    memset(&st, 0, sizeof(st));
    if (ioctl(fd, EDM_VDEV_IOC_GET_STATUS, &st) < 0) {
        perror("ioctl(EDM_VDEV_IOC_GET_STATUS)");
        return 1;
    }
    printf("online=%u fault=%s last_reading=%d rate=%uHz reads=%llu writes=%llu errors=%llu\n",
           st.online, fault_mode_name(st.fault_mode), st.last_reading, st.sample_rate_hz,
           (unsigned long long)st.read_count,
           (unsigned long long)st.write_count,
           (unsigned long long)st.error_count);
    return 0;
}

static int cmd_read(int fd, int count)
{
    for (int i = 0; i < count; ++i) {
        char buf[128] = {0};
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n < 0) {
            fprintf(stderr, "read[%d] failed: errno=%d (%s)\n", i, errno, strerror(errno));
            return 1;
        }
        buf[n] = '\0';
        printf("sample[%d]: %s", i, buf);
        if (n > 0 && buf[n - 1] != '\n') {
            putchar('\n');
        }
    }
    return 0;
}

static int cmd_write(int fd, const char *payload)
{
    size_t len = strlen(payload);
    ssize_t n = write(fd, payload, len);
    if (n < 0) {
        fprintf(stderr, "write failed: errno=%d (%s)\n", errno, strerror(errno));
        return 1;
    }
    printf("wrote %zd byte(s): %s\n", n, payload);
    return 0;
}

static int cmd_config(int fd, uint32_t rate_hz, int32_t base_val, uint32_t noise)
{
    struct edm_vdev_config cfg = {
        .sample_rate_hz = rate_hz,
        .base_value = base_val,
        .noise_amplitude = noise
    };
    if (ioctl(fd, EDM_VDEV_IOC_SET_CONFIG, &cfg) < 0) {
        perror("ioctl(EDM_VDEV_IOC_SET_CONFIG)");
        return 1;
    }
    printf("configured rate=%uHz base=%d noise=%u\n", rate_hz, base_val, noise);
    return 0;
}

static int cmd_inject(int fd, uint32_t mode, uint32_t delay_ms)
{
    struct edm_vdev_fault_cfg fcfg = {
        .fault_mode = mode,
        .inject_delay_ms = delay_ms
    };
    if (ioctl(fd, EDM_VDEV_IOC_INJECT_FAULT, &fcfg) < 0) {
        perror("ioctl(EDM_VDEV_IOC_INJECT_FAULT)");
        return 1;
    }
    printf("fault mode set to %s (delay=%ums)\n", fault_mode_name(mode), delay_ms);
    return 0;
}

static int cmd_reset(int fd)
{
    if (ioctl(fd, EDM_VDEV_IOC_RESET) < 0) {
        perror("ioctl(EDM_VDEV_IOC_RESET)");
        return 1;
    }
    printf("virtual device reset\n");
    return 0;
}

static int run_demo_sequence(int fd)
{
    printf("=== 1. Initial status & normal read ===\n");
    if (cmd_status(fd) != 0 || cmd_read(fd, 2) != 0) return 1;

    printf("=== 2. Update config (rate=20Hz, base=3200, noise=10) & write ===\n");
    if (cmd_config(fd, 20, 3200, 10) != 0 || cmd_read(fd, 1) != 0) return 1;
    if (cmd_write(fd, "4100") != 0 || cmd_read(fd, 1) != 0) return 1;

    printf("=== 3. Inject READ_EIO & verify error ===\n");
    if (cmd_inject(fd, EDM_VDEV_FAULT_READ_EIO, 0) != 0) return 1;
    (void)cmd_read(fd, 1);

    printf("=== 4. Inject OFFLINE & check status ===\n");
    if (cmd_inject(fd, EDM_VDEV_FAULT_OFFLINE, 0) != 0) return 1;
    if (cmd_status(fd) != 0) return 1;

    printf("=== 5. Reset device & verify recovery ===\n");
    if (cmd_reset(fd) != 0 || cmd_status(fd) != 0 || cmd_read(fd, 1) != 0) return 1;
    return 0;
}

/* User-space PTY virtual sensor mode for testing serial/TTY middleware without a kernel module. */
static int run_pty_simulator(int max_requests)
{
    int master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    if (master_fd < 0 || grantpt(master_fd) != 0 || unlockpt(master_fd) != 0) {
        perror("posix_openpt");
        if (master_fd >= 0) close(master_fd);
        return 1;
    }

    const char *slave_path = ptsname(master_fd);
    if (!slave_path) {
        perror("ptsname");
        close(master_fd);
        return 1;
    }

    printf("PTY virtual sensor active at %s (press Ctrl+C to stop)\n", slave_path);
    fflush(stdout);

    int32_t base_val = 2500;
    bool fault_eio = false;
    int handled = 0;

    while (max_requests <= 0 || handled < max_requests) {
        struct pollfd pfd = { .fd = master_fd, .events = POLLIN };
        int rc = poll(&pfd, 1, 500);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) {
            continue;
        }

        char rx[128] = {0};
        ssize_t n = read(master_fd, rx, sizeof(rx) - 1);
        if (n <= 0) {
            break;
        }
        rx[n] = '\0';
        ++handled;

        char tx[128];
        if (strncmp(rx, "QUIT", 4) == 0) {
            break;
        } else if (strncmp(rx, "RESET", 5) == 0) {
            fault_eio = false;
            base_val = 2500;
            snprintf(tx, sizeof(tx), "OK:RESET\n");
        } else if (strncmp(rx, "FAULT", 5) == 0) {
            fault_eio = true;
            snprintf(tx, sizeof(tx), "ERR:FAULT_INJECTED\n");
        } else if (strncmp(rx, "SET:", 4) == 0) {
            base_val = (int32_t)strtol(rx + 4, NULL, 10);
            snprintf(tx, sizeof(tx), "OK:BASE=%d\n", base_val);
        } else if (fault_eio) {
            snprintf(tx, sizeof(tx), "ERR:EIO\n");
        } else {
            snprintf(tx, sizeof(tx), "%d\n", base_val);
        }
        ssize_t unused = write(master_fd, tx, strlen(tx));
        (void)unused;
    }

    close(master_fd);
    return 0;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage:\n"
            "  %s --device <path> <command> [args...]\n"
            "     status\n"
            "     read [count]\n"
            "     write <payload>\n"
            "     config <rate_hz> <base_val> <noise>\n"
            "     inject <none|read-eio|write-eio|timeout|offline> [delay_ms]\n"
            "     reset\n"
            "     demo-sequence\n"
            "  %s --pty-sim [max_requests]\n",
            prog, prog);
}

int main(int argc, char *argv[])
{
    if (argc < 2) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    if (strcmp(argv[1], "--pty-sim") == 0) {
        int max_req = (argc >= 3) ? atoi(argv[2]) : 0;
        return run_pty_simulator(max_req) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    const char *dev_path = "/dev/embedded_virtual_device";
    int cmd_idx = 1;
    if (strcmp(argv[1], "--device") == 0) {
        if (argc < 4) {
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
        dev_path = argv[2];
        cmd_idx = 3;
    }

    const char *cmd = argv[cmd_idx];
    int fd = open(dev_path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "Failed to open %s: %s\n", dev_path, strerror(errno));
        return EXIT_FAILURE;
    }

    int rc = 1;
    if (strcmp(cmd, "status") == 0) {
        rc = cmd_status(fd);
    } else if (strcmp(cmd, "read") == 0) {
        int count = (cmd_idx + 1 < argc) ? atoi(argv[cmd_idx + 1]) : 1;
        rc = cmd_read(fd, (count > 0) ? count : 1);
    } else if (strcmp(cmd, "write") == 0 && cmd_idx + 1 < argc) {
        rc = cmd_write(fd, argv[cmd_idx + 1]);
    } else if (strcmp(cmd, "config") == 0 && cmd_idx + 3 < argc) {
        rc = cmd_config(fd,
                        (uint32_t)strtoul(argv[cmd_idx + 1], NULL, 10),
                        (int32_t)strtol(argv[cmd_idx + 2], NULL, 10),
                        (uint32_t)strtoul(argv[cmd_idx + 3], NULL, 10));
    } else if (strcmp(cmd, "inject") == 0 && cmd_idx + 1 < argc) {
        uint32_t mode = 0;
        if (!parse_fault_mode(argv[cmd_idx + 1], &mode)) {
            fprintf(stderr, "Invalid fault mode: %s\n", argv[cmd_idx + 1]);
        } else {
            uint32_t delay = (cmd_idx + 2 < argc)
                                 ? (uint32_t)strtoul(argv[cmd_idx + 2], NULL, 10)
                                 : 0;
            rc = cmd_inject(fd, mode, delay);
        }
    } else if (strcmp(cmd, "reset") == 0) {
        rc = cmd_reset(fd);
    } else if (strcmp(cmd, "demo-sequence") == 0) {
        rc = run_demo_sequence(fd);
    } else {
        print_usage(argv[0]);
    }

    close(fd);
    return (rc == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
