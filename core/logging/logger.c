#include "logger.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static struct {
    pthread_mutex_t lock;
    bool initialized;
    edm_log_level_t min_level;
    bool log_to_stderr;
    bool json_format;
    FILE *file_fp;
} g_logger = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .initialized = false,
    .min_level = EDM_LOG_INFO,
    .log_to_stderr = true,
    .json_format = false,
    .file_fp = NULL
};

static const char *level_str(edm_log_level_t level)
{
    switch (level) {
    case EDM_LOG_DEBUG: return "DEBUG";
    case EDM_LOG_INFO:  return "INFO";
    case EDM_LOG_WARN:  return "WARN";
    case EDM_LOG_ERROR: return "ERROR";
    case EDM_LOG_FATAL: return "FATAL";
    default:            return "UNKNOWN";
    }
}

static void format_utc_timestamp(char *buf, size_t len)
{
    struct timespec ts = {0, 0};
    struct tm utc_tm;

    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &utc_tm);

    long ms = (ts.tv_nsec >= 0) ? ((ts.tv_nsec / 1000000L) % 1000L) : 0L;
    snprintf(buf, len, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ",
             (utc_tm.tm_year + 1900) % 10000,
             (utc_tm.tm_mon + 1) % 100,
             utc_tm.tm_mday % 100,
             utc_tm.tm_hour % 100,
             utc_tm.tm_min % 100,
             utc_tm.tm_sec % 100,
             ms);
}

static void write_json_escaped(FILE *fp, const char *s)
{
    if (!s) {
        return;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        switch (*p) {
        case '"':  fputs("\\\"", fp); break;
        case '\\': fputs("\\\\", fp); break;
        case '\n': fputs("\\n", fp); break;
        case '\r': fputs("\\r", fp); break;
        case '\t': fputs("\\t", fp); break;
        default:
            if (*p < 0x20) {
                fprintf(fp, "\\u%04x", (unsigned int)*p);
            } else {
                fputc(*p, fp);
            }
            break;
        }
    }
}

edm_err_t edm_logger_init(const edm_logger_config_t *config)
{
    if (!config) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&g_logger.lock);

    if (g_logger.file_fp) {
        fclose(g_logger.file_fp);
        g_logger.file_fp = NULL;
    }

    g_logger.min_level = config->min_level;
    g_logger.log_to_stderr = config->log_to_stderr;
    g_logger.json_format = config->json_format;

    if (config->log_file_path && config->log_file_path[0] != '\0') {
        g_logger.file_fp = fopen(config->log_file_path, "a");
        if (!g_logger.file_fp) {
            pthread_mutex_unlock(&g_logger.lock);
            return EDM_ERR_IO;
        }
    }

    g_logger.initialized = true;
    pthread_mutex_unlock(&g_logger.lock);
    return EDM_OK;
}

void edm_logger_shutdown(void)
{
    pthread_mutex_lock(&g_logger.lock);
    if (g_logger.file_fp) {
        fflush(g_logger.file_fp);
        fclose(g_logger.file_fp);
        g_logger.file_fp = NULL;
    }
    g_logger.initialized = false;
    g_logger.min_level = EDM_LOG_INFO;
    g_logger.log_to_stderr = true;
    g_logger.json_format = false;
    pthread_mutex_unlock(&g_logger.lock);
}

void edm_logger_set_level(edm_log_level_t level)
{
    pthread_mutex_lock(&g_logger.lock);
    g_logger.min_level = level;
    pthread_mutex_unlock(&g_logger.lock);
}

static void emit_line(FILE *fp,
                      bool json_format,
                      const char *ts,
                      edm_log_level_t level,
                      const char *module,
                      const char *device_id,
                      edm_err_t err_code,
                      const char *file,
                      int line,
                      const char *msg)
{
    const char *mod = module ? module : "core";
    const char *dev = (device_id && device_id[0] != '\0') ? device_id : "-";

    if (json_format) {
        fputs("{\"ts\":\"", fp);
        write_json_escaped(fp, ts);
        fprintf(fp, "\",\"level\":\"%s\",\"module\":\"", level_str(level));
        write_json_escaped(fp, mod);
        fputs("\",\"device_id\":\"", fp);
        write_json_escaped(fp, dev);
        fprintf(fp, "\",\"err_code\":%d,\"err\":\"%s\",\"src\":\"%s:%d\",\"msg\":\"",
                (int)err_code, edm_strerror(err_code), file ? file : "?", line);
        write_json_escaped(fp, msg);
        fputs("\"}\n", fp);
    } else {
        fprintf(fp, "%s [%-5s] [%-14s] dev=%s err=%d(%s) (%s:%d): %s\n",
                ts, level_str(level), mod, dev,
                (int)err_code, edm_strerror(err_code),
                file ? file : "?", line, msg);
    }

    if (level >= EDM_LOG_WARN || fp != stderr) {
        fflush(fp);
    }
}

void edm_log_write(edm_log_level_t level,
                   const char *module,
                   const char *device_id,
                   edm_err_t err_code,
                   const char *file,
                   int line,
                   const char *fmt,
                   ...)
{
    char ts_buf[64];
    char msg_buf[1024];
    va_list args;

    pthread_mutex_lock(&g_logger.lock);
    if (level < g_logger.min_level) {
        pthread_mutex_unlock(&g_logger.lock);
        return;
    }

    format_utc_timestamp(ts_buf, sizeof(ts_buf));

    va_start(args, fmt);
    vsnprintf(msg_buf, sizeof(msg_buf), fmt ? fmt : "", args);
    va_end(args);

    if (g_logger.log_to_stderr || !g_logger.initialized) {
        emit_line(stderr, g_logger.json_format, ts_buf, level,
                  module, device_id, err_code, file, line, msg_buf);
    }
    if (g_logger.file_fp) {
        emit_line(g_logger.file_fp, g_logger.json_format, ts_buf, level,
                  module, device_id, err_code, file, line, msg_buf);
    }

    pthread_mutex_unlock(&g_logger.lock);
}
