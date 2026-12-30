#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/random.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/wait.h>

#include "virtual_device_ioctl.h"

#define EDM_DEVICE_NAME "embedded_virtual_device"
#define EDM_CLASS_NAME  "embedded_virtual"
#define EDM_MAX_IO_BUF  128

struct edm_vdev_state {
	dev_t dev_num;
	struct cdev cdev;
	struct class *dev_class;
	struct device *device;
	struct mutex lock;
	wait_queue_head_t waitq;

	bool online;
	u32 fault_mode;
	u32 inject_delay_ms;
	u32 sample_rate_hz;
	s32 base_value;
	u32 noise_amplitude;
	s32 last_reading;

	u64 read_count;
	u64 write_count;
	u64 error_count;
	char last_write_buf[EDM_MAX_IO_BUF];
};

static struct edm_vdev_state g_vdev;

static s32 generate_virtual_reading_locked(void)
{
	s32 reading = g_vdev.base_value;

	if (g_vdev.noise_amplitude > 0) {
		u32 span = (g_vdev.noise_amplitude * 2U) + 1U;
		u32 rnd = get_random_u32() % span;
		reading += (s32)rnd - (s32)g_vdev.noise_amplitude;
	}

	g_vdev.last_reading = reading;
	return reading;
}

static int vdev_open(struct inode *inode, struct file *filp)
{
	(void)inode;
	filp->private_data = &g_vdev;
	pr_info("device opened\n");
	return 0;
}

static int vdev_release(struct inode *inode, struct file *filp)
{
	(void)inode;
	(void)filp;
	pr_info("device closed\n");
	return 0;
}

static ssize_t vdev_read(struct file *filp, char __user *buf, size_t len, loff_t *ppos)
{
	char kbuf[64];
	int klen;
	size_t to_copy;
	u32 delay_ms = 0;
	s32 reading;

	(void)filp;
	(void)ppos;

	if (len == 0)
		return 0;

	if (mutex_lock_interruptible(&g_vdev.lock))
		return -ERESTARTSYS;

	if (!g_vdev.online || g_vdev.fault_mode == EDM_VDEV_FAULT_OFFLINE) {
		g_vdev.error_count++;
		mutex_unlock(&g_vdev.lock);
		return -ENODEV;
	}

	if (g_vdev.fault_mode == EDM_VDEV_FAULT_READ_EIO) {
		g_vdev.error_count++;
		mutex_unlock(&g_vdev.lock);
		pr_warn("injected read EIO fault\n");
		return -EIO;
	}

	if (g_vdev.fault_mode == EDM_VDEV_FAULT_TIMEOUT) {
		delay_ms = g_vdev.inject_delay_ms;
		mutex_unlock(&g_vdev.lock);

		/* Release mutex before sleeping so ioctl(RESET/GET_STATUS) cannot deadlock. */
		if (delay_ms > 0)
			msleep_interruptible(delay_ms);

		if (mutex_lock_interruptible(&g_vdev.lock))
			return -ERESTARTSYS;
		g_vdev.error_count++;
		mutex_unlock(&g_vdev.lock);
		pr_warn("injected read timeout fault (%u ms)\n", delay_ms);
		return -ETIMEDOUT;
	}

	reading = generate_virtual_reading_locked();
	g_vdev.read_count++;
	klen = scnprintf(kbuf, sizeof(kbuf), "%d\n", reading);
	mutex_unlock(&g_vdev.lock);

	to_copy = min_t(size_t, len, (size_t)klen);
	if (copy_to_user(buf, kbuf, to_copy))
		return -EFAULT;

	return (ssize_t)to_copy;
}

