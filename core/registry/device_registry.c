#include "device_registry.h"
#include "../logging/logger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct edm_device_registry {
    pthread_mutex_t lock;
    pthread_cond_t drain_cond;
    edm_device_record_t **records;
    size_t count;
    size_t capacity;
    size_t live_allocations;
    bool destroying;
};

static int find_slot_unlocked(const edm_device_registry_t *reg, const char *device_id)
{
    for (size_t i = 0; i < reg->count; ++i) {
        if (strcmp(reg->records[i]->device_id, device_id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void free_device_record(edm_device_record_t *dev)
{
    if (!dev) {
        return;
    }
    if (dev->adapter && dev->adapter->ops && dev->adapter->ops->destroy) {
        dev->adapter->ops->destroy(dev);
    }
    pthread_mutex_destroy(&dev->lock);
    free(dev);
}

edm_err_t edm_registry_create(size_t max_devices, edm_device_registry_t **out_reg)
{
    if (max_devices == 0 || !out_reg) {
        return EDM_ERR_INVALID_ARG;
    }

    edm_device_registry_t *reg = calloc(1, sizeof(*reg));
    if (!reg) {
        return EDM_ERR_NO_MEM;
    }

    reg->records = calloc(max_devices, sizeof(edm_device_record_t *));
    if (!reg->records) {
        free(reg);
        return EDM_ERR_NO_MEM;
    }

    if (pthread_mutex_init(&reg->lock, NULL) != 0) {
        free(reg->records);
        free(reg);
        return EDM_ERR_INTERNAL;
    }

    if (pthread_cond_init(&reg->drain_cond, NULL) != 0) {
        pthread_mutex_destroy(&reg->lock);
        free(reg->records);
        free(reg);
        return EDM_ERR_INTERNAL;
    }

    reg->capacity = max_devices;
    reg->count = 0;
    reg->live_allocations = 0;
    reg->destroying = false;

    *out_reg = reg;
    return EDM_OK;
}

void edm_registry_destroy(edm_device_registry_t *reg)
{
    if (!reg) {
        return;
    }

    pthread_mutex_lock(&reg->lock);
    reg->destroying = true;

    /* Detach all remaining records and release the registry's table reference. */
    while (reg->count > 0) {
        edm_device_record_t *dev = reg->records[reg->count - 1];
        reg->records[reg->count - 1] = NULL;
        --reg->count;

        if (dev->ref_count > 0) {
            --dev->ref_count;
        }
        if (dev->ref_count == 0) {
            --reg->live_allocations;
            pthread_mutex_unlock(&reg->lock);
            free_device_record(dev);
            pthread_mutex_lock(&reg->lock);
        }
    }

    /* Wait for any external callers holding find_device() references to release them. */
    while (reg->live_allocations > 0) {
        pthread_cond_wait(&reg->drain_cond, &reg->lock);
    }

    pthread_mutex_unlock(&reg->lock);

    pthread_cond_destroy(&reg->drain_cond);
    pthread_mutex_destroy(&reg->lock);
    free(reg->records);
    free(reg);
}

edm_err_t register_device(edm_device_registry_t *reg, const edm_device_record_t *initial_info)
{
    if (!reg || !initial_info || initial_info->device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&reg->lock);

    if (reg->destroying) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_INVALID_STATE;
    }

    if (find_slot_unlocked(reg, initial_info->device_id) >= 0) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_ALREADY_EXISTS;
    }

    if (reg->count >= reg->capacity) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_NO_MEM;
    }

    edm_device_record_t *rec = calloc(1, sizeof(*rec));
    if (!rec) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_NO_MEM;
    }

    *rec = *initial_info;
    rec->adapter_ctx = NULL;
    if (pthread_mutex_init(&rec->lock, NULL) != 0) {
        free(rec);
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_INTERNAL;
    }

    edm_timestamp_t now = edm_timestamp_now();
    if (rec->discovered_at.wall_ms == 0) {
        rec->discovered_at = now;
    }
    if (rec->last_event_at.wall_ms == 0) {
        rec->last_event_at = now;
    }
    rec->ref_count = 1; /* Registry table owns the initial reference. */

    reg->records[reg->count++] = rec;
    ++reg->live_allocations;

    pthread_mutex_unlock(&reg->lock);

    EDM_LOG_INFO("registry", rec->device_id,
                 "Registered device name=%s type=%s path=%s",
                 rec->name, edm_device_type_str(rec->type), rec->dev_path);
    return EDM_OK;
}

