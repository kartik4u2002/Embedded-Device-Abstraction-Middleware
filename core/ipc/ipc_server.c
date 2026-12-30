#include "ipc_server.h"
#include "../logging/logger.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define EDM_IPC_DEFAULT_MAX_CLIENTS 32u
#define EDM_IPC_DEFAULT_MAX_FRAME   262144u

typedef struct {
    bool active;
    int fd;
    uint8_t hdr[4];
    size_t hdr_read;
    uint32_t expected_len;
    char *body;
    size_t body_read;
} ipc_client_t;

struct edm_ipc_server {
    edm_ipc_config_t cfg;
    edm_device_registry_t *registry;
    edm_event_engine_t *events;
    edm_health_monitor_t *health;
    edm_recovery_engine_t *recovery;
    edm_db_manager_t *db;
    edm_fault_detector_t *faults;

    int listen_fd;
    int epoll_fd;
    int stop_efd;
    bool running;
    pthread_t worker_thread;
    pthread_mutex_t state_lock;

    ipc_client_t *clients;
    size_t max_clients;
};

/* ---------------- Dynamic String Buffer for JSON Output ---------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} strbuf_t;

static bool sb_init(strbuf_t *sb, size_t initial_cap)
{
    sb->cap = (initial_cap > 0) ? initial_cap : 1024;
    sb->data = malloc(sb->cap);
    sb->len = 0;
    if (!sb->data) {
        return false;
    }
    sb->data[0] = '\0';
    return true;
}

static void sb_free(strbuf_t *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static bool sb_ensure(strbuf_t *sb, size_t extra)
{
    if (sb->len + extra + 1 <= sb->cap) {
        return true;
    }
    size_t new_cap = sb->cap * 2;
    while (new_cap < sb->len + extra + 1) {
        new_cap *= 2;
    }
    char *grown = realloc(sb->data, new_cap);
    if (!grown) {
        return false;
    }
    sb->data = grown;
    sb->cap = new_cap;
    return true;
}

static bool sb_append_raw(strbuf_t *sb, const char *s, size_t n)
{
    if (!sb_ensure(sb, n)) {
        return false;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

#define sb_append_lit(sb, lit) sb_append_raw((sb), (lit), sizeof(lit) - 1)

static bool sb_appendf(strbuf_t *sb, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    va_list copy;
    va_copy(copy, args);
    int needed = vsnprintf(NULL, 0, fmt, args);
    va_end(args);

    if (needed < 0 || !sb_ensure(sb, (size_t)needed)) {
        va_end(copy);
        return false;
    }
    vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, copy);
    va_end(copy);
    sb->len += (size_t)needed;
    return true;
}

static bool sb_append_json_str(strbuf_t *sb, const char *s)
{
    if (!sb_append_raw(sb, "\"", 1)) {
        return false;
    }
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
            char esc[8];
            switch (*p) {
            case '"':  if (!sb_append_raw(sb, "\\\"", 2)) return false; break;
            case '\\': if (!sb_append_raw(sb, "\\\\", 2)) return false; break;
            case '\n': if (!sb_append_raw(sb, "\\n", 2)) return false; break;
            case '\r': if (!sb_append_raw(sb, "\\r", 2)) return false; break;
            case '\t': if (!sb_append_raw(sb, "\\t", 2)) return false; break;
            default:
                if (*p < 0x20) {
                    snprintf(esc, sizeof(esc), "\\u%04x", (unsigned int)*p);
                    if (!sb_append_raw(sb, esc, 6)) return false;
                } else {
                    if (!sb_append_raw(sb, (const char *)p, 1)) return false;
                }
                break;
            }
        }
    }
    return sb_append_raw(sb, "\"", 1);
}

/* ---------------- Minimal Strict JSON Field Extractor ---------------- */

static const char *skip_ws(const char *p)
{
    while (p && *p && isspace((unsigned char)*p)) {
        ++p;
    }
    return p;
}

static const char *find_json_key_value(const char *json_obj, const char *key)
{
    if (!json_obj || !key) {
        return NULL;
    }
    size_t klen = strlen(key);
    const char *p = skip_ws(json_obj);
    if (*p != '{') {
        return NULL;
    }
    ++p;

    int depth = 0;
    bool in_str = false;
    while (*p != '\0') {
        if (*p == '"' && (p == json_obj || *(p - 1) != '\\')) {
            if (!in_str && depth == 0) {
                /* Candidate top-level key */
                const char *kstart = p + 1;
                const char *kend = strchr(kstart, '"');
                if (!kend) {
                    return NULL;
                }
                const char *after = skip_ws(kend + 1);
                if (*after == ':') {
                    if ((size_t)(kend - kstart) == klen &&
                        strncmp(kstart, key, klen) == 0) {
                        return skip_ws(after + 1);
                    }
                    p = after + 1;
                    continue;
                }
            }
            in_str = !in_str;
        } else if (!in_str) {
            if (*p == '{' || *p == '[') {
                ++depth;
            } else if (*p == '}' || *p == ']') {
                if (depth == 0) {
                    break;
                }
                --depth;
            }
        }
        ++p;
    }
    return NULL;
}