static ssize_t vdev_write(struct file *filp, const char __user *buf, size_t len, loff_t *ppos)
{
	char kbuf[EDM_MAX_IO_BUF];
	size_t to_copy;
	s32 parsed_val = 0;

	(void)filp;
	(void)ppos;

	if (len == 0)
		return 0;

	to_copy = min_t(size_t, len, sizeof(kbuf) - 1);
	if (copy_from_user(kbuf, buf, to_copy))
		return -EFAULT;
	kbuf[to_copy] = '\0';

	if (mutex_lock_interruptible(&g_vdev.lock))
		return -ERESTARTSYS;

	if (!g_vdev.online || g_vdev.fault_mode == EDM_VDEV_FAULT_OFFLINE) {
		g_vdev.error_count++;
		mutex_unlock(&g_vdev.lock);
		return -ENODEV;
	}

	if (g_vdev.fault_mode == EDM_VDEV_FAULT_WRITE_EIO) {
		g_vdev.error_count++;
		mutex_unlock(&g_vdev.lock);
		pr_warn("injected write EIO fault\n");
		return -EIO;
	}

	strscpy(g_vdev.last_write_buf, kbuf, sizeof(g_vdev.last_write_buf));
	if (kstrtos32(strim(kbuf), 10, &parsed_val) == 0) {
		g_vdev.base_value = parsed_val;
		g_vdev.last_reading = parsed_val;
	}
	g_vdev.write_count++;
	mutex_unlock(&g_vdev.lock);

	wake_up_interruptible(&g_vdev.waitq);
	return (ssize_t)to_copy;
}

static __poll_t vdev_poll(struct file *filp, poll_table *wait)
{
	__poll_t mask = 0;

	poll_wait(filp, &g_vdev.waitq, wait);

	if (mutex_lock_interruptible(&g_vdev.lock))
		return EPOLLERR;

	if (!g_vdev.online || g_vdev.fault_mode == EDM_VDEV_FAULT_OFFLINE)
		mask = EPOLLERR | EPOLLHUP;
	else
		mask = EPOLLIN | EPOLLRDNORM | EPOLLOUT | EPOLLWRNORM;

	mutex_unlock(&g_vdev.lock);
	return mask;
}

static void reset_vdev_state_locked(void)
{
	g_vdev.online = true;
	g_vdev.fault_mode = EDM_VDEV_FAULT_NONE;
	g_vdev.inject_delay_ms = 0;
	g_vdev.sample_rate_hz = 10;
	g_vdev.base_value = 2500;
	g_vdev.noise_amplitude = 5;
	g_vdev.last_reading = 2500;
}

static long vdev_unlocked_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct edm_vdev_status st;
	struct edm_vdev_config cfg;
	struct edm_vdev_fault_cfg fcfg;

	(void)filp;

	if (_IOC_TYPE(cmd) != EDM_VDEV_IOC_MAGIC)
		return -ENOTTY;

	switch (cmd) {
	case EDM_VDEV_IOC_GET_STATUS:
		if (mutex_lock_interruptible(&g_vdev.lock))
			return -ERESTARTSYS;
		st.online = g_vdev.online ? 1U : 0U;
		st.fault_mode = g_vdev.fault_mode;
		st.last_reading = g_vdev.last_reading;
		st.sample_rate_hz = g_vdev.sample_rate_hz;
		st.read_count = g_vdev.read_count;
		st.write_count = g_vdev.write_count;
		st.error_count = g_vdev.error_count;
		mutex_unlock(&g_vdev.lock);

		if (copy_to_user((void __user *)arg, &st, sizeof(st)))
			return -EFAULT;
		return 0;

	case EDM_VDEV_IOC_SET_CONFIG:
		if (copy_from_user(&cfg, (const void __user *)arg, sizeof(cfg)))
			return -EFAULT;
		if (cfg.sample_rate_hz == 0 || cfg.sample_rate_hz > 10000 ||
		    cfg.noise_amplitude > 100000)
			return -EINVAL;

		if (mutex_lock_interruptible(&g_vdev.lock))
			return -ERESTARTSYS;
		g_vdev.sample_rate_hz = cfg.sample_rate_hz;
		g_vdev.base_value = cfg.base_value;
		g_vdev.noise_amplitude = cfg.noise_amplitude;
		g_vdev.last_reading = cfg.base_value;
		mutex_unlock(&g_vdev.lock);

		pr_info("updated config rate=%u base=%d noise=%u\n",
			cfg.sample_rate_hz, cfg.base_value, cfg.noise_amplitude);
		return 0;

	case EDM_VDEV_IOC_RESET:
		if (mutex_lock_interruptible(&g_vdev.lock))
			return -ERESTARTSYS;
		reset_vdev_state_locked();
		mutex_unlock(&g_vdev.lock);

		wake_up_interruptible(&g_vdev.waitq);
		pr_info("device state reset via ioctl\n");
		return 0;

	case EDM_VDEV_IOC_INJECT_FAULT:
		if (copy_from_user(&fcfg, (const void __user *)arg, sizeof(fcfg)))
			return -EFAULT;
		if (fcfg.fault_mode > EDM_VDEV_FAULT_OFFLINE ||
		    fcfg.inject_delay_ms > 30000)
			return -EINVAL;

		if (mutex_lock_interruptible(&g_vdev.lock))
			return -ERESTARTSYS;
		g_vdev.fault_mode = fcfg.fault_mode;
		g_vdev.inject_delay_ms = fcfg.inject_delay_ms;
		g_vdev.online = (fcfg.fault_mode != EDM_VDEV_FAULT_OFFLINE);
		mutex_unlock(&g_vdev.lock);

		wake_up_interruptible(&g_vdev.waitq);
		pr_warn("fault injection mode=%u delay_ms=%u\n",
			fcfg.fault_mode, fcfg.inject_delay_ms);
		return 0;

	default:
		return -ENOTTY;
	}
}

