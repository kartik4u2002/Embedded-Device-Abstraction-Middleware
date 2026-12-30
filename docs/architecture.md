# System Architecture

## 1. Architectural Overview

The **Embedded Device Abstraction and Management Middleware (`edm-daemon`)** sits in Linux user space between kernel-managed device interfaces (`/dev`, `/sys`, `/proc`) and higher-level management applications.

```
Physical / Virtual Hardware
        │
        ▼
Linux Kernel & Device Drivers (IIO, V4L2, TTY, embedded_virtual_device)
        │
        ▼
Linux Device Interfaces (/dev, /sys, /proc)
        │
        ▼
C-Based Middleware Daemon (edm-daemon)
  ├── Discovery Manager (libudev enumeration + hotplug monitor)
  ├── Centralized Device Registry (thread-safe in-memory source of truth)
  ├── Device Abstraction Engine (vtable ops + adapter factory)
  ├── Device Communication Engine (POSIX open/read/write/ioctl + epoll)
  ├── Device Lifecycle Manager (validated FSM)
  ├── Health Monitoring Manager (latency, freshness, availability)
  ├── Fault Detection Engine (error classification + thresholds)
  ├── Recovery Engine (policy-driven retry + exponential backoff + jitter)
  ├── Event Management Engine (bounded producer-consumer queue)
  ├── Configuration Manager (validated runtime/policy settings)
  ├── Logging & Diagnostics (structured thread-safe logging)
  └── IPC Server (framed JSON over Unix Domain Sockets)
        │
        ├──► SQLite (persistent history: events, metrics, recovery, configs)
        │
        ▼
Unix Domain Socket IPC (/run/edm/edm.sock)
        │
        ▼
FastAPI Management Backend (REST + WebSockets + Pydantic + Auth)
        │
        ▼
React + Vite + Tailwind + Recharts Management Dashboard
```

## 2. Core Module Responsibilities & Interactions

| Module | Header | Primary Responsibility | Interacts With |
| :--- | :--- | :--- | :--- |
| **Discovery Manager** | `core/discovery/discovery_manager.h` | Startup `udev` scan and live hotplug `add`/`remove` monitoring for IIO, V4L2, TTY, and virtual chardev. | Registry, Event Engine, Config |
| **Device Registry** | `core/registry/device_registry.h` | Thread-safe in-memory live registry with ref-counted record access and immutable snapshots. | Discovery, Lifecycle, Abstraction, Monitoring, IPC |
| **Abstraction Engine** | `core/abstraction/device_abstraction.h` | Adapter registry, capability enforcement, and uniform `edm_device_ops_t` dispatch. | Registry, Adapters, Communication |
| **Communication Engine** | `core/communication/comm_engine.h` | POSIX fd ownership, `open`/`read`/`write`/`ioctl`, selective `epoll` waits, timeout & latency tracking. | Adapters, Fault Detector |
| **Lifecycle Manager** | `core/lifecycle/lifecycle_manager.h` | Enforces valid FSM transitions (`NOT_DISCOVERED` -> `DISCOVERED` -> `INITIALIZING` -> `READY` -> `ACTIVE` / `ERROR` / `DISCONNECTED`). | Registry, Event Engine |
| **Health Monitor** | `core/monitoring/health_monitor.h` | Periodic health probes, response-time averaging, data freshness, and daemon CPU/RSS telemetry. | Registry, Abstraction, Fault Detector, Event Engine |
| **Fault Detector** | `core/fault_detection/fault_detector.h` | Maps `edm_err_t` + `errno` into 9 fault classes, applies consecutive-failure thresholds. | Health Monitor, Lifecycle, Recovery, Event Engine |
| **Recovery Engine** | `core/recovery/recovery_engine.h` | Executes safe, bounded recovery (reopen fd, reinit adapter, device reset) with exponential backoff + jitter. | Fault Detector, Registry, Abstraction, Lifecycle, Event Engine |
| **Event Engine** | `core/events/event_engine.h` | Bounded ring-buffer event queue with producer-consumer worker dispatch and backpressure counters. | All core modules, IPC, SQLite sink |
| **Config Manager** | `core/config/config_manager.h` | Validates daemon and per-device monitoring/recovery policies before applying. | Discovery, Monitoring, Recovery, IPC |
| **Logging & Diagnostics** | `core/logging/logger.h` | Mutex-protected structured logs with timestamps, device IDs, and error codes. | All core modules |
| **IPC Server** | `core/ipc/ipc_server.h` | Length-prefixed JSON over `AF_UNIX` stream sockets with strict command validation and least-privilege permissions. | Registry, Health, Events, Recovery, Config |

## 3. Device Lifecycle State Machine

```
  NOT_DISCOVERED ──► DISCOVERED ──► INITIALIZING ──► READY ──► ACTIVE
                          ▲               │           │          │
                          │               ▼           ▼          ▼
                     DISCONNECTED ◄──── ERROR ◄───────┴──────────┘
                          │               │
                          └───────────────┴──► INITIALIZING (recovery / reconnect)
```

- Every transition passes through `edm_lifecycle_transition()` which validates `(from -> to)` under lock and emits `EDM_EVT_STATE_CHANGED`.
- Unplugging a device transitions it to `DISCONNECTED` regardless of whether it was `READY`, `ACTIVE`, or `ERROR`.