static bool json_get_string(const char *json_obj, const char *key, char *out, size_t out_sz)
{
    const char *v = find_json_key_value(json_obj, key);
    if (!v || *v != '"') {
        return false;
    }
    ++v;
    size_t idx = 0;
    while (*v != '\0' && *v != '"') {
        if (*v == '\\' && *(v + 1) != '\0') {
            ++v;
        }
        if (idx + 1 < out_sz) {
            out[idx++] = *v;
        }
        ++v;
    }
    if (*v != '"') {
        return false;
    }
    out[idx] = '\0';
    return true;
}

static bool json_get_u32(const char *json_obj, const char *key, uint32_t *out)
{
    const char *v = find_json_key_value(json_obj, key);
    if (!v || !isdigit((unsigned char)*v)) {
        return false;
    }
    char *endp = NULL;
    unsigned long val = strtoul(v, &endp, 10);
    if (endp == v || val > 0xFFFFFFFFUL) {
        return false;
    }
    *out = (uint32_t)val;
    return true;
}

static bool json_get_bool(const char *json_obj, const char *key, bool *out)
{
    const char *v = find_json_key_value(json_obj, key);
    if (!v) {
        return false;
    }
    if (strncmp(v, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(v, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

/* ---------------- Wire Framing Helpers ---------------- */

static edm_err_t read_exact(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return EDM_ERR_COMM;
        }
        if (n == 0) {
            return EDM_ERR_DISCONNECTED;
        }
        got += (size_t)n;
    }
    return EDM_OK;
}

static edm_err_t write_exact(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct epoll_event ev = { .events = EPOLLOUT, .data = { .fd = fd } };
                int ep = epoll_create1(EPOLL_CLOEXEC);
                if (ep >= 0) {
                    if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) == 0) {
                        struct epoll_event out;
                        (void)epoll_wait(ep, &out, 1, 2000);
                    }
                    close(ep);
                    continue;
                }
            }
            return EDM_ERR_COMM;
        }
        sent += (size_t)n;
    }
    return EDM_OK;
}

edm_err_t edm_ipc_send_frame(int fd, const char *json, size_t len)
{
    if (fd < 0 || !json || len == 0) {
        return EDM_ERR_INVALID_ARG;
    }
    uint32_t net_len = htonl((uint32_t)len);
    edm_err_t err = write_exact(fd, &net_len, sizeof(net_len));
    if (err != EDM_OK) {
        return err;
    }
    return write_exact(fd, json, len);
}

edm_err_t edm_ipc_recv_frame(int fd, uint32_t max_bytes, char **out_json, size_t *out_len)
{
    if (fd < 0 || !out_json || !out_len) {
        return EDM_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    *out_len = 0;

    uint32_t net_len = 0;
    edm_err_t err = read_exact(fd, &net_len, sizeof(net_len));
    if (err != EDM_OK) {
        return err;
    }

    uint32_t len = ntohl(net_len);
    uint32_t cap = (max_bytes > 0) ? max_bytes : EDM_IPC_DEFAULT_MAX_FRAME;
    if (len == 0 || len > cap) {
        return EDM_ERR_COMM;
    }

    char *buf = malloc((size_t)len + 1);
    if (!buf) {
        return EDM_ERR_NO_MEM;
    }
    err = read_exact(fd, buf, len);
    if (err != EDM_OK) {
        free(buf);
        return err;
    }
    buf[len] = '\0';
    *out_json = buf;
    *out_len = len;
    return EDM_OK;
}

/* ---------------- JSON Response Builders ---------------- */

static uint32_t read_proc_thread_count(void)
{
    FILE *fp = fopen("/proc/self/status", "r");
    if (!fp) {
        return 1;
    }
    char line[256];
    uint32_t threads = 1;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strncmp(line, "Threads:", 8) == 0) {
            unsigned long v = 0;
            if (sscanf(line + 8, "%lu", &v) == 1) {
                threads = (uint32_t)v;
            }
            break;
        }
    }
    fclose(fp);
    return threads;
}

static void append_device_snapshot_json(strbuf_t *sb, const edm_device_snapshot_t *d)
{
    sb_append_lit(sb, "{");
    sb_append_lit(sb, "\"device_id\":"); sb_append_json_str(sb, d->device_id);
    sb_append_lit(sb, ",\"name\":");      sb_append_json_str(sb, d->name);
    sb_append_lit(sb, ",\"type\":");      sb_append_json_str(sb, edm_device_type_str(d->type));
    sb_append_lit(sb, ",\"iface\":");     sb_append_json_str(sb, edm_iface_type_str(d->iface));
    sb_append_lit(sb, ",\"dev_path\":"); sb_append_json_str(sb, d->dev_path);
    sb_append_lit(sb, ",\"sysfs_path\":"); sb_append_json_str(sb, d->sysfs_path);
    sb_append_lit(sb, ",\"vendor\":");   sb_append_json_str(sb, d->vendor);
    sb_append_lit(sb, ",\"model\":");     sb_append_json_str(sb, d->model);
    sb_appendf(sb, ",\"capabilities\":%u", d->capabilities);
    sb_append_lit(sb, ",\"state\":");     sb_append_json_str(sb, edm_lifecycle_state_str(d->state));
    sb_appendf(sb, ",\"available\":%s", d->available ? "true" : "false");
    sb_append_lit(sb, ",\"health\":");   sb_append_json_str(sb, edm_health_status_str(d->health));
    sb_appendf(sb, ",\"last_comm_ms\":%lld,\"last_event_ms\":%lld",
               (long long)d->last_comm_at.wall_ms,
               (long long)d->last_event_at.wall_ms);
    sb_appendf(sb, ",\"success_count\":%llu,\"failure_count\":%llu",
               (unsigned long long)d->comm_success_count,
               (unsigned long long)d->comm_failure_count);
    sb_appendf(sb, ",\"consecutive_failures\":%u,\"last_latency_us\":%llu}",
               d->consecutive_failures,
               (unsigned long long)d->last_latency_us);
}

