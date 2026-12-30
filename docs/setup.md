# Environment Setup & Build Guide

## 1. Host Environment Assessment

If you are developing on **Windows 10/11**:
- **User-space C middleware (`core/`, `adapters/`, `simulator/`), SQLite, FastAPI, and React**: Run inside **WSL2 (Ubuntu 22.04+)** so you have native Linux `libudev`, `epoll`, `sysfs`, `pthreads`, `AF_UNIX` sockets, GDB, Valgrind, and sanitizers.
- **Linux Kernel Module (`kernel/virtual_device/`)**: Compile and test inside a **dedicated Ubuntu VM or QEMU Linux guest** with kernel headers installed. Do **not** compile or load Linux kernel modules in Windows PowerShell.

## 2. Installing Dependencies in WSL2 (Ubuntu 22.04)

Run inside your WSL2 Ubuntu terminal:

```bash
sudo apt-get update
sudo apt-get install -y \
    build-essential gcc make pkg-config \
    libudev-dev libsqlite3-dev \
    gdb valgrind strace \
    python3 python3-venv python3-pip \
    sqlite3
```

## 3. Verifying Phase 0 Build

From the project root inside WSL2:

```bash
cd /mnt/d/Embedding_Project
make check-deps
make
./build/edm-daemon
```

Expected output:
```text
Embedded Device Abstraction & Management Middleware (edm-daemon) v0.1.0-phase0
Phase 0 foundation initialized: core module interfaces verified.
Supported device classes: IIO, V4L2, TTY, VIRTUAL_CHAR
Default error mapping check (0): Success
```

## 4. Kernel Module Environment (Phase 6 Prep)

Inside an Ubuntu VM or QEMU guest:
```bash
sudo apt-get install -y build-essential linux-headers-$(uname -r)
```
