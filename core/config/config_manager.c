#include "config_manager.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void edm_config_set_defaults(edm_daemon_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));

    cfg->enable_iio = true;
    cfg->enable_v4l2 = true;
    cfg->enable_tty = true;
    cfg->enable_virtual_char = true;
    cfg->event_queue_capacity = EDM_DEFAULT_EVENT_CAP;

    snprintf(cfg->ipc_socket_path, sizeof(cfg->ipc_socket_path), "/tmp/edm-daemon.sock");
    cfg->ipc_socket_mode = 0660;
    snprintf(cfg->db_path, sizeof(cfg->db_path), "/tmp/edm-daemon.db");
    cfg->log_level = EDM_LOG_INFO;

    cfg->default_policy.monitor_interval_ms = 2000;
    cfg->default_policy.comm_timeout_ms = 1000;
    cfg->default_policy.recovery_enabled = true;
    cfg->default_policy.max_retry_attempts = 3;
    cfg->default_policy.recovery_base_backoff_ms = 500;
    cfg->default_policy.recovery_max_backoff_ms = 10000;
    cfg->default_policy.recovery_jitter_pct = 20;
    cfg->default_policy.fault_threshold = 3;
}

edm_err_t edm_config_validate_device_policy(const edm_device_policy_config_t *policy)
{
    if (!policy) {
        return EDM_ERR_INVALID_ARG;
    }
    if (policy->monitor_interval_ms < 100 || policy->monitor_interval_ms > 3600000) {
        return EDM_ERR_CONFIG;
    }
    if (policy->comm_timeout_ms < 10 || policy->comm_timeout_ms > 60000) {
        return EDM_ERR_CONFIG;
    }
    if (policy->max_retry_attempts > 20) {
        return EDM_ERR_CONFIG;
    }
    if (policy->recovery_base_backoff_ms < 50 ||
        policy->recovery_max_backoff_ms < policy->recovery_base_backoff_ms ||
        policy->recovery_max_backoff_ms > 300000) {
        return EDM_ERR_CONFIG;
    }
    if (policy->recovery_jitter_pct > 50) {
        return EDM_ERR_CONFIG;
    }
    if (policy->fault_threshold == 0 || policy->fault_threshold > 100) {
        return EDM_ERR_CONFIG;
    }
    return EDM_OK;
}

edm_err_t edm_config_validate_daemon(const edm_daemon_config_t *cfg)
{
    if (!cfg) {
        return EDM_ERR_INVALID_ARG;
    }
    if (cfg->event_queue_capacity < 16 || cfg->event_queue_capacity > 65536) {
        return EDM_ERR_CONFIG;
    }
    if (cfg->ipc_socket_path[0] == '\0' || cfg->db_path[0] == '\0') {
        return EDM_ERR_CONFIG;
    }
    if ((cfg->ipc_socket_mode & ~0777u) != 0) {
        return EDM_ERR_CONFIG;
    }
    return edm_config_validate_device_policy(&cfg->default_policy);
}

static char *trim_whitespace(char *s)
{
    char *end;
    while (*s && isspace((unsigned char)*s)) {
        ++s;
    }
    if (*s == '\0') {
        return s;
    }
    end = s + strlen(s) - 1;
    while (end > s && isspace((unsigned char)*end)) {
        *end-- = '\0';
    }
    return s;
}

static bool parse_bool(const char *val, bool *out)
{
    if (strcmp(val, "true") == 0 || strcmp(val, "1") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(val, "false") == 0 || strcmp(val, "0") == 0) {
        *out = false;
        return true;
    }
    return false;
}

edm_err_t edm_config_load_file(const char *path, edm_daemon_config_t *out_cfg)
{
    FILE *fp;
    char line[512];
    edm_daemon_config_t tmp;

    if (!path || !out_cfg) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_config_set_defaults(&tmp);

    fp = fopen(path, "r");
    if (!fp) {
        return EDM_ERR_IO;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *eq;
        char *key;
        char *val;
        char *trimmed = trim_whitespace(line);

        if (trimmed[0] == '\0' || trimmed[0] == '#' || trimmed[0] == '[' ) {
            continue;
        }
        eq = strchr(trimmed, '=');
        if (!eq) {
            fclose(fp);
            return EDM_ERR_CONFIG;
        }
        *eq = '\0';
        key = trim_whitespace(trimmed);
        val = trim_whitespace(eq + 1);

        if (strcmp(key, "ipc_socket_path") == 0) {
            snprintf(tmp.ipc_socket_path, sizeof(tmp.ipc_socket_path), "%s", val);
        } else if (strcmp(key, "db_path") == 0) {
            snprintf(tmp.db_path, sizeof(tmp.db_path), "%s", val);
        } else if (strcmp(key, "ipc_socket_mode") == 0) {
            tmp.ipc_socket_mode = (uint32_t)strtoul(val, NULL, 8);
        } else if (strcmp(key, "event_queue_capacity") == 0) {
            tmp.event_queue_capacity = (uint32_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "enable_iio") == 0) {
            if (!parse_bool(val, &tmp.enable_iio)) { fclose(fp); return EDM_ERR_CONFIG; }
        } else if (strcmp(key, "enable_v4l2") == 0) {
            if (!parse_bool(val, &tmp.enable_v4l2)) { fclose(fp); return EDM_ERR_CONFIG; }
        } else if (strcmp(key, "enable_tty") == 0) {
            if (!parse_bool(val, &tmp.enable_tty)) { fclose(fp); return EDM_ERR_CONFIG; }
        } else if (strcmp(key, "enable_virtual_char") == 0) {
            if (!parse_bool(val, &tmp.enable_virtual_char)) { fclose(fp); return EDM_ERR_CONFIG; }
        } else if (strcmp(key, "monitor_interval_ms") == 0) {
            tmp.default_policy.monitor_interval_ms = (uint32_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "comm_timeout_ms") == 0) {
            tmp.default_policy.comm_timeout_ms = (uint32_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "recovery_enabled") == 0) {
            if (!parse_bool(val, &tmp.default_policy.recovery_enabled)) { fclose(fp); return EDM_ERR_CONFIG; }
        } else if (strcmp(key, "max_retry_attempts") == 0) {
            tmp.default_policy.max_retry_attempts = (uint32_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "recovery_base_backoff_ms") == 0) {
            tmp.default_policy.recovery_base_backoff_ms = (uint32_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "recovery_max_backoff_ms") == 0) {
            tmp.default_policy.recovery_max_backoff_ms = (uint32_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "recovery_jitter_pct") == 0) {
            tmp.default_policy.recovery_jitter_pct = (uint8_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "fault_threshold") == 0) {
            tmp.default_policy.fault_threshold = (uint32_t)strtoul(val, NULL, 10);
        } else if (strcmp(key, "log_level") == 0) {
            if (strcmp(val, "DEBUG") == 0) tmp.log_level = EDM_LOG_DEBUG;
            else if (strcmp(val, "INFO") == 0) tmp.log_level = EDM_LOG_INFO;
            else if (strcmp(val, "WARN") == 0) tmp.log_level = EDM_LOG_WARN;
            else if (strcmp(val, "ERROR") == 0) tmp.log_level = EDM_LOG_ERROR;
            else if (strcmp(val, "FATAL") == 0) tmp.log_level = EDM_LOG_FATAL;
            else { fclose(fp); return EDM_ERR_CONFIG; }
        }
    }

    fclose(fp);
    if (edm_config_validate_daemon(&tmp) != EDM_OK) {
        return EDM_ERR_CONFIG;
    }

    *out_cfg = tmp;
    return EDM_OK;
}
