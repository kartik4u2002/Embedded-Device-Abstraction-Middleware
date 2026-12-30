#ifndef EDM_ADAPTERS_H
#define EDM_ADAPTERS_H

#include "../core/common/edm_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register all built-in device interface adapters (IIO, V4L2, TTY, Virtual Char).
 */
edm_err_t edm_adapters_register_all(void);

#ifdef __cplusplus
}
#endif

#endif /* EDM_ADAPTERS_H */
