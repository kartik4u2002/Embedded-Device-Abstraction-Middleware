#include "abstraction/device_abstraction.h"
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
#include "persistence/db_manager.h"
#include "recovery/recovery_engine.h"
#include "registry/device_registry.h"
#include "../adapters/adapters.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define EDM_VERSION_STRING "0.1.0-phase7"

typedef struct {
    edm_device_registry_t *registry;
    edm_event_engine_t *events;
    edm_db_manager_t *db;
} daemon_event_ctx_t;

static void sync_device_to_db(edm_device_registry_t *reg, edm_db_manager_t *db, const char *device_id)
{
    if (!reg || !db || !device_id || device_id[0] == '\0') {
        return;
    }
    edm_device_record_t *dev = NULL;
    if (find_device(reg, device_id, &dev) != EDM_OK) {
        return;
    }
    edm_device_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    pthread_mutex_lock(&dev->lock);
    snprintf(snap.device_id, sizeof(snap.device_id), "%s", dev->device_id);
    snprintf(snap.name, sizeof(snap.name), "%s", dev->name);
    snap.type = dev->type;
    snap.iface = dev->iface;
    snprintf(snap.dev_path, sizeof(snap.dev_path), "%s", dev->dev_path);
    snprintf(snap.sysfs_path, sizeof(snap.sysfs_path), "%s", dev->sysfs_path);
    snprintf(snap.vendor, sizeof(snap.vendor), "%s", dev->vendor);
    snprintf(snap.model, sizeof(snap.model), "%s", dev->model);
    snap.capabilities = dev->capabilities;
    snap.state = dev->state;
    snap.available = dev->available;
    snap.health = dev->health;
    pthread_mutex_unlock(&dev->lock);
    edm_registry_release_device(reg, dev);

    (void)edm_db_upsert_device(db, &snap);
}

static void on_daemon_event(const edm_event_t *event, void *user_ctx)
{
    daemon_event_ctx_t *ctx = (daemon_event_ctx_t *)user_ctx;
    if (!event || !ctx) {
        return;
    }

    if (ctx->db) {
        if (event->device_id[0] != '\0') {
            sync_device_to_db(ctx->registry, ctx->db, event->device_id);
        }
        (void)edm_db_insert_event(ctx->db, event);
    }

    if (event->type == EDM_EVT_DEVICE_DISCOVERED ||
        event->type == EDM_EVT_DEVICE_RECONNECTED) {
        if (ctx->db && event->device_id[0] != '\0') {
            edm_device_policy_config_t saved;
            if (edm_db_load_device_config(ctx->db, event->device_id, &saved) == EDM_OK &&
                edm_config_validate_device_policy(&saved) == EDM_OK) {
                edm_device_record_t *dev = NULL;
                if (find_device(ctx->registry, event->device_id, &dev) == EDM_OK) {
                    pthread_mutex_lock(&dev->lock);
                    dev->policy = saved;
                    pthread_mutex_unlock(&dev->lock);
                    edm_registry_release_device(ctx->registry, dev);
                }
            }
        }
        (void)edm_lifecycle_activate_device(ctx->registry, ctx->events, event->device_id);
    }
}

static volatile sig_atomic_t g_shutdown_requested = 0;

static void handle_shutdown_signal(int signo)
{
    (void)signo;
    g_shutdown_requested = 1;
}

static edm_err_t install_signal_handlers(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_shutdown_signal;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGINT, &sa, NULL) < 0 || sigaction(SIGTERM, &sa, NULL) < 0) {
        return EDM_ERR_INTERNAL;
    }

    /* Ignore SIGPIPE so closed client/device descriptors return EPIPE instead of killing the daemon. */
    struct sigaction ign;
    memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    if (sigaction(SIGPIPE, &ign, NULL) < 0) {
        return EDM_ERR_INTERNAL;
    }

    return EDM_OK;
}