static const struct file_operations vdev_fops = {
	.owner          = THIS_MODULE,
	.open           = vdev_open,
	.release        = vdev_release,
	.read           = vdev_read,
	.write          = vdev_write,
	.poll           = vdev_poll,
	.unlocked_ioctl = vdev_unlocked_ioctl,
	.llseek         = noop_llseek,
};

static int __init edm_vdev_init(void)
{
	int ret;

	memset(&g_vdev, 0, sizeof(g_vdev));
	mutex_init(&g_vdev.lock);
	init_waitqueue_head(&g_vdev.waitq);
	reset_vdev_state_locked();

	ret = alloc_chrdev_region(&g_vdev.dev_num, 0, 1, EDM_DEVICE_NAME);
	if (ret < 0) {
		pr_err("alloc_chrdev_region failed: %d\n", ret);
		return ret;
	}

	cdev_init(&g_vdev.cdev, &vdev_fops);
	g_vdev.cdev.owner = THIS_MODULE;
	ret = cdev_add(&g_vdev.cdev, g_vdev.dev_num, 1);
	if (ret < 0) {
		pr_err("cdev_add failed: %d\n", ret);
		goto err_unreg_chrdev;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	g_vdev.dev_class = class_create(EDM_CLASS_NAME);
#else
	g_vdev.dev_class = class_create(THIS_MODULE, EDM_CLASS_NAME);
#endif
	if (IS_ERR(g_vdev.dev_class)) {
		ret = PTR_ERR(g_vdev.dev_class);
		pr_err("class_create failed: %d\n", ret);
		goto err_del_cdev;
	}

	g_vdev.device = device_create(g_vdev.dev_class, NULL, g_vdev.dev_num,
				      NULL, EDM_DEVICE_NAME);
	if (IS_ERR(g_vdev.device)) {
		ret = PTR_ERR(g_vdev.device);
		pr_err("device_create failed: %d\n", ret);
		goto err_destroy_class;
	}

	pr_info("registered /dev/%s (major=%d minor=%d)\n",
		EDM_DEVICE_NAME, MAJOR(g_vdev.dev_num), MINOR(g_vdev.dev_num));
	return 0;

err_destroy_class:
	class_destroy(g_vdev.dev_class);
err_del_cdev:
	cdev_del(&g_vdev.cdev);
err_unreg_chrdev:
	unregister_chrdev_region(g_vdev.dev_num, 1);
	mutex_destroy(&g_vdev.lock);
	return ret;
}

static void __exit edm_vdev_exit(void)
{
	device_destroy(g_vdev.dev_class, g_vdev.dev_num);
	class_destroy(g_vdev.dev_class);
	cdev_del(&g_vdev.cdev);
	unregister_chrdev_region(g_vdev.dev_num, 1);
	mutex_destroy(&g_vdev.lock);
	pr_info("unregistered /dev/%s\n", EDM_DEVICE_NAME);
}

module_init(edm_vdev_init);
module_exit(edm_vdev_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Embedded Device Manager Project");
MODULE_DESCRIPTION("Educational controllable virtual character device driver");
MODULE_VERSION("0.1.0");
