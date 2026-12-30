# Embedded Device Abstraction and Management Middleware - Root Makefile
# Intended for Ubuntu Linux / WSL2 with GCC and GNU Make.

CC       := gcc
CFLAGS   := -std=c11 -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -pedantic -O2 -g -Icore -Iadapters
LDFLAGS  := -lpthread
LDLIBS   := $(shell pkg-config --libs libudev sqlite3 2>/dev/null || echo "-ludev -lsqlite3")

BUILD_DIR := build
TARGET    := $(BUILD_DIR)/edm-daemon
SIM_TARGET := $(BUILD_DIR)/edm-vdev-sim

CORE_LIB_SRCS := \
	core/common/edm_common.c \
	core/logging/logger.c \
	core/config/config_manager.c \
	core/communication/comm_engine.c \
	core/abstraction/device_abstraction.c \
	core/events/event_engine.c \
	core/lifecycle/lifecycle_manager.c \
	core/fault_detection/fault_detector.c \
	core/recovery/recovery_engine.c \
	core/monitoring/health_monitor.c \
	core/persistence/db_manager.c \
	core/ipc/ipc_server.c \
	core/registry/device_registry.c \
	core/discovery/discovery_manager.c \
	adapters/adapters.c \
	adapters/iio/iio_adapter.c \
	adapters/v4l2/v4l2_adapter.c \
	adapters/tty/tty_adapter.c \
	adapters/virtual_device/virtual_device_adapter.c

CORE_SRCS := \
	core/main.c \
	$(CORE_LIB_SRCS)

CORE_LIB_OBJS := $(patsubst %.c,$(BUILD_DIR)/%.o,$(CORE_LIB_SRCS))
CORE_OBJS     := $(patsubst %.c,$(BUILD_DIR)/%.o,$(CORE_SRCS))

UNIT_TEST_BINS := \
	$(BUILD_DIR)/tests/test_phase1 \
	$(BUILD_DIR)/tests/test_phase2 \
	$(BUILD_DIR)/tests/test_phase3 \
	$(BUILD_DIR)/tests/test_phase4 \
	$(BUILD_DIR)/tests/test_phase5 \
	$(BUILD_DIR)/tests/test_phase6 \
	$(BUILD_DIR)/tests/test_phase7 \
	$(BUILD_DIR)/tests/test_fault_suite \
	$(BUILD_DIR)/tests/test_concurrency_suite

BENCH_BIN := $(BUILD_DIR)/tests/bench_middleware

.PHONY: all clean check-deps asan tsan test bench help

all: $(TARGET) $(SIM_TARGET)

$(TARGET): $(CORE_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(CORE_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(SIM_TARGET): simulator/vdev_simulator.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/tests/test_phase1: tests/unit/test_phase1.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_phase2: tests/unit/test_phase2.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_phase3: tests/unit/test_phase3.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_phase4: tests/unit/test_phase4.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_phase5: tests/unit/test_phase5.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_phase6: tests/unit/test_phase6.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_phase7: tests/unit/test_phase7.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_fault_suite: tests/fault_injection/test_fault_suite.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/tests/test_concurrency_suite: tests/fault_injection/test_concurrency_suite.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BENCH_BIN): tests/performance/bench_middleware.c $(CORE_LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(CORE_LIB_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

test: $(UNIT_TEST_BINS)
	./$(BUILD_DIR)/tests/test_phase1
	./$(BUILD_DIR)/tests/test_phase2
	./$(BUILD_DIR)/tests/test_phase3
	./$(BUILD_DIR)/tests/test_phase4
	./$(BUILD_DIR)/tests/test_phase5
	./$(BUILD_DIR)/tests/test_phase6
	./$(BUILD_DIR)/tests/test_phase7
	./$(BUILD_DIR)/tests/test_fault_suite
	./$(BUILD_DIR)/tests/test_concurrency_suite

bench: $(BENCH_BIN)
	./$(BENCH_BIN)

asan: CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer -O1
asan: LDFLAGS += -fsanitize=address,undefined
asan: clean all test

tsan: CFLAGS += -fsanitize=thread -fno-omit-frame-pointer -O1
tsan: LDFLAGS += -fsanitize=thread
tsan: clean all test

check-deps:
	@echo "Checking Linux build dependencies..."
	@command -v $(CC) >/dev/null 2>&1 || { echo "Missing: gcc"; exit 1; }
	@command -v make >/dev/null 2>&1 || { echo "Missing: make"; exit 1; }
	@command -v pkg-config >/dev/null 2>&1 || echo "Warning: pkg-config not installed"
	@pkg-config --exists libudev 2>/dev/null && echo "OK: libudev" || echo "Missing: libudev-dev"
	@pkg-config --exists sqlite3 2>/dev/null && echo "OK: sqlite3" || echo "Missing: libsqlite3-dev"
	@test -d /lib/modules/$$(uname -r)/build && echo "OK: kernel headers" || echo "Note: kernel headers not present in this environment (expected in WSL2; build kmod in Ubuntu VM)"

clean:
	rm -rf $(BUILD_DIR)

help:
	@echo "Targets:"
	@echo "  all         - Build edm-daemon"
	@echo "  test        - Build and run unit tests"
	@echo "  asan        - Build and run tests with AddressSanitizer + UBSan"
	@echo "  tsan        - Build and run tests with ThreadSanitizer"
	@echo "  check-deps  - Verify compiler and library dependencies"
	@echo "  clean       - Remove build artifacts"
