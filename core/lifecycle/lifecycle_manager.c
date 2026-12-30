#include "lifecycle_manager.h"
#include "../abstraction/device_abstraction.h"
#include "../events/event_engine.h"
#include "../logging/logger.h"
#include "../registry/device_registry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool edm_lifecycle_is_valid_transition(edm_lifecycle_state_t from,
                                       edm_lifecycle_state_t to)
{
    if (from == to) {
        return false;
    }

    switch (from) {
    case EDM_STATE_NOT_DISCOVERED:
        return (to == EDM_STATE_DISCOVERED);

    case EDM_STATE_DISCOVERED:
        return (to == EDM_STATE_INITIALIZING ||
                to == EDM_STATE_ERROR ||
                to == EDM_STATE_DISCONNECTED);

    case EDM_STATE_INITIALIZING:
        return (to == EDM_STATE_READY ||
                to == EDM_STATE_ERROR ||
                to == EDM_STATE_DISCONNECTED);

    case EDM_STATE_READY:
        return (to == EDM_STATE_ACTIVE ||
                to == EDM_STATE_INITIALIZING ||
                to == EDM_STATE_ERROR ||
                to == EDM_STATE_DISCONNECTED);

    case EDM_STATE_ACTIVE:
        return (to == EDM_STATE_READY ||
                to == EDM_STATE_INITIALIZING ||
                to == EDM_STATE_ERROR ||
                to == EDM_STATE_DISCONNECTED);

    case EDM_STATE_ERROR:
        return (to == EDM_STATE_INITIALIZING ||
                to == EDM_STATE_READY ||
                to == EDM_STATE_DISCONNECTED);

    case EDM_STATE_DISCONNECTED:
        return (to == EDM_STATE_DISCOVERED);

    default:
        return false;
    }
}

static void publish_lifecycle_event(edm_event_engine_t *events,
                                    const char *device_id,
                                    edm_lifecycle_state_t from,
                                    edm_lifecycle_state_t to,
                                    const char *reason)
{
    if (!events) {
        return;
    }

    edm_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = EDM_EVT_STATE_CHANGED;
    evt.severity = (to == EDM_STATE_ERROR || to == EDM_STATE_DISCONNECTED)
                       ? EDM_SEV_WARNING
                       : EDM_SEV_INFO;
    evt.timestamp = edm_timestamp_now();
    snprintf(evt.device_id, sizeof(evt.device_id), "%s", device_id);
    snprintf(evt.message, sizeof(evt.message), "%s -> %s%s%s",
             edm_lifecycle_state_str(from),
             edm_lifecycle_state_str(to),
             (reason && reason[0] != '\0') ? ": " : "",
             (reason && reason[0] != '\0') ? reason : "");

    edm_event_engine_publish(events, &evt);

    /* Emit domain milestone events when reaching key lifecycle stages. */
    edm_event_type_t milestone = EDM_EVT_NONE;
    if (to == EDM_STATE_READY && from == EDM_STATE_INITIALIZING) {
        milestone = EDM_EVT_DEVICE_INITIALIZED;
    } else if (to == EDM_STATE_ACTIVE) {
        milestone = EDM_EVT_DEVICE_ACTIVATED;
    } else if (to == EDM_STATE_DISCONNECTED) {
        milestone = EDM_EVT_DEVICE_DISCONNECTED;
    }

    if (milestone != EDM_EVT_NONE) {
        evt.type = milestone;
        edm_event_engine_publish(events, &evt);
    }
}