static void build_error_json(strbuf_t *sb, const char *req_id, edm_err_t code, const char *msg)
{
    sb_append_lit(sb, "{\"request_id\":");
    sb_append_json_str(sb, req_id ? req_id : "");
    sb_appendf(sb, ",\"ok\":false,\"error_code\":%d,\"error\":", (int)code);
    sb_append_json_str(sb, msg ? msg : edm_strerror(code));
    sb_append_lit(sb, "}");
}

static void dispatch_ipc_command(edm_ipc_server_t *srv, const char *req_json, strbuf_t *resp)
{
    char req_id[64] = "";
    char cmd[64] = "";
    char device_id[EDM_MAX_ID_LEN] = "";

    (void)json_get_string(req_json, "request_id", req_id, sizeof(req_id));
    if (!json_get_string(req_json, "command", cmd, sizeof(cmd)) || cmd[0] == '\0') {
        build_error_json(resp, req_id, EDM_ERR_INVALID_ARG, "Missing or invalid 'command'");
        return;
    }

    if (strcmp(cmd, "LIST_DEVICES") == 0) {
        edm_device_snapshot_t snaps[EDM_MAX_DEVICES];
        size_t count = 0;
        edm_err_t err = list_devices(srv->registry, snaps, EDM_MAX_DEVICES, &count);
        if (err != EDM_OK) {
            build_error_json(resp, req_id, err, edm_strerror(err));
            return;
        }

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_appendf(resp, ",\"ok\":true,\"data\":{\"count\":%zu,\"devices\":[", count);
        for (size_t i = 0; i < count; ++i) {
            if (i > 0) sb_append_lit(resp, ",");
            append_device_snapshot_json(resp, &snaps[i]);
        }
        sb_append_lit(resp, "]}}");
        return;
    }

    if (strcmp(cmd, "GET_DEVICE") == 0) {
        if (!json_get_string(req_json, "device_id", device_id, sizeof(device_id)) ||
            device_id[0] == '\0') {
            build_error_json(resp, req_id, EDM_ERR_INVALID_ARG, "Missing 'device_id'");
            return;
        }

        edm_device_record_t *dev = NULL;
        edm_err_t err = find_device(srv->registry, device_id, &dev);
        if (err != EDM_OK) {
            build_error_json(resp, req_id, err, edm_strerror(err));
            return;
        }

        edm_device_snapshot_t snap;
        edm_device_policy_config_t policy;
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
        snap.last_comm_at = dev->last_comm_at;
        snap.last_event_at = dev->last_event_at;
        snap.comm_success_count = dev->comm_success_count;
        snap.comm_failure_count = dev->comm_failure_count;
        snap.consecutive_failures = dev->consecutive_failures;
        snap.last_latency_us = dev->last_latency_us;
        policy = dev->policy;
        pthread_mutex_unlock(&dev->lock);
        edm_registry_release_device(srv->registry, dev);

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_append_lit(resp, ",\"ok\":true,\"data\":{\"device\":");
        append_device_snapshot_json(resp, &snap);
        sb_appendf(resp,
                   ",\"config\":{\"monitor_interval_ms\":%u,\"comm_timeout_ms\":%u,"
                   "\"recovery_enabled\":%s,\"max_retry_attempts\":%u,"
                   "\"recovery_base_backoff_ms\":%u,\"recovery_max_backoff_ms\":%u,"
                   "\"recovery_jitter_pct\":%u,\"fault_threshold\":%u}}}",
                   policy.monitor_interval_ms, policy.comm_timeout_ms,
                   policy.recovery_enabled ? "true" : "false",
                   policy.max_retry_attempts, policy.recovery_base_backoff_ms,
                   policy.recovery_max_backoff_ms, policy.recovery_jitter_pct,
                   policy.fault_threshold);
        return;
    }

    if (strcmp(cmd, "GET_DEVICE_HEALTH") == 0) {
        if (!json_get_string(req_json, "device_id", device_id, sizeof(device_id)) ||
            device_id[0] == '\0') {
            build_error_json(resp, req_id, EDM_ERR_INVALID_ARG, "Missing 'device_id'");
            return;
        }
        if (!srv->health) {
            build_error_json(resp, req_id, EDM_ERR_UNSUPPORTED, "Health monitor unavailable");
            return;
        }
        edm_health_metrics_t m;
        edm_err_t err = edm_health_get_device_metrics(srv->health, device_id, &m);
        if (err != EDM_OK) {
            build_error_json(resp, req_id, err, edm_strerror(err));
            return;
        }

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_append_lit(resp, ",\"ok\":true,\"data\":{\"device_id\":");
        sb_append_json_str(resp, m.device_id);
        sb_append_lit(resp, ",\"status\":");
        sb_append_json_str(resp, edm_health_status_str(m.status));
        sb_append_lit(resp, ",\"state\":");
        sb_append_json_str(resp, edm_lifecycle_state_str(m.state));
        sb_appendf(resp,
                   ",\"avg_latency_us\":%llu,\"last_latency_us\":%llu,"
                   "\"success_count\":%llu,\"failure_count\":%llu,"
                   "\"consecutive_failures\":%u,\"last_success_wall_ms\":%lld,"
                   "\"data_freshness_ms\":%lld}}",
                   (unsigned long long)m.avg_latency_us,
                   (unsigned long long)m.last_latency_us,
                   (unsigned long long)m.success_count,
                   (unsigned long long)m.failure_count,
                   m.consecutive_failures,
                   (long long)m.last_success_wall_ms,
                   (long long)m.data_freshness_ms);
        return;
    }

    if (strcmp(cmd, "GET_SYSTEM_HEALTH") == 0) {
        edm_system_health_t sys;
        memset(&sys, 0, sizeof(sys));
        if (srv->health) {
            (void)edm_health_get_system_status(srv->health, &sys);
        }
        uint64_t processed = srv->events ? edm_event_engine_processed_count(srv->events) : 0;
        uint32_t threads = read_proc_thread_count();

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_appendf(resp,
                   ",\"ok\":true,\"data\":{\"daemon_status\":\"RUNNING\","
                   "\"daemon_start_wall_ms\":%lld,\"uptime_ms\":%lld,"
                   "\"total_devices\":%u,\"active_devices\":%u,"
                   "\"error_devices\":%u,\"disconnected_devices\":%u,"
                   "\"event_queue_size\":%u,\"events_dropped\":%llu,"
                   "\"events_processed\":%llu,\"active_threads\":%u,"
                   "\"cpu_usage_pct\":%.2f,\"rss_memory_kb\":%llu}}",
                   (long long)sys.daemon_start_wall_ms,
                   (long long)sys.uptime_ms,
                   sys.total_devices, sys.active_devices,
                   sys.error_devices, sys.disconnected_devices,
                   sys.event_queue_size,
                   (unsigned long long)sys.events_dropped,
                   (unsigned long long)processed,
                   threads,
                   sys.cpu_usage_pct,
                   (unsigned long long)sys.rss_memory_kb);
        return;
    }

    if (strcmp(cmd, "GET_DEVICE_EVENTS") == 0) {
        (void)json_get_string(req_json, "device_id", device_id, sizeof(device_id));
        uint32_t limit = 50;
        (void)json_get_u32(req_json, "limit", &limit);
        if (limit == 0 || limit > 200) {
            limit = 50;
        }

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_append_lit(resp, ",\"ok\":true,\"data\":{\"events\":[");

        if (srv->db) {
            edm_db_event_row_t *rows = calloc(limit, sizeof(*rows));
            size_t cnt = 0;
            if (rows && edm_db_query_events(srv->db, device_id, rows, limit, &cnt) == EDM_OK) {
                for (size_t i = 0; i < cnt; ++i) {
                    if (i > 0) sb_append_lit(resp, ",");
                    sb_appendf(resp, "{\"event_id\":%llu,\"device_id\":",
                               (unsigned long long)rows[i].event_id);
                    sb_append_json_str(resp, rows[i].device_id);
                    sb_append_lit(resp, ",\"event_type\":");
                    sb_append_json_str(resp, rows[i].event_type);
                    sb_append_lit(resp, ",\"severity\":");
                    sb_append_json_str(resp, rows[i].severity);
                    sb_append_lit(resp, ",\"fault_type\":");
                    sb_append_json_str(resp, rows[i].fault_type);
                    sb_appendf(resp, ",\"error_code\":%d,\"message\":", rows[i].error_code);
                    sb_append_json_str(resp, rows[i].message);
                    sb_appendf(resp, ",\"timestamp_ms\":%lld}", (long long)rows[i].created_at_ms);
                }
            }
            free(rows);
        } else if (srv->events) {
            edm_event_t *evts = calloc(limit, sizeof(*evts));
            size_t cnt = 0;
            if (evts && edm_event_engine_get_history(srv->events, device_id, evts, limit, &cnt) == EDM_OK) {
                for (size_t i = 0; i < cnt; ++i) {
                    if (i > 0) sb_append_lit(resp, ",");
                    sb_appendf(resp, "{\"event_id\":%llu,\"device_id\":",
                               (unsigned long long)evts[i].event_id);
                    sb_append_json_str(resp, evts[i].device_id);
                    sb_append_lit(resp, ",\"event_type\":");
                    sb_append_json_str(resp, edm_event_type_str(evts[i].type));
                    sb_append_lit(resp, ",\"severity\":");
                    sb_append_json_str(resp, edm_event_severity_str(evts[i].severity));
                    sb_append_lit(resp, ",\"fault_type\":");
                    sb_append_json_str(resp, edm_fault_type_str(evts[i].fault_type));
                    sb_appendf(resp, ",\"error_code\":%d,\"message\":", (int)evts[i].error_code);
                    sb_append_json_str(resp, evts[i].message);
                    sb_appendf(resp, ",\"timestamp_ms\":%lld}", (long long)evts[i].timestamp.wall_ms);
                }
            }
            free(evts);
        }

        sb_append_lit(resp, "]}}");
        return;
    }

    if (strcmp(cmd, "GET_RECOVERY_HISTORY") == 0) {
        (void)json_get_string(req_json, "device_id", device_id, sizeof(device_id));
        uint32_t limit = 50;
        (void)json_get_u32(req_json, "limit", &limit);
        if (limit == 0 || limit > 200) {
            limit = 50;
        }

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_append_lit(resp, ",\"ok\":true,\"data\":{\"records\":[");

        if (srv->db) {
            edm_db_recovery_row_t *rows = calloc(limit, sizeof(*rows));
            size_t cnt = 0;
            if (rows && edm_db_query_recovery_history(srv->db, device_id, rows, limit, &cnt) == EDM_OK) {
                for (size_t i = 0; i < cnt; ++i) {
                    if (i > 0) sb_append_lit(resp, ",");
                    sb_appendf(resp, "{\"attempt_id\":%llu,\"device_id\":",
                               (unsigned long long)rows[i].attempt_id);
                    sb_append_json_str(resp, rows[i].device_id);
                    sb_append_lit(resp, ",\"trigger_fault\":");
                    sb_append_json_str(resp, rows[i].trigger_fault);
                    sb_append_lit(resp, ",\"strategy\":");
                    sb_append_json_str(resp, rows[i].strategy);
                    sb_append_lit(resp, ",\"status\":");
                    sb_append_json_str(resp, rows[i].status);
                    sb_appendf(resp, ",\"attempt_number\":%u,\"backoff_ms\":%u,\"result_code\":%d,\"notes\":",
                               rows[i].attempt_number, rows[i].backoff_ms, rows[i].result_code);
                    sb_append_json_str(resp, rows[i].notes);
                    sb_appendf(resp, ",\"started_at_ms\":%lld,\"finished_at_ms\":%lld}",
                               (long long)rows[i].started_at_ms,
                               (long long)rows[i].finished_at_ms);
                }
            }
            free(rows);
        } else if (srv->recovery) {
            edm_recovery_record_t *recs = calloc(limit, sizeof(*recs));
            size_t cnt = 0;
            if (recs && edm_recovery_get_history(srv->recovery, device_id, recs, limit, &cnt) == EDM_OK) {
                for (size_t i = 0; i < cnt; ++i) {
                    if (i > 0) sb_append_lit(resp, ",");
                    sb_appendf(resp, "{\"attempt_id\":%llu,\"device_id\":",
                               (unsigned long long)recs[i].attempt_id);
                    sb_append_json_str(resp, recs[i].device_id);
                    sb_append_lit(resp, ",\"trigger_fault\":");
                    sb_append_json_str(resp, edm_fault_type_str(recs[i].trigger_fault));
                    sb_append_lit(resp, ",\"strategy\":");
                    sb_append_json_str(resp, edm_recovery_strategy_str(recs[i].strategy));
                    sb_append_lit(resp, ",\"status\":");
                    sb_append_json_str(resp, edm_recovery_status_str(recs[i].status));
                    sb_appendf(resp, ",\"attempt_number\":%u,\"backoff_ms\":%u,\"result_code\":%d,\"notes\":",
                               recs[i].attempt_number, recs[i].backoff_ms, (int)recs[i].result_code);
                    sb_append_json_str(resp, recs[i].notes);
                    sb_appendf(resp, ",\"started_at_ms\":%lld,\"finished_at_ms\":%lld}",
                               (long long)recs[i].started_at.wall_ms,
                               (long long)recs[i].finished_at.wall_ms);
                }
            }
            free(recs);
        }

        sb_append_lit(resp, "],\"faults\":[");
        if (srv->faults) {
            edm_fault_record_t faults[64];
            size_t fcnt = 0;
            if (edm_fault_get_recent(srv->faults, device_id, faults, 64, &fcnt) == EDM_OK) {
                for (size_t i = 0; i < fcnt; ++i) {
                    if (i > 0) sb_append_lit(resp, ",");
                    sb_append_lit(resp, "{\"device_id\":");
                    sb_append_json_str(resp, faults[i].device_id);
                    sb_append_lit(resp, ",\"fault_type\":");
                    sb_append_json_str(resp, edm_fault_type_str(faults[i].fault_type));
                    sb_appendf(resp, ",\"error_code\":%d,\"consecutive_count\":%u,\"detail\":",
                               (int)faults[i].error_code, faults[i].consecutive_count);
                    sb_append_json_str(resp, faults[i].detail);
                    sb_appendf(resp, ",\"detected_at_ms\":%lld}",
                               (long long)faults[i].detected_at.wall_ms);
                }
            }
        }
        sb_append_lit(resp, "]}}");
        return;
    }

    if (strcmp(cmd, "RESET_DEVICE") == 0) {
        if (!json_get_string(req_json, "device_id", device_id, sizeof(device_id)) ||
            device_id[0] == '\0') {
            build_error_json(resp, req_id, EDM_ERR_INVALID_ARG, "Missing 'device_id'");
            return;
        }
        if (!srv->recovery) {
            build_error_json(resp, req_id, EDM_ERR_UNSUPPORTED, "Recovery engine unavailable");
            return;
        }

        edm_recovery_record_t r;
        edm_err_t res = edm_recovery_manual_reset(srv->recovery, device_id, &r);
        if (res == EDM_ERR_NOT_FOUND) {
            build_error_json(resp, req_id, res, edm_strerror(res));
            return;
        }

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_append_lit(resp, ",\"ok\":true,\"data\":{\"device_id\":");
        sb_append_json_str(resp, r.device_id);
        sb_append_lit(resp, ",\"status\":");
        sb_append_json_str(resp, edm_recovery_status_str(r.status));
        sb_appendf(resp, ",\"result_code\":%d,\"notes\":", (int)r.result_code);
        sb_append_json_str(resp, r.notes);
        sb_append_lit(resp, "}}");
        return;
    }

    if (strcmp(cmd, "UPDATE_DEVICE_CONFIG") == 0) {
        if (!json_get_string(req_json, "device_id", device_id, sizeof(device_id)) ||
            device_id[0] == '\0') {
            build_error_json(resp, req_id, EDM_ERR_INVALID_ARG, "Missing 'device_id'");
            return;
        }

        const char *cfg_obj = find_json_key_value(req_json, "config");
        if (!cfg_obj || *cfg_obj != '{') {
            build_error_json(resp, req_id, EDM_ERR_INVALID_ARG, "Missing 'config' object");
            return;
        }

        edm_device_record_t *dev = NULL;
        edm_err_t err = find_device(srv->registry, device_id, &dev);
        if (err != EDM_OK) {
            build_error_json(resp, req_id, err, edm_strerror(err));
            return;
        }

        pthread_mutex_lock(&dev->lock);
        edm_device_policy_config_t updated = dev->policy;
        pthread_mutex_unlock(&dev->lock);

        uint32_t tmp_u32 = 0;
        bool tmp_b = false;
        if (json_get_u32(cfg_obj, "monitor_interval_ms", &tmp_u32)) updated.monitor_interval_ms = tmp_u32;
        if (json_get_u32(cfg_obj, "comm_timeout_ms", &tmp_u32)) updated.comm_timeout_ms = tmp_u32;
        if (json_get_bool(cfg_obj, "recovery_enabled", &tmp_b)) updated.recovery_enabled = tmp_b;
        if (json_get_u32(cfg_obj, "max_retry_attempts", &tmp_u32)) updated.max_retry_attempts = tmp_u32;
        if (json_get_u32(cfg_obj, "recovery_base_backoff_ms", &tmp_u32)) updated.recovery_base_backoff_ms = tmp_u32;
        if (json_get_u32(cfg_obj, "recovery_max_backoff_ms", &tmp_u32)) updated.recovery_max_backoff_ms = tmp_u32;
        if (json_get_u32(cfg_obj, "recovery_jitter_pct", &tmp_u32)) {
            if (tmp_u32 > 255) {
                edm_registry_release_device(srv->registry, dev);
                build_error_json(resp, req_id, EDM_ERR_CONFIG, "Invalid recovery_jitter_pct");
                return;
            }
            updated.recovery_jitter_pct = (uint8_t)tmp_u32;
        }
        if (json_get_u32(cfg_obj, "fault_threshold", &tmp_u32)) updated.fault_threshold = tmp_u32;

        err = edm_config_validate_device_policy(&updated);
        if (err != EDM_OK) {
            edm_registry_release_device(srv->registry, dev);
            build_error_json(resp, req_id, err, "Invalid device policy configuration");
            return;
        }

        pthread_mutex_lock(&dev->lock);
        dev->policy = updated;
        dev->last_event_at = edm_timestamp_now();
        pthread_mutex_unlock(&dev->lock);
        edm_registry_release_device(srv->registry, dev);

        if (srv->db) {
            (void)edm_db_save_device_config(srv->db, device_id, &updated);
        }

        if (srv->events) {
            edm_event_t evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = EDM_EVT_CONFIG_CHANGED;
            evt.severity = EDM_SEV_INFO;
            evt.timestamp = edm_timestamp_now();
            snprintf(evt.device_id, sizeof(evt.device_id), "%s", device_id);
            snprintf(evt.message, sizeof(evt.message),
                     "interval=%ums timeout=%ums retries=%u",
                     updated.monitor_interval_ms, updated.comm_timeout_ms,
                     updated.max_retry_attempts);
            edm_event_engine_publish(srv->events, &evt);
        }

        sb_append_lit(resp, "{\"request_id\":");
        sb_append_json_str(resp, req_id);
        sb_appendf(resp,
                   ",\"ok\":true,\"data\":{\"monitor_interval_ms\":%u,\"comm_timeout_ms\":%u,"
                   "\"recovery_enabled\":%s,\"max_retry_attempts\":%u,"
                   "\"recovery_base_backoff_ms\":%u,\"recovery_max_backoff_ms\":%u,"
                   "\"recovery_jitter_pct\":%u,\"fault_threshold\":%u}}",
                   updated.monitor_interval_ms, updated.comm_timeout_ms,
                   updated.recovery_enabled ? "true" : "false",
                   updated.max_retry_attempts, updated.recovery_base_backoff_ms,
                   updated.recovery_max_backoff_ms, updated.recovery_jitter_pct,
                   updated.fault_threshold);
        return;
    }

    build_error_json(resp, req_id, EDM_ERR_UNSUPPORTED, "Unknown IPC command");
}

