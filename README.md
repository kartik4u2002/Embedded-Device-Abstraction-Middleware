# Embedded Device Abstraction and Management Middleware (`edm-daemon`)

A modular, multi-threaded Embedded Linux user-space middleware daemon written in **C (C11)**, paired with an educational **Linux character device driver**, a **virtual device simulator**, a **SQLite WAL persistence layer**, a **FastAPI REST/WebSocket gateway**, and a **React + TypeScript + Tailwind + Recharts industrial dashboard**.

> **Status:** Phases 0–10 Complete (User-space C middleware, adapters, persistence, IPC, FastAPI backend, React dashboard, fault/concurrency suites, ASan/TSan verification, and performance benchmarks verified on WSL2 Ubuntu 22.04.5 LTS; Linux kernel module ready for out-of-tree Kbuild compilation inside an Ubuntu VM / QEMU guest).

---

## Architecture Overview

```text
Physical / Virtual Hardware (/dev/iio:device*, /dev/video*, /dev/tty*, /dev/embedded_virtual_device)
        │
        ▼
Linux Kernel Drivers, sysfs (/sys), procfs (/proc), devtmpfs (/dev)
        │  (libudev enumeration & netlink udev_monitor, open/read/write/ioctl/epoll)
        ▼
C-Based Embedded Middleware Daemon (edm-daemon)
  ├── Discovery Manager       (core/discovery/)       libudev cold scan + epoll hotplug monitor
  ├── Device Registry         (core/registry/)        In-memory mutex + refcounted device table
  ├── Abstraction Engine      (core/abstraction/)     Adapter vtable & factory dispatch
  │     └── Adapters          (adapters/{iio,v4l2,tty,virtual_device}/)
  ├── Communication Engine    (core/communication/)   FD ownership, timeouts, epoll, latency timing
  ├── Lifecycle Manager       (core/lifecycle/)       Validated 7-state FSM transitions
  ├── Health Monitor          (core/monitoring/)      Configurable periodic polling & freshness
  ├── Fault Detector          (core/fault_detection/) Threshold debouncing & error classification
  ├── Recovery Engine         (core/recovery/)        Policy-driven retry, exponential backoff + jitter
  ├── Event Engine            (core/events/)          Bounded priority queue + consumer thread
  ├── SQLite Persistence      (core/persistence/)     Schema migrations, WAL history, FK audit logs
  └── Framed UDS IPC Server   (core/ipc/)             Length-prefixed JSON protocol (/tmp/edm-daemon.sock)
        │
        ▼  Unix Domain Socket (4-byte big-endian length + JSON)
FastAPI Management Gateway (api/)
  ├── REST Management API     (api/routes/)           Bearer-authenticated endpoints + OpenAPI
  └── WebSocket Broadcaster   (api/routes/ws.py)      Real-time system & event streaming
        │
        ▼  HTTP / WebSocket
React Management Dashboard (frontend/)
  ├── System Overview         ├── Device Registry     ├── Device Monitoring (Recharts)
  ├── Event Management        ├── Fault & Recovery    ├── Device Configuration
  └── System Diagnostics
```

---

## Repository Layout

```text
Embedding_Project/
├── adapters/
│   ├── adapters.c / .h                  # Adapter registration entrypoint
│   ├── iio/                             # Industrial I/O sysfs sensor adapter
│   ├── v4l2/                            # Video4Linux2 capability & stream ioctl adapter
│   ├── tty/                             # Termios serial / PTY adapter
│   └── virtual_device/                  # Custom character device ioctl adapter
├── api/                                 # FastAPI gateway, Pydantic models, UDS client, pytest suite
├── config/                              # Sample daemon config & udev rules
├── core/                                # C11 daemon subsystems & shared logging/config/common
├── database/                            # SQLite schema & numbered SQL migrations
├── docs/                                # Architecture, IPC spec, testing, virtual driver docs
├── frontend/                            # React 18 + Vite + Tailwind + Recharts UI (7 screens)
├── kernel/virtual_device/               # Out-of-tree Linux LKM character driver + Kbuild Makefile
├── simulator/                           # User-space PTY virtual device simulator (edm-vdev-sim)
├── tests/
│   ├── unit/                            # Phase 1–7 unit & integration test binaries
│   ├── fault_injection/                 # Fault injection & multi-thread churn suites
│   └── performance/                     # Middleware throughput, latency, RSS & CPU benchmark
├── Makefile                             # Top-level C build, tests, ASan, TSan, and bench targets
└── README.md
```

---

## Prerequisites

- **Linux User-Space Build (Ubuntu 22.04+ / WSL2)**:
  - `gcc`, `make`, `pkg-config`, `libudev-dev`, `libsqlite3-dev`, `strace`, `gdb`
- **Backend API**:
  - Python 3.10+, `fastapi`, `uvicorn`, `pydantic`, `pytest`, `httpx`, `websockets` (see `api/requirements.txt`)
- **Frontend Dashboard**:
  - Node.js 20+ / 22+, `npm`
- **Kernel Module (Ubuntu VM / QEMU Guest only)**:
  - `linux-headers-$(uname -r)`, `build-essential` (WSL2 does not ship kernel build headers for external modules; see [docs/virtual_driver.md](docs/virtual_driver.md)).

---

## Quick Start

### 1. Build C Daemon, Simulator, and Run Tests (Linux / WSL2)

```bash
# Verify libudev and sqlite3 headers
make check-deps

# Build edm-daemon and edm-vdev-sim
make

# Run all 9 unit, integration, fault-injection, and concurrency suites (27 test cases)
make test

# Run AddressSanitizer + LeakSanitizer + UBSan, and ThreadSanitizer checks
make asan
make tsan

# Run performance benchmark harness
make bench
```

### 2. Run the Daemon (`edm-daemon`)

```bash
# Single-shot diagnostic pass
./build/edm-daemon -s

# Continuous foreground mode using sample config (UDS socket defaults to /tmp/edm-daemon.sock)
./build/edm-daemon -c config/daemon.conf.example -f
```

Optional virtual-device simulator (runs over a kernel PTY with interactive fault injection):

```bash
./build/edm-vdev-sim
```

### 3. Start the FastAPI Management Backend

```bash
python3 -m venv api/.venv
api/.venv/bin/pip install -r api/requirements.txt

# Run API integration tests against live C daemon IPC
PYTHONPATH=. api/.venv/bin/pytest -v api/tests/test_api.py

# Start backend server (default http://127.0.0.1:8000, OpenAPI at /docs)
PYTHONPATH=. EDM_SOCKET_PATH=/tmp/edm-daemon.sock EDM_ADMIN_TOKEN=edm-admin-dev-token \
  api/.venv/bin/uvicorn api.app.main:app --host 127.0.0.1 --port 8000
```

### 4. Start or Build the React Management Dashboard

```bash
cd frontend
npm install

# Development UI (proxies /api and /ws to FastAPI or enables Demo Mode when offline)
npm run dev

# Production bundle verification (tsc && vite build)
npm run build
```

---

## Documentation Index

- [Architecture Overview](docs/architecture.md)
- [System Requirements & Scope](docs/requirements.md)
- [Design Decisions & Concurrency Model](docs/design_decisions.md)
- [C Coding Conventions](docs/coding_conventions.md)
- [Unix Domain Socket IPC Protocol](docs/ipc_protocol.md)
- [Linux Setup & Environment Guide](docs/setup.md)
- [Virtual Character Device Driver Guide (Ubuntu VM / QEMU)](docs/virtual_driver.md)
- [Testing, Sanitizers, `strace` & Benchmark Report](docs/testing.md)
