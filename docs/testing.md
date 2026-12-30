# Testing, Fault Injection, Sanitizers & Benchmarks

This document records the verification strategy, executable test suites, sanitizer runs, syscall profiling, and measured performance benchmarks for the **Embedded Device Abstraction and Management Middleware (`edm-daemon`)**.

All results reported below were observed directly in the project environment:
- **User-space C & Python environment**: WSL2 (`BigDataEnv`) Ubuntu 22.04.5 LTS, kernel `5.15.167.4-microsoft-standard-WSL2`, GCC `11.4.0`, `libudev` `249`, `sqlite3` `3.37.2`, Python `3.10.12` (`pytest 8.4.2`, FastAPI `0.162.5`, Pydantic `2.14.4`).
- **Frontend build environment**: Windows host, Node.js `v22.19.0`, npm `11.4.1`, Vite + TypeScript.
- **Note on unsupported host tools**: `valgrind`, `qemu-system-x86_64`, and Linux kernel headers (`/lib/modules/$(uname -r)/build`) are not installed in this WSL2 distribution. Memory/leak/UB/data-race verification is performed via GCC **AddressSanitizer + LeakSanitizer + UndefinedBehaviorSanitizer** (`make asan`) and **ThreadSanitizer** (`make tsan`), while `kernel/virtual_device/device_driver.c` must be built and loaded inside an Ubuntu VM or QEMU guest as documented in [docs/virtual_driver.md](virtual_driver.md).

---

## 1. Automated Test Suites

### 1.1 C Unit & Integration Suites (`make test`)

Executed via:

```bash
make clean && make && make test
```

All C targets compile cleanly with `-std=c11 -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -pedantic -O2 -g`:

| Binary | Cases | Scope Covered | Latest Result |
| :--- | :--- | :--- | :--- |
| `build/tests/test_phase1` | 4 | Multi-threaded JSON logging, config validation/load, FD management & selective `epoll`, `libudev` sysfs enumeration | **4/4 passed** |
| `build/tests/test_phase2` | 4 | Thread-safe registry CRUD/snapshots, reference counting against dangling pointers, duplicate discovery & reconnect, concurrent discovery/registry | **4/4 passed** |
| `build/tests/test_phase3` | 4 | Adapter factory & capability validation, IIO sysfs lifecycle/read, TTY adapter on real Linux PTY (`openpty`), V4L2 & virtual chardev interface contracts | **4/4 passed** |
| `build/tests/test_phase4` | 4 | Lifecycle FSM transition matrix, bounded event queue & backpressure drop tracking, concurrent producers & shutdown flush, discovery->event->lifecycle flow | **4/4 passed** |
| `build/tests/test_phase5` | 4 | Fault classification matrix, exponential backoff & jitter bounds, fault debouncing & automatic recovery, recovery exhaustion & manual reset | **4/4 passed** |
| `build/tests/test_phase6` | 3 | Custom chardev `_IOC` ABI constants, PTY virtual-device simulator (`edm-vdev-sim`) fault injection & recovery, chardev adapter contract | **3/3 passed** |
| `build/tests/test_phase7` | 2 | SQLite schema migrations, foreign keys & WAL persistence, framed UDS IPC protocol (`LIST_DEVICES`, `GET_DEVICE`, `GET_DEVICE_HEALTH`, `GET_DEVICE_EVENTS`, `GET_SYSTEM_HEALTH`, `GET_RECOVERY_HISTORY`, `RESET_DEVICE`, `UPDATE_DEVICE_CONFIG`) | **2/2 passed** |
| `build/tests/test_fault_suite` | 1 | End-to-end fault injection suite (`tests/fault_injection/test_fault_suite.c`) | **1/1 passed** |
| `build/tests/test_concurrency_suite` | 1 | Multi-thread discovery churn + device removal during active I/O + graceful shutdown (`tests/fault_injection/test_concurrency_suite.c`) | **1/1 passed** |

**Total C test cases passing**: **27 test cases across 9 test binaries (0 failures, 0 skipped)**.

### 1.2 Fault-Injection Scenarios (`test_fault_suite`)