static edm_err_t daemonize_process(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        return EDM_ERR_INTERNAL;
    }
    if (pid > 0) {
        _exit(0);
    }

    if (setsid() < 0) {
        return EDM_ERR_INTERNAL;
    }

    /* Second fork ensures the daemon is not a session leader and cannot reacquire a controlling TTY. */
    pid = fork();
    if (pid < 0) {
        return EDM_ERR_INTERNAL;
    }
    if (pid > 0) {
        _exit(0);
    }

    umask(027);
    if (chdir("/") < 0) {
        return EDM_ERR_IO;
    }

    int null_fd = open("/dev/null", O_RDWR);
    if (null_fd >= 0) {
        dup2(null_fd, STDIN_FILENO);
        dup2(null_fd, STDOUT_FILENO);
        dup2(null_fd, STDERR_FILENO);
        if (null_fd > STDERR_FILENO) {
            close(null_fd);
        }
    }
    return EDM_OK;
}

static edm_log_level_t parse_log_level(const char *s, bool *ok)
{
    *ok = true;
    if (strcmp(s, "DEBUG") == 0) return EDM_LOG_DEBUG;
    if (strcmp(s, "INFO") == 0)  return EDM_LOG_INFO;
    if (strcmp(s, "WARN") == 0)  return EDM_LOG_WARN;
    if (strcmp(s, "ERROR") == 0) return EDM_LOG_ERROR;
    if (strcmp(s, "FATAL") == 0) return EDM_LOG_FATAL;
    *ok = false;
    return EDM_LOG_INFO;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [OPTIONS]\n"
            "  -c <path>   Load configuration file\n"
            "  -S <path>   Override Unix Domain Socket IPC path\n"
            "  -D <path>   Override SQLite database path\n"
            "  -d          Daemonize into background\n"
            "  -f          Run in foreground (default)\n"
            "  -s          Single-shot device discovery scan and exit\n"
            "  -l <level>  Log level (DEBUG, INFO, WARN, ERROR, FATAL)\n"
            "  -L <path>   Append structured logs to file\n"
            "  -J          Emit logs in JSON-lines format\n"
            "  -h          Show this help\n",
            prog);
}