edm_err_t unregister_device(edm_device_registry_t *reg, const char *device_id)
{
    if (!reg || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&reg->lock);

    int idx = find_slot_unlocked(reg, device_id);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_NOT_FOUND;
    }

    edm_device_record_t *dev = reg->records[idx];
    for (size_t i = (size_t)idx; i + 1 < reg->count; ++i) {
        reg->records[i] = reg->records[i + 1];
    }
    reg->records[reg->count - 1] = NULL;
    --reg->count;

    bool should_free = false;
    if (dev->ref_count > 0) {
        --dev->ref_count;
    }
    if (dev->ref_count == 0) {
        --reg->live_allocations;
        should_free = true;
        pthread_cond_broadcast(&reg->drain_cond);
    }

    pthread_mutex_unlock(&reg->lock);

    EDM_LOG_INFO("registry", device_id, "Unregistered device (deferred_free=%s)",
                 should_free ? "false" : "true");

    if (should_free) {
        free_device_record(dev);
    }
    return EDM_OK;
}

edm_err_t find_device(edm_device_registry_t *reg,
                      const char *device_id,
                      edm_device_record_t **out_dev)
{
    if (!reg || !device_id || device_id[0] == '\0' || !out_dev) {
        return EDM_ERR_INVALID_ARG;
    }

    *out_dev = NULL;
    pthread_mutex_lock(&reg->lock);

    if (reg->destroying) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_INVALID_STATE;
    }

    int idx = find_slot_unlocked(reg, device_id);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_NOT_FOUND;
    }

    edm_device_record_t *dev = reg->records[idx];
    ++dev->ref_count;
    *out_dev = dev;

    pthread_mutex_unlock(&reg->lock);
    return EDM_OK;
}

void edm_registry_release_device(edm_device_registry_t *reg, edm_device_record_t *dev)
{
    if (!reg || !dev) {
        return;
    }

    bool should_free = false;
    pthread_mutex_lock(&reg->lock);

    if (dev->ref_count > 0) {
        --dev->ref_count;
    }
    if (dev->ref_count == 0) {
        --reg->live_allocations;
        should_free = true;
        pthread_cond_broadcast(&reg->drain_cond);
    }

    pthread_mutex_unlock(&reg->lock);

    if (should_free) {
        free_device_record(dev);
    }
}

edm_err_t list_devices(edm_device_registry_t *reg,
                       edm_device_snapshot_t *out_list,
                       size_t max_items,
                       size_t *out_count)
{
    if (!reg || !out_count) {
        return EDM_ERR_INVALID_ARG;
    }
    if (max_items > 0 && !out_list) {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&reg->lock);

    if (!out_list && max_items == 0) {
        *out_count = reg->count;
        pthread_mutex_unlock(&reg->lock);
        return EDM_OK;
    }

    size_t to_copy = (reg->count < max_items) ? reg->count : max_items;
    for (size_t i = 0; i < to_copy; ++i) {
        edm_device_record_t *rec = reg->records[i];
        edm_device_snapshot_t *snap = &out_list[i];

        pthread_mutex_lock(&rec->lock);
        memset(snap, 0, sizeof(*snap));
        snprintf(snap->device_id, sizeof(snap->device_id), "%s", rec->device_id);
        snprintf(snap->name, sizeof(snap->name), "%s", rec->name);
        snap->type = rec->type;
        snap->iface = rec->iface;
        snprintf(snap->dev_path, sizeof(snap->dev_path), "%s", rec->dev_path);
        snprintf(snap->sysfs_path, sizeof(snap->sysfs_path), "%s", rec->sysfs_path);
        snprintf(snap->vendor, sizeof(snap->vendor), "%s", rec->vendor);
        snprintf(snap->model, sizeof(snap->model), "%s", rec->model);
        snap->capabilities = rec->capabilities;
        snap->state = rec->state;
        snap->available = rec->available;
        snap->health = rec->health;
        snap->last_comm_at = rec->last_comm_at;
        snap->last_event_at = rec->last_event_at;
        snap->comm_success_count = rec->comm_success_count;
        snap->comm_failure_count = rec->comm_failure_count;
        snap->consecutive_failures = rec->consecutive_failures;
        snap->last_latency_us = rec->last_latency_us;
        pthread_mutex_unlock(&rec->lock);
    }

    *out_count = to_copy;
    pthread_mutex_unlock(&reg->lock);
    return EDM_OK;
}

