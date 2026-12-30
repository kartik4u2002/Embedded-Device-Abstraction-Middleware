# Embedded Virtual Character Device Kernel Module (Phase 6)
# Build inside an Ubuntu VM or QEMU Linux guest with matching kernel headers.

obj-m += embedded_virtual_device.o
embedded_virtual_device-objs := device_driver.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

all:
	@if [ ! -d "$(KDIR)" ]; then \
		echo "Error: Kernel build directory '$(KDIR)' not found."; \
		echo "Install linux-headers-$$(uname -r) inside an Ubuntu VM / QEMU guest."; \
		exit 1; \
	fi
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	@if [ -d "$(KDIR)" ]; then \
		$(MAKE) -C $(KDIR) M=$(PWD) clean; \
	else \
		rm -f *.o *.ko *.mod.c *.mod *.order *.symvers; \
	fi