int main(int argc, char *argv[])
{
    edm_daemon_config_t cfg;
    const char *config_path = NULL;
    const char *log_file_path = NULL;
    const char *cli_sock_path = NULL;
    const char *cli_db_path = NULL;
    bool daemonize = false;
    bool single_shot = false;
    bool json_logs = false;
    bool override_level = false;
    edm_log_level_t cli_level = EDM_LOG_INFO;
    int opt;

    edm_config_set_defaults(&cfg);

    while ((opt = getopt(argc, argv, "c:S:D:dfsl:L:Jh")) != -1) {
        switch (opt) {
        case 'c':
            config_path = optarg;
            break;
        case 'S':
            cli_sock_path = optarg;
            break;
        case 'D':
            cli_db_path = optarg;
            break;
        case 'd':
            daemonize = true;
            break;
        case 'f':
            daemonize = false;
            break;
        case 's':
            single_shot = true;
            break;
        case 'l': {
            bool ok = false;
            cli_level = parse_log_level(optarg, &ok);
            if (!ok) {
                fprintf(stderr, "Invalid log level: %s\n", optarg);
                return EXIT_FAILURE;
            }
            override_level = true;
            break;
        }
        case 'L':
            log_file_path = optarg;
            break;
        case 'J':
            json_logs = true;
            break;
        case 'h':
        default:
            print_usage(argv[0]);
            return (opt == 'h') ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }

    if (config_path) {
        edm_err_t cerr = edm_config_load_file(config_path, &cfg);
        if (cerr != EDM_OK) {
            fprintf(stderr, "Failed to load config '%s': %s\n",
                    config_path, edm_strerror(cerr));
            return EXIT_FAILURE;
        }
    }

    if (override_level) {
        cfg.log_level = cli_level;
    }
    if (cli_sock_path) {
        snprintf(cfg.ipc_socket_path, sizeof(cfg.ipc_socket_path), "%s", cli_sock_path);
    }
    if (cli_db_path) {
        snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", cli_db_path);
    }

    if (daemonize && !single_shot) {
        if (daemonize_process() != EDM_OK) {
            fprintf(stderr, "Failed to daemonize process\n");
            return EXIT_FAILURE;
        }
    }

    edm_logger_config_t log_cfg = {
        .min_level = cfg.log_level,
        .log_to_stderr = !daemonize,
        .json_format = json_logs,
        .log_file_path = log_file_path
    };

    if (edm_logger_init(&log_cfg) != EDM_OK) {
        fprintf(stderr, "Failed to initialize logger (file=%s)\n",
                log_file_path ? log_file_path : "none");
        return EXIT_FAILURE;
    }

    if (install_signal_handlers() != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, EDM_ERR_INTERNAL, "Failed to install signal handlers");
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    EDM_LOG_INFO("daemon", NULL, "Starting edm-daemon v%s (pid=%ld)",
                 EDM_VERSION_STRING, (long)getpid());

    edm_err_t err = edm_adapters_register_all();
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to register built-in device adapters");
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    edm_db_manager_t *db = NULL;
    err = edm_db_open(cfg.db_path, &db);
    if (err != EDM_OK) {
        EDM_LOG_WARN("daemon", NULL, err, "SQLite DB unavailable at %s; continuing without persistence", cfg.db_path);
        db = NULL;
    }

    edm_event_engine_t *events = NULL;
    err = edm_event_engine_create(cfg.event_queue_capacity, &events);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to initialize event engine");
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    edm_device_registry_t *registry = NULL;
    err = edm_registry_create(EDM_MAX_DEVICES, &registry);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to initialize device registry");
        edm_event_engine_destroy(events);
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    daemon_event_ctx_t evt_ctx = { .registry = registry, .events = events, .db = db };
    edm_event_engine_subscribe(events, on_daemon_event, &evt_ctx);
    err = edm_event_engine_start(events);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to start event worker");
        edm_registry_destroy(registry);
        edm_event_engine_destroy(events);
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    edm_recovery_engine_t *recovery = NULL;
    err = edm_recovery_create(registry, events, &recovery);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to initialize recovery engine");
        edm_event_engine_stop(events);
        edm_registry_destroy(registry);
        edm_event_engine_destroy(events);
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }
    edm_recovery_set_db(recovery, db);

    edm_fault_detector_t *faults = NULL;
    err = edm_fault_detector_create(registry, events, recovery, &faults);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to initialize fault detector");
        edm_recovery_destroy(recovery);
        edm_event_engine_stop(events);
        edm_registry_destroy(registry);
        edm_event_engine_destroy(events);
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    edm_health_monitor_t *monitor = NULL;
    err = edm_health_monitor_create(registry, events, faults, &monitor);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to initialize health monitor");
        edm_fault_detector_destroy(faults);
        edm_recovery_destroy(recovery);
        edm_event_engine_stop(events);
        edm_registry_destroy(registry);
        edm_event_engine_destroy(events);
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    edm_discovery_manager_t *discovery = NULL;
    err = edm_discovery_create(registry, events, &cfg, &discovery);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to initialize discovery manager");
        edm_health_monitor_destroy(monitor);
        edm_fault_detector_destroy(faults);
        edm_recovery_destroy(recovery);
        edm_event_engine_stop(events);
        edm_registry_destroy(registry);
        edm_event_engine_destroy(events);
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }

    edm_ipc_config_t ipc_cfg = {
        .socket_mode = cfg.ipc_socket_mode,
        .max_clients = 32,
        .max_frame_bytes = 262144
    };
    snprintf(ipc_cfg.socket_path, sizeof(ipc_cfg.socket_path), "%s", cfg.ipc_socket_path);

    edm_ipc_server_t *ipc = NULL;
    err = edm_ipc_server_create(&ipc_cfg, registry, events, monitor, recovery, &ipc);
    if (err != EDM_OK) {
        EDM_LOG_ERR("daemon", NULL, err, "Failed to initialize IPC server");
        edm_discovery_destroy(discovery);
        edm_health_monitor_destroy(monitor);
        edm_fault_detector_destroy(faults);
        edm_recovery_destroy(recovery);
        edm_event_engine_stop(events);
        edm_registry_destroy(registry);
        edm_event_engine_destroy(events);
        edm_db_close(db);
        edm_logger_shutdown();
        return EXIT_FAILURE;
    }
    edm_ipc_server_set_db(ipc, db);
    edm_ipc_server_set_faults(ipc, faults);

    size_t found_count = 0;
    err = edm_discovery_enumerate_initial(discovery, &found_count);
    if (err != EDM_OK) {
        EDM_LOG_WARN("daemon", NULL, err, "Initial device enumeration completed with errors");
    } else {
        EDM_LOG_INFO("daemon", NULL,
                     "Initial udev enumeration complete: %zu discovered, %zu in live registry",
                     found_count, edm_registry_count(registry));
    }

    if (single_shot) {
        (void)edm_event_engine_flush(events, 2000);
        edm_health_monitor_poll_once(monitor, true);
        edm_system_health_t sys;
        if (edm_health_get_system_status(monitor, &sys) == EDM_OK) {
            EDM_LOG_INFO("daemon", NULL,
                         "System health: total=%u active=%u error=%u disc=%u rss=%lluKB",
                         sys.total_devices, sys.active_devices,
                         sys.error_devices, sys.disconnected_devices,
                         (unsigned long long)sys.rss_memory_kb);
        }
    } else {
        if (edm_recovery_start(recovery) != EDM_OK ||
            edm_health_monitor_start(monitor) != EDM_OK ||
            edm_discovery_start_monitor(discovery) != EDM_OK ||
            edm_ipc_server_start(ipc) != EDM_OK) {
            EDM_LOG_ERR("daemon", NULL, EDM_ERR_INTERNAL, "Failed to start background workers");
            edm_ipc_server_stop(ipc);
            edm_discovery_stop_monitor(discovery);
            edm_health_monitor_stop(monitor);
            edm_recovery_stop(recovery);
            edm_event_engine_stop(events);
            edm_lifecycle_shutdown_all(registry);
            edm_ipc_server_destroy(ipc);
            edm_discovery_destroy(discovery);
            edm_health_monitor_destroy(monitor);
            edm_fault_detector_destroy(faults);
            edm_recovery_destroy(recovery);
            edm_registry_destroy(registry);
            edm_event_engine_destroy(events);
            edm_db_close(db);
            edm_logger_shutdown();
            return EXIT_FAILURE;
        }

        EDM_LOG_INFO("daemon", NULL, "Daemon running; send SIGINT or SIGTERM to shut down gracefully");
        while (!g_shutdown_requested) {
            pause();
        }
        EDM_LOG_INFO("daemon", NULL, "Shutdown signal received; cleaning up");
        edm_ipc_server_stop(ipc);
        edm_discovery_stop_monitor(discovery);
        edm_health_monitor_stop(monitor);
        edm_recovery_stop(recovery);
        (void)edm_event_engine_flush(events, 1000);
    }

    edm_event_engine_stop(events);
    edm_lifecycle_shutdown_all(registry);
    edm_ipc_server_destroy(ipc);
    edm_discovery_destroy(discovery);
    edm_health_monitor_destroy(monitor);
    edm_fault_detector_destroy(faults);
    edm_recovery_destroy(recovery);
    edm_registry_destroy(registry);
    edm_event_engine_destroy(events);
    edm_db_close(db);
    EDM_LOG_INFO("daemon", NULL, "edm-daemon exited cleanly");
    edm_logger_shutdown();

    return EXIT_SUCCESS;
}