/* ---------------- Epoll Client Handling ---------------- */

static void close_client(edm_ipc_server_t *srv, ipc_client_t *c)
{
    if (!c || !c->active) {
        return;
    }
    if (srv->epoll_fd >= 0 && c->fd >= 0) {
        epoll_ctl(srv->epoll_fd, EPOLL_CTL_DEL, c->fd, NULL);
    }
    if (c->fd >= 0) {
        close(c->fd);
    }
    free(c->body);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static void handle_client_readable(edm_ipc_server_t *srv, ipc_client_t *c)
{
    for (;;) {
        if (c->hdr_read < 4) {
            ssize_t n = read(c->fd, c->hdr + c->hdr_read, 4 - c->hdr_read);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                close_client(srv, c);
                return;
            }
            if (n == 0) {
                close_client(srv, c);
                return;
            }
            c->hdr_read += (size_t)n;
            if (c->hdr_read == 4) {
                uint32_t net_len = 0;
                memcpy(&net_len, c->hdr, 4);
                c->expected_len = ntohl(net_len);
                if (c->expected_len == 0 || c->expected_len > srv->cfg.max_frame_bytes) {
                    EDM_LOG_WARN("ipc", NULL, EDM_ERR_COMM,
                                 "Invalid IPC frame length %u; closing client", c->expected_len);
                    close_client(srv, c);
                    return;
                }
                c->body = malloc((size_t)c->expected_len + 1);
                if (!c->body) {
                    close_client(srv, c);
                    return;
                }
                c->body_read = 0;
            }
        }

        if (c->hdr_read == 4) {
            ssize_t n = read(c->fd, c->body + c->body_read, c->expected_len - c->body_read);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                close_client(srv, c);
                return;
            }
            if (n == 0) {
                close_client(srv, c);
                return;
            }
            c->body_read += (size_t)n;
            if (c->body_read == c->expected_len) {
                c->body[c->expected_len] = '\0';

                strbuf_t resp;
                if (sb_init(&resp, 1024)) {
                    dispatch_ipc_command(srv, c->body, &resp);
                    edm_err_t werr = edm_ipc_send_frame(c->fd, resp.data, resp.len);
                    sb_free(&resp);
                    if (werr != EDM_OK) {
                        close_client(srv, c);
                        return;
                    }
                }

                free(c->body);
                c->body = NULL;
                c->hdr_read = 0;
                c->expected_len = 0;
                c->body_read = 0;
            }
        }
    }
}

