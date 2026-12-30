# Project Requirements & Scope

## 1. Functional Scope

1. **Automated Linux Device Discovery**: Enumerate and monitor `IIO`, `V4L2`, `TTY`, and custom virtual character devices via `libudev` and sysfs/procfs metadata.
2. **In-Memory Live Registry**: Maintain active devices in C daemon memory with thread-safe lookup, snapshot listing, capability flags, and ref-counted lifetimes.
3. **Hardware Abstraction**: Standardize `initialize`, `open`, `read_data`, `write_data`, `get_status`, `configure`, `reset`, `close`, and `destroy` via adapter vtables.
4. **Device Lifecycle & Health**: Enforce valid FSM transitions, measure communication latency, track success/failure rates, and detect data staleness.
5. **Fault Classification & Safe Recovery**: Classify 9 distinct failure types, debounce transient faults via thresholds, and apply bounded retry with exponential backoff and jitter.
6. **IPC & Management Stack**:
   - Framed JSON over Unix Domain Sockets (`edm-daemon` <-> FastAPI).
   - SQLite persistence (WAL mode, foreign keys, migrations) for historical events, metrics, recovery logs, and configurations.
   - FastAPI REST + WebSocket gateway with Pydantic validation and auth.
   - 7-screen React + Vite + Tailwind + Recharts management dashboard.
7. **Educational Virtual Character Driver**: Out-of-tree Linux kernel module (`/dev/embedded_virtual_device`) plus user-space simulator for deterministic fault-injection and integration testing in an Ubuntu VM / QEMU.

## 2. Non-Functional & Engineering Constraints

- **Single Source of Truth**: Active device state lives in C daemon memory; SQLite is strictly historical/config persistence; FastAPI never discovers devices or touches `/dev` directly.
- **Bounded Resources**: Event queues are fixed-capacity with drop tracking; IPC frames enforce maximum payload sizes; no unbounded polling loops.
- **Memory & Concurrency Safety**: Clean builds under `-Wall -Wextra -Werror`, verified with AddressSanitizer, ThreadSanitizer, and Valgrind.
- **Explicit Capability Boundaries**: Adapters only expose operations their underlying Linux driver actually supports; `epoll` is used only on pollable file descriptors.
- **Safe Kernel Development**: Kernel modules are compiled and loaded only inside an Ubuntu VM or QEMU guest—never on the Windows host.
