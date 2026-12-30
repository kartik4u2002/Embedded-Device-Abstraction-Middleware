# Key Design Decisions (Phase 0)

## 1. C11 + POSIX Threads with Opaque Module Handles
Each core module exposes an opaque struct pointer (`typedef struct edm_device_registry edm_device_registry_t;`) in its public header.
- **Why**: Enforces strict encapsulation across module boundaries. Callers cannot bypass mutexes or manipulate internal queues directly.

## 2. Snapshot-Based Listing vs. Raw Record Pointers
`list_devices()` copies immutable `edm_device_snapshot_t` structs rather than returning pointers into the registry table, while `find_device()` increments a reference count (`ref_count`) that must be paired with `edm_registry_release_device()`.
- **Why**: Eliminates dangling pointer / use-after-free races when a `udev` hotplug `remove` event concurrently unregisters a device while IPC or health monitoring inspects it.

## 3. Length-Prefixed JSON over Unix Domain Sockets
IPC messages use a 4-byte network-byte-order (`uint32_t`) length header followed by a UTF-8 JSON payload, capped by `max_frame_bytes`.
- **Why**: Stream sockets (`SOCK_STREAM`) do not preserve message boundaries—a single `read()` may return partial bytes or multiple concatenated messages. Explicit length framing guarantees deterministic reassembly without fragile delimiter scanning.

## 4. Capability Bitmask + Nullable Function Pointers
`edm_device_ops_t` allows unimplemented operations to be `NULL`, paired with `EDM_CAP_*` bitflags. The abstraction dispatcher verifies both before invoking any adapter function, returning `EDM_ERR_UNSUPPORTED` safely.
- **Why**: IIO sysfs sensors, V4L2 video nodes, TTY serial ports, and custom character devices do not share identical kernel capabilities (e.g., an IIO sysfs attribute file does not support `epoll` or `write_data`).

## 5. Development Environment Split (Windows Host + WSL2 + Ubuntu VM)
- **User-space C daemon, FastAPI, SQLite, React**: Developed and tested on **WSL2 Ubuntu 22.04**, which provides GCC, GNU Make, `libudev`, POSIX threads, `epoll`, and `AF_UNIX` sockets.
- **Virtual Character Device Kernel Module (`kernel/virtual_device/`)**: Built and loaded inside a dedicated **Ubuntu VM or QEMU guest** with matching `linux-headers-$(uname -r)` because WSL2's Microsoft kernel does not ship loadable module headers by default and kernel faults should be isolated in a disposable VM.