`tests/fault_injection/test_fault_suite.c` deterministically exercises:
1. Failed initialization (`INVALID_ARGUMENT` / nonexistent path -> `ERROR`, `INIT_FAILURE` classification).
2. Read timeout on an unresponsive kernel PTY (`COMM_TIMEOUT` classification).
3. Transient IIO read fault debouncing (`fault_threshold = 3`) followed by automated recovery (`ERROR -> INITIALIZING -> READY -> ACTIVE`) once the sysfs attribute is restored.
4. Write failure and permission denied (`EACCES`) non-recoverable classification.
5. Recovery budget exhaustion (`max_retries = 1`) locking out automatic retries until operator `RESET_DEVICE`.
6. Sudden disconnect & reconnect lifecycle transition (`ACTIVE -> DISCONNECTED -> DISCOVERED -> INITIALIZING -> READY -> ACTIVE`).

### 1.3 Concurrency Stress Suite (`test_concurrency_suite`)

`tests/fault_injection/test_concurrency_suite.c` validates synchronization and refcounting under contention:
- Spawns **4 discovery churn threads** rapidly registering and unregistering devices while **4 worker I/O threads** concurrently look up devices by refcounted handle and invoke reads.
- Confirms `unregister_device()` during an active read never produces use-after-free or dangling pointers.
- Exercises clean ordered teardown across IPC server, discovery loop, health monitor, recovery worker, and bounded event worker threads.

### 1.4 Dynamic Analysis: ASan + UBSan + LSan and TSan

Executed via:

```bash
make asan
make tsan
```

- **`make asan`** (`-fsanitize=address,undefined -fno-omit-frame-pointer -O1`): Rebuilds `edm-daemon`, `edm-vdev-sim`, and all 9 C test binaries and executes `make test`. **All 9 binaries (27/27 tests) passed** with zero heap/stack buffer errors, zero undefined behavior, and zero memory leaks detected by LeakSanitizer.
- **`make tsan`** (`-fsanitize=thread -fno-omit-frame-pointer -O1`): Rebuilds all binaries and executes `make test`. **All 9 binaries (27/27 tests) passed** with zero ThreadSanitizer data-race or lock-order warnings across all multi-threaded registry, event queue, monitor, recovery, and concurrency tests.

### 1.5 FastAPI Management Backend (`pytest`)

Executed via:

```bash
PYTHONPATH=. api/.venv/bin/pytest -v api/tests/test_api.py
```

Observed output:
- `test_gateway_and_devices_crud_over_live_ipc` — **PASSED**
- `test_auth_validation_and_management_actions` — **PASSED**
- `test_websocket_real_time_event_stream` — **PASSED**
- `test_unavailable_daemon_returns_503` — **PASSED**
- **Result**: `4 passed, 2 warnings in 6.21s` (FastAPI/Starlette dependency deprecation notices only).

### 1.6 React Frontend Production Build (`tsc && vite build`)

Executed from `frontend/`:

```bash
npm run build
```

Observed output:
- Exit code `0`, producing:
  - `dist/index.html` (`0.49 kB`)
  - `dist/assets/index-Bzkq3GUX.css` (`16.32 kB`)
  - `dist/assets/index-D0-EDE0N.js` (`647.58 kB`)

---

## 2. Measured Performance Benchmarks (`make bench`)

Executed via:

```bash
make bench
```

(`tests/performance/bench_middleware.c`, compiled with `-O2 -g` in WSL2 Ubuntu 22.04.5 LTS):

