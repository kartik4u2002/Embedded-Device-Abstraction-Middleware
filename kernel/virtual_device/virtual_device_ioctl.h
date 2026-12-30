#ifndef EDM_VIRTUAL_DEVICE_IOCTL_H
#define EDM_VIRTUAL_DEVICE_IOCTL_H

#include <linux/ioctl.h>
#include <linux/types.h>

/**
 * @file virtual_device_ioctl.h
 * @brief Shared kernel-to-userspace IOCTL ABI for /dev/embedded_virtual_device.
 */

#define EDM_VDEV_IOC_MAGIC 'E'

#define EDM_VDEV_FAULT_NONE        0u
#define EDM_VDEV_FAULT_READ_EIO    1u
#define EDM_VDEV_FAULT_WRITE_EIO   2u
#define EDM_VDEV_FAULT_TIMEOUT     3u
#define EDM_VDEV_FAULT_OFFLINE     4u

struct edm_vdev_status {
    __u32 online;
    __u32 fault_mode;
    __s32 last_reading;
    __u32 sample_rate_hz;
    __u64 read_count;
    __u64 write_count;
    __u64 error_count;
};

struct edm_vdev_config {
    __u32 sample_rate_hz;
    __s32 base_value;
    __u32 noise_amplitude;
};

struct edm_vdev_fault_cfg {
    __u32 fault_mode;
    __u32 inject_delay_ms;
};

#define EDM_VDEV_IOC_GET_STATUS   _IOR(EDM_VDEV_IOC_MAGIC, 1, struct edm_vdev_status)
#define EDM_VDEV_IOC_SET_CONFIG   _IOW(EDM_VDEV_IOC_MAGIC, 2, struct edm_vdev_config)
#define EDM_VDEV_IOC_RESET        _IO(EDM_VDEV_IOC_MAGIC,  3)
#define EDM_VDEV_IOC_INJECT_FAULT _IOW(EDM_VDEV_IOC_MAGIC, 4, struct edm_vdev_fault_cfg)

#endif /* EDM_VIRTUAL_DEVICE_IOCTL_H */