static void accept_new_clients(edm_ipc_server_t *srv)
{
    for (;;) {
        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            break;
        }

        int flags = fcntl(cfd, F_GETFL, 0);
        if (flags >= 0) {
            fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
        }
        fcntl(cfd, F_SETFD, FD_CLOEXEC);

        ipc_client_t *slot = NULL;
        for (size_t i = 0; i < srv->max_clients; ++i) {
            if (!srv->clients[i].active) {
                slot = &srv->clients[i];
                break;
            }
        }
        if (!slot) {
            close(cfd);
            continue;
        }

        memset(slot, 0, sizeof(*slot));
        slot->active = true;
        slot->fd = cfd;

        struct epoll_event ev = { .events = EPOLLIN, .data = { .ptr = slot } };
        if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_ADD, cfd, &ev) < 0) {
            slot->active = false;
            slot->fd = -1;
            close(cfd);
        }
    }
}

static void *ipc_worker_fn(void *arg)
{
    edm_ipc_server_t *srv = (edm_ipc_server_t *)arg;
    EDM_LOG_INFO("ipc", NULL, "IPC server listening on %s", srv->cfg.socket_path);

    for (;;) {
        struct epoll_event events[16];
        int nfds = epoll_wait(srv->epoll_fd, events, 16, -1);
        if (nfds < 0) {
            if (errno == EINTR) continue;
            break;
        }

        bool stop = false;
        for (int i = 0; i < nfds; ++i) {
            if (events[i].data.fd == srv->stop_efd) {
                uint64_t val = 0;
                ssize_t unused = read(srv->stop_efd, &val, sizeof(val));
                (void)unused;
                stop = true;
            } else if (events[i].data.fd == srv->listen_fd) {
                accept_new_clients(srv);
            } else {
                ipc_client_t *c = (ipc_client_t *)events[i].data.ptr;
                handle_client_readable(srv, c);
            }
        }
        if (stop) {
            break;
        }
    }

    EDM_LOG_INFO("ipc", NULL, "IPC server stopped");
    return NULL;
}