edm_err_t update_device_status(edm_device_registry_t *reg,
                               const char *device_id,
                               edm_lifecycle_state_t state,
                               bool available,
                               edm_health_status_t health)
{
    if (!reg || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&reg->lock);

    int idx = find_slot_unlocked(reg, device_id);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_NOT_FOUND;
    }

    edm_device_record_t *rec = reg->records[idx];
    pthread_mutex_lock(&rec->lock);
    rec->state = state;
    rec->available = available;
    rec->health = health;
    rec->last_event_at = edm_timestamp_now();
    pthread_mutex_unlock(&rec->lock);

    pthread_mutex_unlock(&reg->lock);
    return EDM_OK;
}

edm_err_t update_device_capabilities(edm_device_registry_t *reg,
                                     const char *device_id,
                                     uint32_t capabilities)
{
    if (!reg || !device_id || device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&reg->lock);

    int idx = find_slot_unlocked(reg, device_id);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_NOT_FOUND;
    }

    edm_device_record_t *rec = reg->records[idx];
    pthread_mutex_lock(&rec->lock);
    rec->capabilities = capabilities;
    rec->last_event_at = edm_timestamp_now();
    pthread_mutex_unlock(&rec->lock);

    pthread_mutex_unlock(&reg->lock);
    return EDM_OK;
}

edm_err_t edm_registry_reconnect_if_disconnected(edm_device_registry_t *reg,
                                                 const edm_device_record_t *updated_info)
{
    if (!reg || !updated_info || updated_info->device_id[0] == '\0') {
        return EDM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&reg->lock);

    int idx = find_slot_unlocked(reg, updated_info->device_id);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_NOT_FOUND;
    }

    edm_device_record_t *rec = reg->records[idx];
    pthread_mutex_lock(&rec->lock);
    if (rec->state != EDM_STATE_DISCONNECTED && rec->available) {
        pthread_mutex_unlock(&rec->lock);
        pthread_mutex_unlock(&reg->lock);
        return EDM_ERR_ALREADY_EXISTS;
    }

    snprintf(rec->dev_path, sizeof(rec->dev_path), "%s", updated_info->dev_path);
    snprintf(rec->sysfs_path, sizeof(rec->sysfs_path), "%s", updated_info->sysfs_path);
    snprintf(rec->vendor, sizeof(rec->vendor), "%s", updated_info->vendor);
    snprintf(rec->model, sizeof(rec->model), "%s", updated_info->model);
    rec->state = EDM_STATE_DISCOVERED;
    rec->available = true;
    rec->health = EDM_HEALTH_UNKNOWN;
    rec->consecutive_failures = 0;
    rec->last_event_at = edm_timestamp_now();
    pthread_mutex_unlock(&rec->lock);

    pthread_mutex_unlock(&reg->lock);

    EDM_LOG_INFO("registry", updated_info->device_id,
                 "Reconnected device path=%s", updated_info->dev_path);
    return EDM_OK;
}

size_t edm_registry_count(edm_device_registry_t *reg)
{
    if (!reg) {
        return 0;
    }
    pthread_mutex_lock(&reg->lock);
    size_t c = reg->count;
    pthread_mutex_unlock(&reg->lock);
    return c;
}