edm_err_t edm_lifecycle_transition(edm_device_registry_t *registry,
                                   edm_event_engine_t *events,
                                   const char *device_id,
                                   edm_lifecycle_state_t target_state,
                                   const char *reason)
{
    if (!registry || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    edm_device_record_t *dev = NULL;
    edm_err_t err = find_device(registry, device_id, &dev);
    if (err != EDM_OK) {
        return err;
    }

    pthread_mutex_lock(&dev->lock);
    edm_lifecycle_state_t prev = dev->state;
    if (!edm_lifecycle_is_valid_transition(prev, target_state)) {
        pthread_mutex_unlock(&dev->lock);
        edm_registry_release_device(registry, dev);
        EDM_LOG_WARN("lifecycle", device_id, EDM_ERR_INVALID_STATE,
                     "Rejected invalid FSM transition %s -> %s (%s)",
                     edm_lifecycle_state_str(prev),
                     edm_lifecycle_state_str(target_state),
                     reason ? reason : "-");
        return EDM_ERR_INVALID_STATE;
    }

    dev->state = target_state;
    if (target_state == EDM_STATE_DISCONNECTED) {
        dev->available = false;
        dev->health = EDM_HEALTH_OFFLINE;
    } else if (target_state == EDM_STATE_ERROR) {
        dev->available = false;
        dev->health = EDM_HEALTH_CRITICAL;
    } else if (target_state == EDM_STATE_DISCOVERED ||
               target_state == EDM_STATE_READY ||
               target_state == EDM_STATE_ACTIVE) {
        dev->available = true;
    }
    dev->last_event_at = edm_timestamp_now();
    pthread_mutex_unlock(&dev->lock);

    edm_registry_release_device(registry, dev);

    EDM_LOG_INFO("lifecycle", device_id, "State %s -> %s (%s)",
                 edm_lifecycle_state_str(prev),
                 edm_lifecycle_state_str(target_state),
                 reason ? reason : "-");

    publish_lifecycle_event(events, device_id, prev, target_state, reason);
    return EDM_OK;
}

edm_err_t edm_lifecycle_activate_device(edm_device_registry_t *registry,
                                        edm_event_engine_t *events,
                                        const char *device_id)
{
    if (!registry || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    edm_err_t err = edm_lifecycle_transition(registry, events, device_id,
                                             EDM_STATE_INITIALIZING, "begin initialization");
    if (err != EDM_OK) {
        return err;
    }

    edm_device_record_t *dev = NULL;
    err = find_device(registry, device_id, &dev);
    if (err != EDM_OK) {
        return err;
    }

    err = edm_device_op_initialize(dev);
    if (err == EDM_OK) {
        err = edm_device_op_open(dev);
    }

    edm_registry_release_device(registry, dev);

    if (err != EDM_OK) {
        edm_lifecycle_transition(registry, events, device_id,
                                 EDM_STATE_ERROR, edm_strerror(err));
        if (events) {
            edm_event_t fevt;
            memset(&fevt, 0, sizeof(fevt));
            fevt.type = EDM_EVT_DEVICE_FAILURE;
            fevt.severity = EDM_SEV_ERROR;
            fevt.fault_type = EDM_FAULT_INIT_FAILURE;
            fevt.error_code = err;
            snprintf(fevt.device_id, sizeof(fevt.device_id), "%s", device_id);
            snprintf(fevt.message, sizeof(fevt.message),
                     "Device initialization/open failed: %s", edm_strerror(err));
            edm_event_engine_publish(events, &fevt);
        }
        return err;
    }

    err = edm_lifecycle_transition(registry, events, device_id,
                                     EDM_STATE_READY, "adapter initialized and opened");
    if (err != EDM_OK) {
        return err;
    }

    return edm_lifecycle_transition(registry, events, device_id,
                                    EDM_STATE_ACTIVE, "device activated");
}

void edm_lifecycle_shutdown_all(edm_device_registry_t *registry)
{
    if (!registry) {
        return;
    }

    edm_device_snapshot_t snaps[EDM_MAX_DEVICES];
    size_t count = 0;
    if (list_devices(registry, snaps, EDM_MAX_DEVICES, &count) != EDM_OK) {
        return;
    }

    for (size_t i = 0; i < count; ++i) {
        edm_device_record_t *dev = NULL;
        if (find_device(registry, snaps[i].device_id, &dev) == EDM_OK) {
            (void)edm_device_op_close(dev);
            edm_registry_release_device(registry, dev);
        }
    }
}