edm_err_t edm_ipc_server_create(const edm_ipc_config_t *cfg,
                                edm_device_registry_t *registry,
                                edm_event_engine_t *events,
                                edm_health_monitor_t *health,
                                edm_recovery_engine_t *recovery,
                                edm_ipc_server_t **out_srv)
{
    if (!cfg || cfg->socket_path[0] == '\0' || !registry || !out_srv) {
        return EDM_ERR_INVALID_ARG;
    }

    struct sockaddr_un addr;
    if (strlen(cfg->socket_path) >= sizeof(addr.sun_path)) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_ipc_server_t *srv = calloc(1, sizeof(*srv));
    if (!srv) {
        return EDM_ERR_NO_MEM;
    }

    srv->cfg = *cfg;
    if (srv->cfg.socket_mode == 0) srv->cfg.socket_mode = 0660;
    if (srv->cfg.max_clients == 0) srv->cfg.max_clients = EDM_IPC_DEFAULT_MAX_CLIENTS;
    if (srv->cfg.max_frame_bytes == 0) srv->cfg.max_frame_bytes = EDM_IPC_DEFAULT_MAX_FRAME;

    srv->max_clients = srv->cfg.max_clients;
    srv->clients = calloc(srv->max_clients, sizeof(ipc_client_t));
    if (!srv->clients) {
        free(srv);
        return EDM_ERR_NO_MEM;
    }
    for (size_t i = 0; i < srv->max_clients; ++i) {
        srv->clients[i].fd = -1;
    }

    if (pthread_mutex_init(&srv->state_lock, NULL) != 0) {
        free(srv->clients);
        free(srv);
        return EDM_ERR_INTERNAL;
    }

    srv->registry = registry;
    srv->events = events;
    srv->health = health;
    srv->recovery = recovery;
    srv->listen_fd = -1;
    srv->epoll_fd = -1;
    srv->stop_efd = -1;

    *out_srv = srv;
    return EDM_OK;
}