| Metric | Measured Value | Measurement Scope |
| :--- | :--- | :--- |
| `udev_discovery_devices` | `4` | Live WSL2 enumerated TTY devices |
| `udev_discovery_latency_us` | `15197 us` (~15.2 ms) | Cold `libudev` enumeration startup scan |
| `max_concurrent_devices` | `256` | Registry stress capacity validated |
| `registry_256_insert_us` | `571 us` | Insert 256 device records under mutex lock |
| `registry_256_snapshot_us` | `243 us` | Thread-safe snapshot copy of 256 records |
| `event_throughput_per_sec` | `1349163.5 events/sec` | 10,000 events pushed & processed in `7412 us` |
| `event_avg_processing_us` | `0.74 us/event` | Average end-to-end queued event latency |
| `iio_sysfs_avg_read_us` | `1 us` | Average sysfs read latency over `500` reads |
| `ipc_list_256_avg_rtt_us` | `1024 us` (~1.02 ms) | Average framed UDS `LIST_DEVICES` RTT across `50` roundtrips (256 devices serialized) |
| `recovery_end_to_end_us` | `60246 us` (~60.2 ms) | Fault-to-`ACTIVE` recovery with `50 ms` configured backoff |
| `process_rss_memory_kb` | `5212 KB` (~5.1 MB) | `/proc/self/status` `VmRSS` during 256-device benchmark |
| `process_cpu_usage_pct` | `24.79 %` | `/proc/self/stat` user+sys CPU% over intensive benchmark burst |

*(Idle single-pass daemon RSS reported by `edm-daemon -s` was `4252 KB`.)*

---

## 3. Linux Syscall Profile (`strace -c`)

Executed via:

```bash
strace -c ./build/edm-daemon -s
```

Complete measured syscall breakdown for a startup, SQLite migration/persistence, 4-device `libudev` enumeration, health check, and graceful shutdown cycle:

```text
% time     seconds  usecs/call     calls    errors syscall
------ ----------- ----------- --------- --------- ----------------
 30.49    0.079168          40      1932           openat
 25.93    0.067337          34      1936           close
 24.58    0.063811          38      1676        10 newfstatat
  5.63    0.014616          38       378           read
  4.63    0.012020          43       279           readlinkat
  3.45    0.008948          45       196         6 access
  1.91    0.004950        2475         2           fdatasync
  0.80    0.002071          73        28           fcntl
  0.56    0.001448          68        21           write
  0.40    0.001029          64        16           pwrite64
  0.32    0.000820          63        13         1 futex
  0.23    0.000601          37        16           pread64
  0.16    0.000416          52         8           getdents64
  0.12    0.000305         152         2           unlink
  0.11    0.000293          58         5           getpid
  0.11    0.000281          70         4           munmap
  0.10    0.000255          85         3           rt_sigprocmask
  0.09    0.000227          32         7           brk
  0.06    0.000164           6        24           mmap
  0.06    0.000153          38         4         4 ioctl
  0.05    0.000118          59         2           fchown
  0.05    0.000117          29         4           rt_sigaction
  0.05    0.000117         117         1           clone3
  0.04    0.000115          57         2           geteuid
  0.04    0.000103          51         2           ftruncate
  0.03    0.000066          66         1           getrandom
  0.01    0.000036          36         1           lseek
  0.01    0.000036           4         9           mprotect
  0.01    0.000034          34         1           gettid
  0.00    0.000000           0         1           execve
  0.00    0.000000           0         2         1 arch_prctl
  0.00    0.000000           0         1           set_tid_address
  0.00    0.000000           0         1           set_robust_list
  0.00    0.000000           0         1           prlimit64
  0.00    0.000000           0         1           rseq
------ ----------- ----------- --------- --------- ----------------
100.00    0.259655          39      6580        22 total
```

**Engineering Takeaways from Syscall Profile**:
1. **Sysfs Enumeration Cost**: `openat` (30.49%), `close` (25.93%), and `newfstatat` (24.58%) dominate cold startup because `libudev` scans `/sys` metadata files; ongoing `udev_monitor` hotplug uses event-driven sockets instead of re-enumerating `/sys`.
2. **SQLite WAL Overhead**: `fdatasync` occurs only `2` times (`2475 us` avg) cleanly isolated on transaction commit rather than per-read.
3. **Zero FD Leaks**: `openat` (`1932`) and `close` (`1936`, including inherited stdio/epoll cleanup) balance cleanly at exit, confirmed by `make asan` and `edm-daemon -s` clean exit.
4. **WSL2 Virtual UART Behavior**: The `4` `ioctl` errors correspond to `TCSETS` termios checks on unbacked WSL2 `/dev/ttyS0`–`ttyS3` nodes, which the `tty_adapter` logs safely without crashing initialization.
