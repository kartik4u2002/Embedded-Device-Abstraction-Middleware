#include "discovery_manager.h"
#include "../lifecycle/lifecycle_manager.h"
#include "../logging/logger.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libudev.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

struct edm_discovery_manager {
    struct udev *udev;
    struct udev_monitor *monitor;
    int epoll_fd;
    int stop_efd;
    pthread_t monitor_thread;
    bool monitoring;
    pthread_mutex_t state_lock;

    edm_device_registry_t *registry;
    edm_event_engine_t *events;
    edm_daemon_config_t config;
    edm_discovery_callback_fn callback;
    void *callback_ctx;
};

static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, dst_sz, "%s", src);
}

static void sanitize_id_component(char *s)
{
    for (; *s != '\0'; ++s) {
        unsigned char c = (unsigned char)*s;
        if (!isalnum(c) && c != '_' && c != '-') {
            *s = '_';
        }
    }
}

static bool is_supported_tty(struct udev_device *dev,
                             const char *syspath,
                             const char *sysname,
                             bool is_remove)
{
    if (!syspath || !sysname) {
        return false;
    }
    /* Skip virtual console nodes (/devices/virtual/tty/tty0..63, ptmx, console). */
    if (strstr(syspath, "/devices/virtual/tty/") != NULL) {
        return false;
    }
    /* Require a /dev node on add; during remove udev may have already cleared devnode. */
    if (!is_remove && !udev_device_get_devnode(dev)) {
        return false;
    }
    return true;
}

static bool is_virtual_chardev_match(const char *subsystem, const char *devnode, const char *sysname)
{
    if (!subsystem) {
        return false;
    }
    if (strcmp(subsystem, "embedded_virtual") == 0) {
        return true;
    }
    if (strcmp(subsystem, "misc") == 0) {
        if (sysname && strncmp(sysname, "embedded_virtual", 16) == 0) {
            return true;
        }
        if (devnode && strstr(devnode, "embedded_virtual") != NULL) {
            return true;
        }
    }
    return false;
}

static bool classify_udev_device(const edm_daemon_config_t *cfg,
                                 struct udev_device *dev,
                                 bool is_remove,
                                 edm_discovery_info_t *out_info)
{
    const char *subsystem = udev_device_get_subsystem(dev);
    const char *syspath = udev_device_get_syspath(dev);
    const char *sysname = udev_device_get_sysname(dev);
    const char *devnode = udev_device_get_devnode(dev);

    if (!subsystem || !syspath || !sysname) {
        return false;
    }

    memset(out_info, 0, sizeof(*out_info));

    if (strcmp(subsystem, "iio") == 0) {
        if (!cfg->enable_iio) {
            return false;
        }
        out_info->type = EDM_DEV_TYPE_IIO;
        out_info->iface = EDM_IFACE_IIO_SYSFS;
    } else if (strcmp(subsystem, "video4linux") == 0) {
        if (!cfg->enable_v4l2 || (!is_remove && !devnode)) {
            return false;
        }
        out_info->type = EDM_DEV_TYPE_V4L2;
        out_info->iface = EDM_IFACE_V4L2_IOCTL;
    } else if (strcmp(subsystem, "tty") == 0) {
        if (!cfg->enable_tty || !is_supported_tty(dev, syspath, sysname, is_remove)) {
            return false;
        }
        out_info->type = EDM_DEV_TYPE_TTY;
        out_info->iface = EDM_IFACE_TTY_TERMIOS;
    } else if (is_virtual_chardev_match(subsystem, devnode, sysname)) {
        if (!cfg->enable_virtual_char || (!is_remove && !devnode)) {
            return false;
        }
        out_info->type = EDM_DEV_TYPE_VIRTUAL_CHAR;
        out_info->iface = EDM_IFACE_CHARDEV;
    } else {
        return false;
    }

    snprintf(out_info->device_id, sizeof(out_info->device_id),
             "%.16s-%.44s", subsystem, sysname);
    sanitize_id_component(out_info->device_id);

    copy_str(out_info->subsystem, sizeof(out_info->subsystem), subsystem);
    copy_str(out_info->sysfs_path, sizeof(out_info->sysfs_path), syspath);
    copy_str(out_info->dev_path, sizeof(out_info->dev_path), devnode ? devnode : syspath);

    const char *iio_name = is_remove ? NULL : udev_device_get_sysattr_value(dev, "name");
    copy_str(out_info->name, sizeof(out_info->name),
             (iio_name && iio_name[0] != '\0') ? iio_name : sysname);

    const char *vendor = udev_device_get_property_value(dev, "ID_VENDOR_FROM_DATABASE");
    if (!vendor) {
        vendor = udev_device_get_property_value(dev, "ID_VENDOR");
    }
    if (!vendor && !is_remove) {
        struct udev_device *parent = udev_device_get_parent(dev);
        if (parent) {
            vendor = udev_device_get_sysattr_value(parent, "manufacturer");
        }
    }
    copy_str(out_info->vendor, sizeof(out_info->vendor), vendor ? vendor : "unknown");

    const char *model = udev_device_get_property_value(dev, "ID_MODEL_FROM_DATABASE");
    if (!model) {
        model = udev_device_get_property_value(dev, "ID_MODEL");
    }
    if (!model) {
        model = iio_name ? iio_name : udev_device_get_property_value(dev, "ID_V4L_PRODUCT");
    }
    copy_str(out_info->model, sizeof(out_info->model), model ? model : sysname);

    return true;
}

