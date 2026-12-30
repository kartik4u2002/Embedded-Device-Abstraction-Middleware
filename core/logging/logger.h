#ifndef EDM_LOGGER_H
#define EDM_LOGGER_H

#include "../common/edm_errors.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file logger.h
 * @brief Thread-safe structured logging and diagnostics facility.
 */

typedef enum {
    EDM_LOG_DEBUG = 0,
    EDM_LOG_INFO,
    EDM_LOG_WARN,
    EDM_LOG_ERROR,
    EDM_LOG_FATAL
} edm_log_level_t;

typedef struct {
    edm_log_level_t min_level;
    bool log_to_stderr;
    bool json_format;
    const char *log_file_path; /**< NULL disables file logging */
} edm_logger_config_t;

edm_err_t edm_logger_init(const edm_logger_config_t *config);
void edm_logger_shutdown(void);
void edm_logger_set_level(edm_log_level_t level);

void edm_log_write(edm_log_level_t level,
                   const char *module,
                   const char *device_id,
                   edm_err_t err_code,
                   const char *file,
                   int line,
                   const char *fmt,
                   ...);

#define EDM_LOG(level, module, device_id, err_code, ...) \
    edm_log_write((level), (module), (device_id), (err_code), __FILE__, __LINE__, __VA_ARGS__)

#define EDM_LOG_INFO(module, device_id, ...) \
    EDM_LOG(EDM_LOG_INFO, (module), (device_id), EDM_OK, __VA_ARGS__)

#define EDM_LOG_WARN(module, device_id, err_code, ...) \
    EDM_LOG(EDM_LOG_WARN, (module), (device_id), (err_code), __VA_ARGS__)

#define EDM_LOG_ERR(module, device_id, err_code, ...) \
    EDM_LOG(EDM_LOG_ERROR, (module), (device_id), (err_code), __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* EDM_LOGGER_H */