void edm_ipc_server_set_db(edm_ipc_server_t *srv, edm_db_manager_t *db)
{
    if (srv) {
        srv->db = db;
    }
}

void edm_ipc_server_set_faults(edm_ipc_server_t *srv, edm_fault_detector_t *faults)
{
    if (srv) {
        srv->faults = faults;
    }
}

void edm_ipc_server_destroy(edm_ipc_server_t *srv)
{
    if (!srv) {
        return;
    }
    edm_ipc_server_stop(srv);
    pthread_mutex_destroy(&srv->state_lock);
    free(srv->clients);
    free(srv);
}

edm_err_t edm_ipc_server_start(edm_ipc_server_t *srv)
{
    if (!srv) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&srv->state_lock);
    if (srv->running) {
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_ALREADY_EXISTS;
    }

    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_IO;
    }

    unlink(srv->cfg.socket_path);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(srv->cfg.socket_path) >= sizeof(addr.sun_path)) {
        close(lfd);
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_INVALID_ARG;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", srv->cfg.socket_path);

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        EDM_LOG_ERR("ipc", NULL, EDM_ERR_IO, "bind(%s) failed: %s",
                    srv->cfg.socket_path, strerror(errno));
        close(lfd);
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_IO;
    }

    (void)chmod(srv->cfg.socket_path, (mode_t)srv->cfg.socket_mode);

    if (listen(lfd, 16) < 0) {
        close(lfd);
        unlink(srv->cfg.socket_path);
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_IO;
    }

    int epfd = epoll_create1(EPOLL_CLOEXEC);
    int stop_efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (epfd < 0 || stop_efd < 0) {
        if (epfd >= 0) close(epfd);
        if (stop_efd >= 0) close(stop_efd);
        close(lfd);
        unlink(srv->cfg.socket_path);
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_IO;
    }

    struct epoll_event ev_listen = { .events = EPOLLIN, .data = { .fd = lfd } };
    struct epoll_event ev_stop = { .events = EPOLLIN, .data = { .fd = stop_efd } };
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &ev_listen) < 0 ||
        epoll_ctl(epfd, EPOLL_CTL_ADD, stop_efd, &ev_stop) < 0) {
        close(epfd);
        close(stop_efd);
        close(lfd);
        unlink(srv->cfg.socket_path);
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_IO;
    }

    srv->listen_fd = lfd;
    srv->epoll_fd = epfd;
    srv->stop_efd = stop_efd;

    if (pthread_create(&srv->worker_thread, NULL, ipc_worker_fn, srv) != 0) {
        close(epfd);
        close(stop_efd);
        close(lfd);
        unlink(srv->cfg.socket_path);
        srv->listen_fd = -1;
        srv->epoll_fd = -1;
        srv->stop_efd = -1;
        pthread_mutex_unlock(&srv->state_lock);
        return EDM_ERR_INTERNAL;
    }

    srv->running = true;
    pthread_mutex_unlock(&srv->state_lock);
    return EDM_OK;
}

void edm_ipc_server_stop(edm_ipc_server_t *srv)
{
    if (!srv) {
        return;
    }

    pthread_mutex_lock(&srv->state_lock);
    if (!srv->running) {
        pthread_mutex_unlock(&srv->state_lock);
        return;
    }

    uint64_t sig = 1;
    ssize_t unused = write(srv->stop_efd, &sig, sizeof(sig));
    (void)unused;

    pthread_t th = srv->worker_thread;
    srv->running = false;
    pthread_mutex_unlock(&srv->state_lock);

    pthread_join(th, NULL);

    pthread_mutex_lock(&srv->state_lock);
    for (size_t i = 0; i < srv->max_clients; ++i) {
        close_client(srv, &srv->clients[i]);
    }
    if (srv->epoll_fd >= 0) {
        close(srv->epoll_fd);
        srv->epoll_fd = -1;
    }
    if (srv->stop_efd >= 0) {
        close(srv->stop_efd);
        srv->stop_efd = -1;
    }
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    unlink(srv->cfg.socket_path);
    pthread_mutex_unlock(&srv->state_lock);
}
