# Virtual Character Device Driver & Simulator (Phase 6)

## 1. Purpose & Kernel-to-Userspace Architecture

`kernel/virtual_device/device_driver.c` implements an educational out-of-tree Linux character device driver exposing `/dev/embedded_virtual_device` under the `embedded_virtual` sysfs/udev class.

- **Kernel APIs used**:
  - `alloc_chrdev_region()`, `cdev_init()`, `cdev_add()` for dynamic major/minor character device registration.
  - `class_create()` (version-guarded for Linux `< 6.4` vs `>= 6.4`) and `device_create()` so `devtmpfs` and `udevd` automatically create `/dev/embedded_virtual_device` and emit `SUBSYSTEM=embedded_virtual` uevents.
  - `copy_to_user()` / `copy_from_user()` for safe user-space memory access.
  - `mutex_lock_interruptible()` protecting device state, plus releasing the mutex before `msleep_interruptible()` during injected timeout faults so concurrent `ioctl(EDM_VDEV_IOC_RESET)` calls never block.
  - `poll_wait()` implementing `EPOLLIN` / `EPOLLOUT` / `EPOLLERR | EPOLLHUP` so `comm_engine.c` can use `epoll_wait` directly on `/dev/embedded_virtual_device`.

## 2. Building & Testing in an Ubuntu VM or QEMU Guest

> **Important**: Never compile or load Linux kernel modules in Windows PowerShell or WSL2 without matching kernel headers. Always use a disposable Ubuntu VM or QEMU guest.

Inside the Ubuntu VM:

```bash
sudo apt-get update
sudo apt-get install -y build-essential linux-headers-$(uname -r)

cd /path/to/Embedding_Project/kernel/virtual_device
make
sudo insmod embedded_virtual_device.ko
dmesg | tail -n 10
ls -l /dev/embedded_virtual_device
```

Optional non-root udev rule:
```bash
sudo cp ../../config/99-embedded-virtual-device.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules && sudo udevadm trigger
```

## 3. Running the Simulator & Middleware Integration

From the project root in the Ubuntu VM:

```bash
make
sudo ./build/edm-vdev-sim --device /dev/embedded_virtual_device demo-sequence
```

Or run `edm-daemon` in terminal 1 while injecting faults from terminal 2:

```bash
# Terminal 1
sudo ./build/edm-daemon -f

# Terminal 2
sudo ./build/edm-vdev-sim --device /dev/embedded_virtual_device status
sudo ./build/edm-vdev-sim --device /dev/embedded_virtual_device inject read-eio
sudo ./build/edm-vdev-sim --device /dev/embedded_virtual_device reset
```

Unload cleanly when finished:
```bash
sudo rmmod embedded_virtual_device
dmesg | tail -n 5
```

## 4. Supported Kernel Versions

Tested API compatibility targets Linux kernels **5.15 LTS through 6.8+** (Ubuntu 22.04 LTS & 24.04 LTS).