static void emit_discovery_event(edm_event_engine_t *events,
                                 edm_event_type_t type,
                                 edm_event_severity_t sev,
                                 const edm_discovery_info_t *info,
                                 const char *msg)
{
    if (!events || !info) {
        return;
    }
    edm_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = type;
    evt.severity = sev;
    evt.timestamp = edm_timestamp_now();
    snprintf(evt.device_id, sizeof(evt.device_id), "%s", info->device_id);
    snprintf(evt.message, sizeof(evt.message), "%s", msg ? msg : "");
    edm_event_engine_publish(events, &evt);
}

edm_err_t edm_discovery_handle_event(edm_discovery_manager_t *mgr,
                                     const edm_discovery_info_t *info,
                                     bool added)
{
    if (!mgr || !info || info->device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    edm_err_t err = EDM_OK;

    if (mgr->registry) {
        if (added) {
            edm_device_record_t rec;
            memset(&rec, 0, sizeof(rec));
            copy_str(rec.device_id, sizeof(rec.device_id), info->device_id);
            copy_str(rec.name, sizeof(rec.name), info->name);
            rec.type = info->type;
            rec.iface = info->iface;
            copy_str(rec.dev_path, sizeof(rec.dev_path), info->dev_path);
            copy_str(rec.sysfs_path, sizeof(rec.sysfs_path), info->sysfs_path);
            copy_str(rec.vendor, sizeof(rec.vendor), info->vendor);
            copy_str(rec.model, sizeof(rec.model), info->model);
            rec.state = EDM_STATE_DISCOVERED;
            rec.available = true;
            rec.health = EDM_HEALTH_UNKNOWN;
            rec.policy = mgr->config.default_policy;

            const edm_device_adapter_t *adapter = edm_abstraction_find_adapter(rec.type);
            if (adapter) {
                rec.adapter = adapter;
                rec.iface = adapter->iface;
                rec.capabilities = adapter->supported_caps;
            }

            err = register_device(mgr->registry, &rec);
            if (err == EDM_OK) {
                emit_discovery_event(mgr->events, EDM_EVT_DEVICE_DISCOVERED,
                                     EDM_SEV_INFO, info, info->dev_path);
                emit_discovery_event(mgr->events, EDM_EVT_DEVICE_REGISTERED,
                                     EDM_SEV_INFO, info, info->name);
            } else if (err == EDM_ERR_ALREADY_EXISTS) {
                err = edm_registry_reconnect_if_disconnected(mgr->registry, &rec);
                if (err == EDM_OK) {
                    emit_discovery_event(mgr->events, EDM_EVT_DEVICE_RECONNECTED,
                                         EDM_SEV_INFO, info, info->dev_path);
                } else if (err == EDM_ERR_ALREADY_EXISTS) {
                    /* Duplicate udev event for an already active device: ignore safely. */
                    EDM_LOG(EDM_LOG_DEBUG, "discovery", info->device_id, EDM_OK,
                            "Ignoring duplicate discovery event");
                    return EDM_OK;
                }
            }
        } else {
            edm_device_record_t *dev = NULL;
            if (find_device(mgr->registry, info->device_id, &dev) == EDM_OK) {
                (void)edm_device_op_close(dev);
                edm_registry_release_device(mgr->registry, dev);
            }

            err = edm_lifecycle_transition(mgr->registry, mgr->events,
                                           info->device_id,
                                           EDM_STATE_DISCONNECTED,
                                           "udev remove");
            if (err == EDM_OK) {
                EDM_LOG_WARN("discovery", info->device_id, EDM_ERR_DISCONNECTED,
                             "Device removed/disconnected path=%s", info->dev_path);
            } else if (err == EDM_ERR_NOT_FOUND) {
                return EDM_OK;
            }
        }
    }

    if (err == EDM_OK && mgr->callback) {
        mgr->callback(info, added, mgr->callback_ctx);
    }

    return err;
}

edm_err_t edm_discovery_create(edm_device_registry_t *registry,
                               edm_event_engine_t *events,
                               const edm_daemon_config_t *config,
                               edm_discovery_manager_t **out_mgr)
{
    if (!config || !out_mgr) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_discovery_manager_t *mgr = calloc(1, sizeof(*mgr));
    if (!mgr) {
        return EDM_ERR_NO_MEM;
    }

    mgr->epoll_fd = -1;
    mgr->stop_efd = -1;
    if (pthread_mutex_init(&mgr->state_lock, NULL) != 0) {
        free(mgr);
        return EDM_ERR_INTERNAL;
    }

    mgr->udev = udev_new();
    if (!mgr->udev) {
        pthread_mutex_destroy(&mgr->state_lock);
        free(mgr);
        return EDM_ERR_INTERNAL;
    }

    mgr->registry = registry;
    mgr->events = events;
    mgr->config = *config;

    *out_mgr = mgr;
    return EDM_OK;
}

void edm_discovery_destroy(edm_discovery_manager_t *mgr)
{
    if (!mgr) {
        return;
    }

    edm_discovery_stop_monitor(mgr);

    if (mgr->udev) {
        udev_unref(mgr->udev);
        mgr->udev = NULL;
    }
    pthread_mutex_destroy(&mgr->state_lock);
    free(mgr);
}

void edm_discovery_set_callback(edm_discovery_manager_t *mgr,
                                edm_discovery_callback_fn cb,
                                void *user_ctx)
{
    if (!mgr) {
        return;
    }
    mgr->callback = cb;
    mgr->callback_ctx = user_ctx;
}

edm_err_t edm_discovery_enumerate_initial(edm_discovery_manager_t *mgr,
                                          size_t *out_count)
{
    struct udev_enumerate *enumerate;
    struct udev_list_entry *devices;
    struct udev_list_entry *entry;
    size_t matched = 0;

    if (out_count) {
        *out_count = 0;
    }
    if (!mgr || !mgr->udev) {
        return EDM_ERR_INVALID_ARG;
    }

    enumerate = udev_enumerate_new(mgr->udev);
    if (!enumerate) {
        return EDM_ERR_NO_MEM;
    }

    if (mgr->config.enable_iio) {
        udev_enumerate_add_match_subsystem(enumerate, "iio");
    }
    if (mgr->config.enable_v4l2) {
        udev_enumerate_add_match_subsystem(enumerate, "video4linux");
    }
    if (mgr->config.enable_tty) {
        udev_enumerate_add_match_subsystem(enumerate, "tty");
    }
    if (mgr->config.enable_virtual_char) {
        udev_enumerate_add_match_subsystem(enumerate, "misc");
        udev_enumerate_add_match_subsystem(enumerate, "embedded_virtual");
    }

    if (udev_enumerate_scan_devices(enumerate) < 0) {
        udev_enumerate_unref(enumerate);
        return EDM_ERR_IO;
    }

    devices = udev_enumerate_get_list_entry(enumerate);
    udev_list_entry_foreach(entry, devices) {
        const char *syspath = udev_list_entry_get_name(entry);
        if (!syspath) {
            continue;
        }

        struct udev_device *dev = udev_device_new_from_syspath(mgr->udev, syspath);
        if (!dev) {
            continue;
        }

        edm_discovery_info_t info;
        if (classify_udev_device(&mgr->config, dev, false, &info)) {
            ++matched;
            EDM_LOG_INFO("discovery", info.device_id,
                         "Discovered %s (%s) path=%s vendor=%s model=%s",
                         info.name,
                         edm_device_type_str(info.type),
                         info.dev_path,
                         info.vendor,
                         info.model);
            edm_discovery_handle_event(mgr, &info, true);
        }

        udev_device_unref(dev);
    }

    udev_enumerate_unref(enumerate);

    if (out_count) {
        *out_count = matched;
    }
    return EDM_OK;
}

static void process_udev_monitor_events(edm_discovery_manager_t *mgr)
{
    for (;;) {
        struct udev_device *dev = udev_monitor_receive_device(mgr->monitor);
        if (!dev) {
            break;
        }

        const char *action = udev_device_get_action(dev);
        if (action) {
            bool is_add = (strcmp(action, "add") == 0 ||
                           strcmp(action, "bind") == 0 ||
                           strcmp(action, "change") == 0);
            bool is_remove = (strcmp(action, "remove") == 0 ||
                              strcmp(action, "unbind") == 0);

            if (is_add || is_remove) {
                edm_discovery_info_t info;
                if (classify_udev_device(&mgr->config, dev, is_remove, &info)) {
                    EDM_LOG_INFO("discovery", info.device_id,
                                 "Hotplug uevent action=%s path=%s",
                                 action, info.dev_path);
                    edm_discovery_handle_event(mgr, &info, is_add);
                }
            }
        }

        udev_device_unref(dev);
    }
}

static void *monitor_thread_fn(void *arg)
{
    edm_discovery_manager_t *mgr = (edm_discovery_manager_t *)arg;
    int mon_fd = udev_monitor_get_fd(mgr->monitor);

    EDM_LOG_INFO("discovery", NULL, "udev hotplug monitor thread started");

    for (;;) {
        struct epoll_event events[2];
        int nfds = epoll_wait(mgr->epoll_fd, events, 2, -1);
        if (nfds < 0) {
            if (errno == EINTR) {
                continue;
            }
            EDM_LOG_ERR("discovery", NULL, EDM_ERR_IO,
                        "epoll_wait failed in udev monitor: %s", strerror(errno));
            break;
        }

        bool should_stop = false;
        for (int i = 0; i < nfds; ++i) {
            if (events[i].data.fd == mgr->stop_efd) {
                uint64_t val = 0;
                ssize_t unused = read(mgr->stop_efd, &val, sizeof(val));
                (void)unused;
                should_stop = true;
            } else if (events[i].data.fd == mon_fd) {
                process_udev_monitor_events(mgr);
            }
        }

        if (should_stop) {
            break;
        }
    }

    EDM_LOG_INFO("discovery", NULL, "udev hotplug monitor thread stopped");
    return NULL;
}

edm_err_t edm_discovery_start_monitor(edm_discovery_manager_t *mgr)
{
    if (!mgr || !mgr->udev) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&mgr->state_lock);
    if (mgr->monitoring) {
        pthread_mutex_unlock(&mgr->state_lock);
        return EDM_ERR_ALREADY_EXISTS;
    }

    struct udev_monitor *mon = udev_monitor_new_from_netlink(mgr->udev, "udev");
    if (!mon) {
        pthread_mutex_unlock(&mgr->state_lock);
        return EDM_ERR_INTERNAL;
    }

    if (mgr->config.enable_iio) {
        udev_monitor_filter_add_match_subsystem_devtype(mon, "iio", NULL);
    }
    if (mgr->config.enable_v4l2) {
        udev_monitor_filter_add_match_subsystem_devtype(mon, "video4linux", NULL);
    }
    if (mgr->config.enable_tty) {
        udev_monitor_filter_add_match_subsystem_devtype(mon, "tty", NULL);
    }
    if (mgr->config.enable_virtual_char) {
        udev_monitor_filter_add_match_subsystem_devtype(mon, "misc", NULL);
        udev_monitor_filter_add_match_subsystem_devtype(mon, "embedded_virtual", NULL);
    }

    if (udev_monitor_enable_receiving(mon) < 0) {
        udev_monitor_unref(mon);
        pthread_mutex_unlock(&mgr->state_lock);
        return EDM_ERR_IO;
    }

    int mon_fd = udev_monitor_get_fd(mon);
    int flags = fcntl(mon_fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(mon_fd, F_SETFL, flags | O_NONBLOCK);
    }

    int stop_efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (stop_efd < 0 || epfd < 0) {
        if (stop_efd >= 0) close(stop_efd);
        if (epfd >= 0) close(epfd);
        udev_monitor_unref(mon);
        pthread_mutex_unlock(&mgr->state_lock);
        return EDM_ERR_IO;
    }

    struct epoll_event ev_mon = { .events = EPOLLIN, .data = { .fd = mon_fd } };
    struct epoll_event ev_stop = { .events = EPOLLIN, .data = { .fd = stop_efd } };

    if (epoll_ctl(epfd, EPOLL_CTL_ADD, mon_fd, &ev_mon) < 0 ||
        epoll_ctl(epfd, EPOLL_CTL_ADD, stop_efd, &ev_stop) < 0) {
        close(epfd);
        close(stop_efd);
        udev_monitor_unref(mon);
        pthread_mutex_unlock(&mgr->state_lock);
        return EDM_ERR_IO;
    }

    mgr->monitor = mon;
    mgr->epoll_fd = epfd;
    mgr->stop_efd = stop_efd;

    if (pthread_create(&mgr->monitor_thread, NULL, monitor_thread_fn, mgr) != 0) {
        close(mgr->epoll_fd);
        close(mgr->stop_efd);
        mgr->epoll_fd = -1;
        mgr->stop_efd = -1;
        udev_monitor_unref(mgr->monitor);
        mgr->monitor = NULL;
        pthread_mutex_unlock(&mgr->state_lock);
        return EDM_ERR_INTERNAL;
    }

    mgr->monitoring = true;
    pthread_mutex_unlock(&mgr->state_lock);
    return EDM_OK;
}

void edm_discovery_stop_monitor(edm_discovery_manager_t *mgr)
{
    if (!mgr) {
        return;
    }

    pthread_mutex_lock(&mgr->state_lock);
    if (!mgr->monitoring) {
        pthread_mutex_unlock(&mgr->state_lock);
        return;
    }

    uint64_t sig = 1;
    ssize_t unused = write(mgr->stop_efd, &sig, sizeof(sig));
    (void)unused;

    pthread_t th = mgr->monitor_thread;
    mgr->monitoring = false;
    pthread_mutex_unlock(&mgr->state_lock);

    pthread_join(th, NULL);

    pthread_mutex_lock(&mgr->state_lock);
    if (mgr->epoll_fd >= 0) {
        close(mgr->epoll_fd);
        mgr->epoll_fd = -1;
    }
    if (mgr->stop_efd >= 0) {
        close(mgr->stop_efd);
        mgr->stop_efd = -1;
    }
    if (mgr->monitor) {
        udev_monitor_unref(mgr->monitor);
        mgr->monitor = NULL;
    }
    pthread_mutex_unlock(&mgr->state_lock);
}
